# C HTTP server

Lightweight HTTP  server written in C with concurrency, file serving, directory listings and other features.


## Building
### Requirements
- C Compiler
- CMake 3.10+

### Build Instructions

Clone the repository:
```
git clone https://github.com/ihsanfz/http-server.git
cd http-server
```

Build the project:
```
cmake -S . -B build
cmake --build build
cd build
```

Create server root directory (add files to be served here):
```
mkdir files
```

Run the server:
```
./httpserver
```

## Screenshots
| Website served by the HTTP server | Directory listing when index.html is not present |
| --- | --- |
| ![Website](screenshots/website.png "Website") | ![Directory listing](screenshots/dirlist.png "Directory listing") |



## References
https://bruinsslot.jp/articles/simple-http-webserver-in-c/
