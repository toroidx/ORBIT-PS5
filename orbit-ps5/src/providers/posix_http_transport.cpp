#include "providers/posix_http_transport.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace orbit {

namespace {

std::int64_t monotonic_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string to_lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool set_nonblocking(int fd) {
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return false;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int connect_with_timeout(const std::string& host,
                         std::uint16_t port,
                         int timeout_ms,
                         std::string& error_out) {
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  const std::string port_str = std::to_string(port);
  struct addrinfo* res = nullptr;
  const int gai = getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
  if (gai != 0) {
    error_out = std::string("Host lookup failed: ") + gai_strerror(gai);
    return -1;
  }

  int connected_fd = -1;
  for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
    const int fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd < 0) continue;

    if (!set_nonblocking(fd)) {
      close(fd);
      continue;
    }

    const int rc = connect(fd, p->ai_addr, p->ai_addrlen);
    if (rc == 0) {
      connected_fd = fd;
      break;
    }
    if (errno != EINPROGRESS) {
      error_out = std::string("Connect failed: ") + std::strerror(errno);
      close(fd);
      continue;
    }

    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    const int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) {
      error_out = pr == 0 ? "Connection timed out" : std::string("Poll failed: ") + std::strerror(errno);
      close(fd);
      continue;
    }

    int so_err = 0;
    socklen_t len = sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) != 0 || so_err != 0) {
      error_out = std::string("Connection refused/failed: ") +
                  std::strerror(so_err != 0 ? so_err : errno);
      close(fd);
      continue;
    }

    connected_fd = fd;
    break;
  }

  freeaddrinfo(res);
  if (connected_fd < 0 && error_out.empty()) {
    error_out = "Unable to connect to endpoint";
  }
  return connected_fd;
}

