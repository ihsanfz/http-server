#define _GNU_SOURCE

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define PORT 8080
#define BUFFER_SIZE 4096
#define PATH_SIZE 4096
#define HEADER_LINE_SIZE 1024
#define MAX_HEADERS 64
#define FILE_LOC "./files"

static char document_root[PATH_SIZE];

typedef struct {
    char method[16];
    char target[PATH_SIZE];
    int is_head;
} http_request_t;

typedef enum {
    PARSE_OK,
    PARSE_BAD_REQUEST,
    PARSE_HEADERS_TOO_LARGE,
    PARSE_BODY_UNSUPPORTED,
    PARSE_EXPECTATION_FAILED,
    PARSE_NOT_IMPLEMENTED,
    PARSE_VERSION_UNSUPPORTED
} parse_result_t;

static const char* get_mime_type(const char* path) {
    const char* ext = strrchr(path, '.');
    if (!ext) return "text/plain";
    if (strcasecmp(ext, ".html") == 0) return "text/html";
    if (strcasecmp(ext, ".css") == 0) return "text/css";
    if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(ext, ".png") == 0) return "image/png";
    if (strcasecmp(ext, ".js") == 0) return "application/javascript";
    if (strcasecmp(ext, ".json") == 0) return "application/json";
    if (strcasecmp(ext, ".txt") == 0) return "text/plain";
    return "application/octet-stream";
}

static int send_all(int socket_fd, const char* data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
#ifdef MSG_NOSIGNAL
        ssize_t result = send(socket_fd, data + sent, length - sent, MSG_NOSIGNAL);
#else
        ssize_t result = send(socket_fd, data + sent, length - sent, 0);
#endif
        if (result > 0) {
            sent += (size_t)result;
        } else if (result < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }
    return 0;
}

static int recv_request(int socket_fd, char* buffer, size_t buffer_size) {
    size_t used = 0;
    while (used + 1 < buffer_size) {
        ssize_t result = recv(socket_fd, buffer + used, buffer_size - used - 1, 0);
        if (result > 0) {
            used += (size_t)result;
            buffer[used] = '\0';

            for (size_t i = 0; i < used; i++) {
                if (buffer[i] == '\0') return -1;
                if (i + 3 < used && memcmp(buffer + i, "\r\n\r\n", 4) == 0) {
                    return (int)used;
                }
            }
        } else if (result < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }
    return -2;
}

static int is_token_char(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z')) {
        return 1;
    }
    return strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

static int valid_host_value(const char* host) {
    if (*host == '\0' || strlen(host) >= HEADER_LINE_SIZE) return 0;

    const char* port = NULL;
    if (*host == '[') {
        const char* closing = strchr(host, ']');
        if (closing == NULL || closing == host + 1) return 0;
        char address[INET6_ADDRSTRLEN];
        size_t address_length = (size_t)(closing - host - 1);
        if (address_length >= sizeof(address)) return 0;
        memcpy(address, host + 1, address_length);
        address[address_length] = '\0';
        struct in6_addr parsed_address;
        if (inet_pton(AF_INET6, address, &parsed_address) != 1) return 0;
        if (closing[1] == '\0') return 1;
        if (closing[1] != ':') return 0;
        port = closing + 2;
    } else {
        const char* colon = strrchr(host, ':');
        const char* first_colon = strchr(host, ':');
        if (colon != NULL) {
            if (colon != first_colon) return 0;
            port = colon + 1;
        }
        size_t host_length = colon ? (size_t)(colon - host) : strlen(host);
        if (host_length == 0) return 0;

        int label_length = 0;
        int previous_was_hyphen = 0;
        for (size_t i = 0; i < host_length; i++) {
            unsigned char c = (unsigned char)host[i];
            if (c == '.') {
                if (label_length == 0 || previous_was_hyphen) return 0;
                label_length = 0;
                previous_was_hyphen = 0;
            } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                       (c >= '0' && c <= '9') || c == '-') {
                if (label_length == 0 && c == '-') return 0;
                label_length++;
                previous_was_hyphen = c == '-';
            } else {
                return 0;
            }
        }
        if (label_length == 0 || previous_was_hyphen) return 0;
    }

    if (port != NULL) {
        if (*port == '\0') return 0;
        unsigned long port_number = 0;
        for (const char* p = port; *p; p++) {
            if (*p < '0' || *p > '9') return 0;
            unsigned long digit = (unsigned long)(*p - '0');
            if (port_number > (65535UL - digit) / 10UL) return 0;
            port_number = port_number * 10UL + digit;
        }
        if (port_number == 0) return 0;
    }
    return 1;
}

