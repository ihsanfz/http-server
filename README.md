# C HTTP server

Lightweight, multithreaded HTTP/1.1 server written in C with `GET` and `HEAD` support, required `Host` header validation, static file serving, and directory listings.


## Building
### Requirements
- C Compiler
- CMake 3.16+

### Build Instructions

Clone the repository:
```
git clone https://github.com/ihsanfz/http-server.git
cd http-server
```

Create server root directory (add files to be served here):
```
mkdir files
```

Build the project:
```
cmake -S . -B build
cmake --build build
```

Run the server:
```
./build/httpserver
```

## Screenshots
| Website served by the HTTP server | Directory listing when index.html is not present |
| --- | --- |
| ![Website](screenshots/website.png "Website") | ![Directory listing](screenshots/dirlist.png "Directory listing") |



## References
https://bruinsslot.jp/articles/simple-http-webserver-in-c/