bool send_all(int fd, const std::string& data, int timeout_ms, std::string& error_out) {
  std::size_t sent = 0;
  const std::int64_t deadline = monotonic_ms() + timeout_ms;
  while (sent < data.size()) {
    const int remaining = static_cast<int>(deadline - monotonic_ms());
    if (remaining <= 0) {
      error_out = "Send timed out";
      return false;
    }
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    const int pr = poll(&pfd, 1, remaining);
    if (pr <= 0) {
      error_out = pr == 0 ? "Send timed out" : std::string("Send poll failed: ") + std::strerror(errno);
      return false;
    }
    const ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      error_out = std::string("Send failed: ") + std::strerror(errno);
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

std::string decode_chunked(const std::string& raw) {
  std::string out;
  std::size_t pos = 0;
  while (pos < raw.size()) {
    const std::size_t crlf = raw.find("\r\n", pos);
    if (crlf == std::string::npos) break;
    std::string size_line = raw.substr(pos, crlf - pos);
    const std::size_t semi = size_line.find(';');
    if (semi != std::string::npos) size_line = size_line.substr(0, semi);
    char* endptr = nullptr;
    const unsigned long chunk_len = std::strtoul(size_line.c_str(), &endptr, 16);
    if (!endptr || chunk_len == 0) break;
    pos = crlf + 2;
    if (pos + chunk_len > raw.size()) {
      out.append(raw, pos, raw.size() - pos);
      break;
    }
    out.append(raw, pos, chunk_len);
    pos += chunk_len + 2;  // skip trailing CRLF
  }
  return out;
}

}  // namespace

HttpResponse PosixHttpTransport::execute(const HttpRequest& request) {
  HttpResponse resp;
  const std::int64_t started = monotonic_ms();

  if (request.host.empty() || request.port == 0) {
    resp.error = "Invalid HTTP host or port";
    return resp;
  }

  std::string err;
  const int fd = connect_with_timeout(request.host, request.port, request.connect_timeout_ms, err);
  if (fd < 0) {
    resp.error = err;
    return resp;
  }

  std::ostringstream req_stream;
  req_stream << request.method << " " << request.path << " HTTP/1.1\r\n";
  req_stream << "Host: " << request.host << ":" << request.port << "\r\n";
  req_stream << "Connection: close\r\n";

  bool has_content_length = false;
  for (const auto& h : request.headers) {
    if (to_lower(h.first) == "content-length") has_content_length = true;
    req_stream << h.first << ": " << h.second << "\r\n";
  }
  if (!request.body.empty() && !has_content_length) {
    req_stream << "Content-Length: " << request.body.size() << "\r\n";
  }
  req_stream << "\r\n";
  if (!request.body.empty()) {
    req_stream << request.body;
  }

  if (!send_all(fd, req_stream.str(), request.connect_timeout_ms, err)) {
    close(fd);
    resp.error = err;
    return resp;
  }

  std::string raw_buffer;
  bool headers_parsed = false;
  bool is_chunked = false;
  std::size_t content_length = 0;
  bool has_length = false;
  std::string sse_line_buf;

  const std::int64_t read_deadline = monotonic_ms() + request.read_timeout_ms;
  char chunk[4096];

  while (true) {
    const int remaining = static_cast<int>(read_deadline - monotonic_ms());
    if (remaining <= 0) {
      close(fd);
      resp.error = "Read timed out";
      return resp;
    }

    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, remaining);
    if (pr < 0) {
      if (errno == EINTR) continue;
      close(fd);
      resp.error = std::string("Receive poll failed: ") + std::strerror(errno);
      return resp;
    }
    if (pr == 0) {
      close(fd);
      resp.error = "Read timed out";
      return resp;
    }

    const ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      close(fd);
      resp.error = std::string("Receive failed: ") + std::strerror(errno);
      return resp;
    }
    if (n == 0) break;  // EOF

    raw_buffer.append(chunk, static_cast<std::size_t>(n));

    const bool was_headers_parsed = headers_parsed;
    if (!headers_parsed) {
      const std::size_t hdr_end = raw_buffer.find("\r\n\r\n");
      if (hdr_end != std::string::npos) {
        headers_parsed = true;
        const std::string header_block = raw_buffer.substr(0, hdr_end);
        const std::string initial_body = raw_buffer.substr(hdr_end + 4);
        raw_buffer = initial_body;
        if (request.on_line) {
          sse_line_buf = initial_body;
        }

        std::istringstream hss(header_block);
        std::string line;
        if (std::getline(hss, line)) {
          // HTTP/1.1 200 OK
          const std::size_t sp = line.find(' ');
          if (sp != std::string::npos) {
            resp.status_code = std::atoi(line.c_str() + sp + 1);
          }
        }
        while (std::getline(hss, line)) {
          if (!line.empty() && line.back() == '\r') line.pop_back();
          const std::size_t colon = line.find(':');
          if (colon == std::string::npos) continue;
          const std::string key = to_lower(line.substr(0, colon));
          std::string val = line.substr(colon + 1);
          while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
          if (key == "transfer-encoding" && to_lower(val).find("chunked") != std::string::npos) {
            is_chunked = true;
          } else if (key == "content-length") {
            content_length = static_cast<std::size_t>(std::strtoull(val.c_str(), nullptr, 10));
            has_length = true;
          }
        }
      }
    }

    if (headers_parsed && request.on_line) {
      if (was_headers_parsed) {
        sse_line_buf.append(chunk, static_cast<std::size_t>(n));
      }
      std::size_t nl;
      while ((nl = sse_line_buf.find('\n')) != std::string::npos) {
        std::string line = sse_line_buf.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        sse_line_buf.erase(0, nl + 1);
        request.on_line(line);
      }
    }

    if (headers_parsed && has_length && raw_buffer.size() >= content_length) {
      break;
    }
  }

  close(fd);
  resp.latency_ms = monotonic_ms() - started;

  if (!headers_parsed) {
    resp.error = "Incomplete HTTP response received";
    return resp;
  }

  resp.transport_ok = true;
  resp.body = is_chunked ? decode_chunked(raw_buffer) : raw_buffer;
  return resp;
}

}  // namespace orbit