static parse_result_t parse_request(char* buffer, http_request_t* request) {
    char* header_terminator = strstr(buffer, "\r\n\r\n");
    if (header_terminator == NULL) return PARSE_BAD_REQUEST;

    size_t header_bytes = (size_t)(header_terminator - buffer) + 4;
    for (size_t i = 0; i < header_bytes; i++) {
        if (buffer[i] == '\n' && (i == 0 || buffer[i - 1] != '\r')) {
            return PARSE_BAD_REQUEST;
        }
        if (buffer[i] == '\r' &&
            (i + 1 >= header_bytes || buffer[i + 1] != '\n')) {
            return PARSE_BAD_REQUEST;
        }
    }

    char* line_end = strstr(buffer, "\r\n");
    if (line_end == NULL || line_end == buffer) return PARSE_BAD_REQUEST;
    *line_end = '\0';

    char* first_space = strchr(buffer, ' ');
    if (first_space == NULL || first_space == buffer) return PARSE_BAD_REQUEST;
    char* second_space = strchr(first_space + 1, ' ');
    if (second_space == NULL || second_space == first_space + 1 ||
        strchr(second_space + 1, ' ') != NULL || second_space[1] == '\0') {
        return PARSE_BAD_REQUEST;
    }

    size_t method_length = (size_t)(first_space - buffer);
    size_t target_length = (size_t)(second_space - first_space - 1);
    size_t version_length = strlen(second_space + 1);
    if (method_length >= sizeof(request->method) ||
        target_length >= sizeof(request->target) ||
        version_length >= 16) {
        return PARSE_BAD_REQUEST;
    }
    for (size_t i = 0; i < method_length; i++) {
        if (!is_token_char((unsigned char)buffer[i])) return PARSE_BAD_REQUEST;
    }
    memcpy(request->method, buffer, method_length);
    request->method[method_length] = '\0';
    request->is_head = strcmp(request->method, "HEAD") == 0;
    memcpy(request->target, first_space + 1, target_length);
    request->target[target_length] = '\0';
    if (request->target[0] != '/') return PARSE_BAD_REQUEST;
    for (size_t i = 0; i < target_length; i++) {
        unsigned char c = (unsigned char)request->target[i];
        if (c < 0x21 || c > 0x7e || c == '#') return PARSE_BAD_REQUEST;
    }

    if (strcmp(second_space + 1, "HTTP/1.1") != 0) {
        return PARSE_VERSION_UNSUPPORTED;
    }

    size_t host_count = 0;
    size_t content_length_count = 0;
    size_t content_length = 0;
    int transfer_encoding_seen = 0;
    int expect_seen = 0;
    size_t header_count = 0;
    char* line = line_end + 2;
    while (line < header_terminator + 2) {
        char* end = strstr(line, "\r\n");
        if (end == NULL || end > header_terminator) return PARSE_BAD_REQUEST;
        size_t line_length = (size_t)(end - line);
        if (line_length == 0 || line_length >= HEADER_LINE_SIZE ||
            line[0] == ' ' || line[0] == '\t') {
            return line_length >= HEADER_LINE_SIZE ? PARSE_HEADERS_TOO_LARGE : PARSE_BAD_REQUEST;
        }
        if (++header_count > MAX_HEADERS) return PARSE_HEADERS_TOO_LARGE;
        *end = '\0';

        char* colon = strchr(line, ':');
        if (colon == NULL || colon == line) return PARSE_BAD_REQUEST;
        for (char* name_char = line; name_char < colon; name_char++) {
            if (!is_token_char((unsigned char)*name_char)) return PARSE_BAD_REQUEST;
        }
        *colon = '\0';
        char* value = colon + 1;
        while (*value == ' ' || *value == '\t') value++;
        char* value_end = value + strlen(value);
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) {
            *--value_end = '\0';
        }
        for (const unsigned char* p = (const unsigned char*)value; *p; p++) {
            if ((*p < 0x20 && *p != '\t') || *p == 0x7f) return PARSE_BAD_REQUEST;
        }

        if (strcasecmp(line, "Host") == 0) {
            host_count++;
            if (!valid_host_value(value)) return PARSE_BAD_REQUEST;
        } else if (strcasecmp(line, "Content-Length") == 0) {
            content_length_count++;
            if (content_length_count > 1 || *value == '\0') return PARSE_BAD_REQUEST;
            for (const char* p = value; *p; p++) {
                if (*p < '0' || *p > '9') return PARSE_BAD_REQUEST;
                size_t digit = (size_t)(*p - '0');
                if (content_length > (SIZE_MAX - digit) / 10) return PARSE_BAD_REQUEST;
                content_length = content_length * 10 + digit;
            }
        } else if (strcasecmp(line, "Transfer-Encoding") == 0) {
            transfer_encoding_seen = 1;
        } else if (strcasecmp(line, "Expect") == 0) {
            expect_seen = 1;
        }
        line = end + 2;
    }

    if (host_count != 1) return PARSE_BAD_REQUEST;
    if (expect_seen) return PARSE_EXPECTATION_FAILED;
    if (transfer_encoding_seen && content_length_count > 0) return PARSE_BAD_REQUEST;
    if (transfer_encoding_seen) return PARSE_NOT_IMPLEMENTED;
    if (content_length > 0) return PARSE_BODY_UNSUPPORTED;
    return PARSE_OK;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int percent_decode(const char* input, char* output, size_t output_size) {
    size_t input_index = 0;
    size_t output_index = 0;

    while (input[input_index] != '\0') {
        if (output_index + 1 >= output_size) return -1;

        if (input[input_index] == '%') {
            if (input[input_index + 1] == '\0' ||
                input[input_index + 2] == '\0') {
                return -1;
            }
            int high = hex_value(input[input_index + 1]);
            int low = hex_value(input[input_index + 2]);
            if (high < 0 || low < 0) return -1;

            unsigned char decoded = (unsigned char)((high << 4) | low);
            if (decoded == '\0') return -1;
            output[output_index++] = (char)decoded;
            input_index += 3;
        } else {
            unsigned char c = (unsigned char)input[input_index++];
            if (c == '\r' || c == '\n' || c == '\0') return -1;
            output[output_index++] = (char)c;
        }
    }
    output[output_index] = '\0';
    return 0;
}

