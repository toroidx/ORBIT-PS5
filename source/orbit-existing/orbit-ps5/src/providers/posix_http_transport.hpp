#pragma once

#include "providers/http_transport.hpp"

namespace orbit {

// Portable BSD/POSIX TCP socket HTTP/1.1 client.
// Supports local LAN plain HTTP (no TLS/OpenSSL dependency, no internet required),
// non-blocking connect timeout, Content-Length & chunked decoding, and SSE line callbacks.
// Note: Verify poll()/getaddrinfo() behavior under your specific PS5 14.42 ELF loader sandbox.
class PosixHttpTransport : public IHttpTransport {
 public:
  HttpResponse execute(const HttpRequest& request) override;
};

}  // namespace orbit