static int is_within_root(const char* path) {
    size_t root_length = strlen(document_root);
    return strncmp(path, document_root, root_length) == 0 &&
           (path[root_length] == '/' || path[root_length] == '\0');
}

static void send_response(int socket_fd, const char* status,
                         const char* content_type, const char* body, int head_only) {
    size_t body_length = strlen(body);
    char header[BUFFER_SIZE];
    int header_length = snprintf(header, sizeof(header),
        "HTTP/1.1 %s\r\n"
        "Server: webserver-c\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "%s"
        "Connection: close\r\n\r\n",
        status, content_type, body_length,
        strncmp(status, "405 ", 4) == 0 ? "Allow: GET, HEAD\r\n" : "");
    if (header_length < 0 || (size_t)header_length >= sizeof(header)) return;
    if (send_all(socket_fd, header, (size_t)header_length) == 0 && !head_only) {
        send_all(socket_fd, body, body_length);
    }
}

static void html_escape(const char* input, char* output, size_t output_size) {
    size_t input_index = 0;
    size_t output_index = 0;
    while (input[input_index] != '\0' && output_index + 1 < output_size) {
        const char* escaped;
        switch (input[input_index]) {
            case '&': escaped = "&amp;"; break;
            case '<': escaped = "&lt;"; break;
            case '>': escaped = "&gt;"; break;
            case '"': escaped = "&quot;"; break;
            case '\'': escaped = "&#39;"; break;
            default: escaped = NULL; break;
        }
        if (escaped) {
            size_t escaped_length = strlen(escaped);
            if (output_index + escaped_length >= output_size) break;
            memcpy(output + output_index, escaped, escaped_length);
            output_index += escaped_length;
        } else {
            output[output_index++] = input[input_index];
        }
        input_index++;
    }
    output[output_index] = '\0';
}

static void* handle_client(void* arg) {
    int socket_fd = *(int*)arg;
    free(arg);

    struct sockaddr_in client_addr;
    socklen_t client_addrlen = sizeof(client_addr);
    char client_ip[INET_ADDRSTRLEN] = "unknown";
    if (getpeername(socket_fd, (struct sockaddr*)&client_addr, &client_addrlen) == 0) {
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
    }

    char request[BUFFER_SIZE];
    int received = recv_request(socket_fd, request, sizeof(request));
    if (received == -2) {
        send_response(socket_fd, "431 Request Header Fields Too Large", "text/html",
                      "<h1>431 Request Header Fields Too Large</h1>", 0);
        close(socket_fd);
        return NULL;
    }
    if (received <= 0) {
        close(socket_fd);
        return NULL;
    }

    http_request_t parsed_request = {0};
    parse_result_t parse_result = parse_request(request, &parsed_request);
    if (parse_result != PARSE_OK) {
        const char* status = "400 Bad Request";
        const char* body = "<h1>400 Bad Request</h1>";
        if (parse_result == PARSE_HEADERS_TOO_LARGE) {
            status = "431 Request Header Fields Too Large";
            body = "<h1>431 Request Header Fields Too Large</h1>";
        } else if (parse_result == PARSE_BODY_UNSUPPORTED) {
            status = "413 Content Too Large";
            body = "<h1>413 Content Too Large</h1>";
        } else if (parse_result == PARSE_EXPECTATION_FAILED) {
            status = "417 Expectation Failed";
            body = "<h1>417 Expectation Failed</h1>";
        } else if (parse_result == PARSE_NOT_IMPLEMENTED) {
            status = "501 Not Implemented";
            body = "<h1>501 Not Implemented</h1>";
        } else if (parse_result == PARSE_VERSION_UNSUPPORTED) {
            status = "505 HTTP Version Not Supported";
            body = "<h1>505 HTTP Version Not Supported</h1>";
        }
        send_response(socket_fd, status, "text/html", body, parsed_request.is_head);
        close(socket_fd);
        return NULL;
    }

    char* method = parsed_request.method;
    char* uri = parsed_request.target;
    char* query = strchr(uri, '?');
    if (query) *query = '\0';

    char decoded_uri[PATH_SIZE];
    if (percent_decode(uri, decoded_uri, sizeof(decoded_uri)) != 0 ||
        decoded_uri[0] != '/') {
        send_response(socket_fd, "400 Bad Request", "text/html",
                      "<h1>400 Bad Request</h1>", parsed_request.is_head);
        close(socket_fd);
        return NULL;
    }

    printf("[%s:%u] %s %s %s\n",
        client_ip,
        ntohs(client_addr.sin_port),
        method, "HTTP/1.1", decoded_uri);

    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        send_response(socket_fd, "405 Method Not Allowed", "text/html",
                      "<h1>405 Method Not Allowed</h1>", parsed_request.is_head);
        close(socket_fd);
        return NULL;
    }

    char candidate[PATH_SIZE];
    if (strcmp(decoded_uri, "/") == 0) {
        if (snprintf(candidate, sizeof(candidate), "%s", document_root) >= (int)sizeof(candidate)) {
            send_response(socket_fd, "414 URI Too Long", "text/html",
                          "<h1>414 URI Too Long</h1>", parsed_request.is_head);
            close(socket_fd);
            return NULL;
        }
    } else {
        int length = snprintf(candidate, sizeof(candidate), "%s%s", document_root, decoded_uri);
        if (length < 0 || (size_t)length >= sizeof(candidate)) {
            send_response(socket_fd, "414 URI Too Long", "text/html",
                          "<h1>414 URI Too Long</h1>", parsed_request.is_head);
            close(socket_fd);
            return NULL;
        }
    }

    char resolved[PATH_SIZE];
    if (realpath(candidate, resolved) == NULL || !is_within_root(resolved)) {
        send_response(socket_fd, "404 Not Found", "text/html",
                      "<h1>404 Not Found</h1>", parsed_request.is_head);
        close(socket_fd);
        return NULL;
    }

    struct stat st;
    if (stat(resolved, &st) != 0) {
        send_response(socket_fd, "404 Not Found", "text/html",
                      "<h1>404 Not Found</h1>", parsed_request.is_head);
        close(socket_fd);
        return NULL;
    }

    if (S_ISDIR(st.st_mode)) {
        char index_path[PATH_SIZE];
        int length = snprintf(index_path, sizeof(index_path), "%s/index.html", resolved);
        if (length >= 0 && (size_t)length < sizeof(index_path)) {
            char resolved_index[PATH_SIZE];
            if (realpath(index_path, resolved_index) != NULL &&
                is_within_root(resolved_index)) {
                int file_fd = open(resolved_index, O_RDONLY | O_NOFOLLOW);
                if (file_fd >= 0) {
                    struct stat file_stat;
                    if (fstat(file_fd, &file_stat) == 0 && S_ISREG(file_stat.st_mode)) {
                        char header[BUFFER_SIZE];
                        int header_length = snprintf(header, sizeof(header),
                            "HTTP/1.1 200 OK\r\n"
                            "Server: webserver-c\r\n"
                            "Content-Length: %jd\r\n"
                            "Content-Type: text/html\r\n"
                            "Connection: close\r\n\r\n",
                            (intmax_t)file_stat.st_size);
                        if (header_length >= 0 && (size_t)header_length < sizeof(header) &&
                            send_all(socket_fd, header, (size_t)header_length) == 0 &&
                            strcmp(method, "HEAD") != 0) {
                            char file_buffer[BUFFER_SIZE];
                            ssize_t bytes_read;
                            while ((bytes_read = read(file_fd, file_buffer, sizeof(file_buffer))) > 0) {
                                if (send_all(socket_fd, file_buffer, (size_t)bytes_read) != 0) break;
                            }
                        }
                        close(file_fd);
                        close(socket_fd);
                        return NULL;
                    }
                    close(file_fd);
                }
            }
        }

        DIR* dir = opendir(resolved);
        if (!dir) {
            send_response(socket_fd, "403 Forbidden", "text/html",
                          "<h1>403 Forbidden</h1>", parsed_request.is_head);
        } else {
            char body[65536];
            size_t body_length = 0;
#define APPEND_BODY(text) do { \
    size_t text_length = strlen(text); \
    if (body_length + text_length < sizeof(body)) { memcpy(body + body_length, text, text_length); body_length += text_length; } \
} while (0)
            APPEND_BODY("<html><body><h1>Directory listing</h1><ul>");

            if (strcmp(decoded_uri, "/") != 0) {
                char parent[PATH_SIZE];
                snprintf(parent, sizeof(parent), "%s", decoded_uri);
                size_t length = strlen(parent);
                if (length > 1 && parent[length - 1] == '/') parent[length - 1] = '\0';
                char* slash = strrchr(parent, '/');
                if (slash && slash != parent) *(slash + 1) = '\0';
                else strcpy(parent, "/");

                char escaped_parent[PATH_SIZE];
                html_escape(parent, escaped_parent, sizeof(escaped_parent));
                char line[PATH_SIZE * 2];
                int line_length = snprintf(line, sizeof(line),
                                           "<li><a href=\"%s\">..</a></li>", escaped_parent);
                if (line_length < 0 || (size_t)line_length >= sizeof(line)) {
                    closedir(dir);
                    send_response(socket_fd, "500 Internal Server Error", "text/html",
                                  "<h1>500 Internal Server Error</h1>", parsed_request.is_head);
                    close(socket_fd);
                    return NULL;
                }
                APPEND_BODY(line);
            }

            struct dirent* entry;
            while ((entry = readdir(dir)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;

                char full_uri[PATH_SIZE];
                int length;
                if (decoded_uri[strlen(decoded_uri) - 1] == '/') {
                    length = snprintf(full_uri, sizeof(full_uri), "%s%s", decoded_uri, entry->d_name);
                } else {
                    length = snprintf(full_uri, sizeof(full_uri), "%s/%s", decoded_uri, entry->d_name);
                }
                if (length < 0 || (size_t)length >= sizeof(full_uri)) continue;

                char escaped_uri[PATH_SIZE];
                char escaped_name[PATH_SIZE];
                html_escape(full_uri, escaped_uri, sizeof(escaped_uri));
                html_escape(entry->d_name, escaped_name, sizeof(escaped_name));
                char line[PATH_SIZE * 2];
                int line_length = snprintf(line, sizeof(line),
                                           "<li><a href=\"%s\">%s</a></li>",
                                           escaped_uri, escaped_name);
                if (line_length < 0 || (size_t)line_length >= sizeof(line)) continue;
                APPEND_BODY(line);
            }
            closedir(dir);
            APPEND_BODY("</ul></body></html>");
            body[body_length] = '\0';

            char header[BUFFER_SIZE];
            int header_length = snprintf(header, sizeof(header),
                "HTTP/1.1 200 OK\r\n"
                "Server: webserver-c\r\n"
                "Content-Length: %zu\r\n"
                "Content-Type: text/html\r\n"
                "Connection: close\r\n\r\n",
                body_length);
            if (header_length >= 0 && (size_t)header_length < sizeof(header) &&
                send_all(socket_fd, header, (size_t)header_length) == 0 &&
                !parsed_request.is_head) {
                send_all(socket_fd, body, body_length);
            }
#undef APPEND_BODY
        }
    } else if (S_ISREG(st.st_mode)) {
        int file_fd = open(resolved, O_RDONLY | O_NOFOLLOW);
        if (file_fd >= 0) {
            struct stat file_stat;
            if (fstat(file_fd, &file_stat) == 0 && S_ISREG(file_stat.st_mode)) {
                char header[BUFFER_SIZE];
                int header_length = snprintf(header, sizeof(header),
                    "HTTP/1.1 200 OK\r\n"
                    "Server: webserver-c\r\n"
                    "Content-Length: %jd\r\n"
                    "Content-Type: %s\r\n"
                    "Connection: close\r\n\r\n",
                    (intmax_t)file_stat.st_size, get_mime_type(resolved));
                if (header_length >= 0 && (size_t)header_length < sizeof(header) &&
                    send_all(socket_fd, header, (size_t)header_length) == 0 &&
                    !parsed_request.is_head) {
                    char file_buffer[BUFFER_SIZE];
                    ssize_t bytes_read;
                    while ((bytes_read = read(file_fd, file_buffer, sizeof(file_buffer))) > 0) {
                        if (send_all(socket_fd, file_buffer, (size_t)bytes_read) != 0) break;
                    }
                }
                close(file_fd);
                close(socket_fd);
                return NULL;
            }
            close(file_fd);
        }
        send_response(socket_fd, "500 Internal Server Error", "text/html",
                      "<h1>500 Internal Server Error</h1>", parsed_request.is_head);
    } else {
        send_response(socket_fd, "404 Not Found", "text/html",
                      "<h1>404 Not Found</h1>", parsed_request.is_head);
    }

    close(socket_fd);
    return NULL;
}

int main(void) {
    if (realpath(FILE_LOC, document_root) == NULL) {
        perror("webserver (document root)");
        fprintf(stderr, "Create the '%s' directory before starting the server.\n", FILE_LOC);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) {
        perror("webserver (socket)");
        return 1;
    }

    int reuse_address = 1;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse_address, sizeof(reuse_address)) != 0) {
        perror("webserver (setsockopt)");
        close(socket_fd);
        return 1;
    }

    struct sockaddr_in host_addr;
    memset(&host_addr, 0, sizeof(host_addr));
    host_addr.sin_family = AF_INET;
    host_addr.sin_port = htons(PORT);
    host_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(socket_fd, (struct sockaddr*)&host_addr, sizeof(host_addr)) != 0) {
        perror("webserver (bind)");
        close(socket_fd);
        return 1;
    }

    if (listen(socket_fd, SOMAXCONN) != 0) {
        perror("webserver (listen)");
        close(socket_fd);
        return 1;
    }

    printf("Server is listening on port %d\n", PORT);

    for (;;) {
        int* client_socket = malloc(sizeof(*client_socket));
        if (!client_socket) {
            perror("webserver (malloc)");
            continue;
        }

        struct sockaddr_in client_addr;
        socklen_t client_addrlen = sizeof(client_addr);
        *client_socket = accept(socket_fd, (struct sockaddr*)&client_addr, &client_addrlen);
        if (*client_socket < 0) {
            if (errno == EINTR) {
                free(client_socket);
                continue;
            }
            perror("webserver (accept)");
            free(client_socket);
            continue;
        }

        pthread_t thread;
        int create_result = pthread_create(&thread, NULL, handle_client, client_socket);
        if (create_result != 0) {
            errno = create_result;
            perror("webserver (pthread_create)");
            close(*client_socket);
            free(client_socket);
        } else {
            pthread_detach(thread);
        }
    }
}
