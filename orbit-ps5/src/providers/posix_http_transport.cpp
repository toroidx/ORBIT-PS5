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
#include <limits>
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

std::string trim_ows(std::string s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
  return s;
}

bool set_nonblocking(int fd) {
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return false;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int clamp_timeout_ms(int ms, int fallback_ms) {
  const int v = ms > 0 ? ms : fallback_ms;
  if (v <= 0) return 1000;
  return std::clamp(v, 100, 300000);
}

int connect_with_timeout(const std::string& host,
                         std::uint16_t port,
                         int timeout_ms,
                         TransportErrorKind& kind_out,
                         std::string& error_out) {
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  const std::string port_str = std::to_string(port);
  struct addrinfo* res = nullptr;
  const int gai = getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
  if (gai != 0) {
    kind_out = TransportErrorKind::NetworkError;
#if defined(__PROSPERO__)
    error_out = "Host lookup failed (gai=" + std::to_string(gai) + ")";
#else
    error_out = std::string("Host lookup failed: ") + gai_strerror(gai);
#endif
    return -1;
  }

  int connected_fd = -1;
  bool timed_out = false;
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
      if (pr == 0) {
        timed_out = true;
        error_out = "Connection timed out";
      } else {
        error_out = std::string("Poll failed: ") + std::strerror(errno);
      }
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
  if (connected_fd < 0) {
    kind_out = timed_out ? TransportErrorKind::ConnectTimeout : TransportErrorKind::NetworkError;
    if (error_out.empty()) {
      error_out = "Unable to connect to endpoint";
    }
  }
  return connected_fd;
}

bool send_all(int fd,
              const std::string& data,
              int timeout_ms,
              const std::shared_ptr<std::atomic<bool>>& cancel_flag,
              TransportErrorKind& kind_out,
              std::string& error_out) {
  std::size_t sent = 0;
  const std::int64_t deadline = monotonic_ms() + timeout_ms;
  while (sent < data.size()) {
    if (cancel_flag && cancel_flag->load()) {
      kind_out = TransportErrorKind::Cancelled;
      error_out = "Request cancelled";
      return false;
    }
    const int remaining = static_cast<int>(deadline - monotonic_ms());
    if (remaining <= 0) {
      kind_out = TransportErrorKind::WriteTimeout;
      error_out = "Send timed out";
      return false;
    }
    const int wait_ms = cancel_flag ? std::min(remaining, 100) : remaining;
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    const int pr = poll(&pfd, 1, wait_ms);
    if (pr == 0 && cancel_flag) {
      continue;
    }
    if (pr <= 0) {
      kind_out = pr == 0 ? TransportErrorKind::WriteTimeout : TransportErrorKind::NetworkError;
      error_out = pr == 0 ? "Send timed out"
                          : std::string("Send poll failed: ") + std::strerror(errno);
      return false;
    }
    const ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      kind_out = TransportErrorKind::NetworkError;
      error_out = std::string("Send failed: ") + std::strerror(errno);
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

// Incremental RFC 7230 chunked transfer decoder.
// Decodes framing strictly before body accumulation or SSE line parsing so chunk-size
// markers and split boundaries never leak into event payloads.
class ChunkedDecoder {
 public:
  bool done() const { return state_ == State::Done; }
  bool failed() const { return state_ == State::Error; }
  const std::string& error() const { return error_; }

  void feed(const char* data, std::size_t len, std::string& decoded_out) {
    if (len == 0 || state_ == State::Done || state_ == State::Error) return;
    buf_.append(data, len);

    while (state_ != State::Done && state_ != State::Error) {
      if (state_ == State::ReadSize) {
        const std::size_t lf = buf_.find('\n');
        if (lf == std::string::npos) return;
        std::string line = buf_.substr(0, lf);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        buf_.erase(0, lf + 1);

        const std::size_t semi = line.find(';');
        if (semi != std::string::npos) line = line.substr(0, semi);
        line = trim_ows(line);
        if (line.empty()) {
          fail("Empty HTTP chunk size line");
          return;
        }
        for (unsigned char c : line) {
          if (!std::isxdigit(c)) {
            fail("Invalid hex digit in HTTP chunk size");
            return;
          }
        }

        errno = 0;
        char* endptr = nullptr;
        const unsigned long long chunk_len = std::strtoull(line.c_str(), &endptr, 16);
        if (errno == ERANGE || endptr == nullptr || *endptr != '\0' ||
            chunk_len > kMaxSingleChunkBytes) {
          fail("HTTP chunk size out of bounds");
          return;
        }

        if (chunk_len == 0) {
          state_ = State::ReadTrailers;
        } else {
          remaining_ = static_cast<std::size_t>(chunk_len);
          state_ = State::ReadData;
        }
      } else if (state_ == State::ReadData) {
        if (buf_.empty()) return;
        const std::size_t take = std::min(remaining_, buf_.size());
        decoded_out.append(buf_, 0, take);
        buf_.erase(0, take);
        remaining_ -= take;
        if (remaining_ == 0) {
          state_ = State::ReadDataCrlf;
        }
      } else if (state_ == State::ReadDataCrlf) {
        if (buf_.empty()) return;
        if (buf_.front() == '\r') {
          if (buf_.size() < 2) return;
          if (buf_[1] != '\n') {
            fail("Malformed CRLF after HTTP chunk data");
            return;
          }
          buf_.erase(0, 2);
        } else if (buf_.front() == '\n') {
          buf_.erase(0, 1);
        } else {
          fail("Missing line terminator after HTTP chunk data");
          return;
        }
        state_ = State::ReadSize;
      } else if (state_ == State::ReadTrailers) {
        const std::size_t lf = buf_.find('\n');
        if (lf == std::string::npos) return;
        std::string line = buf_.substr(0, lf);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        buf_.erase(0, lf + 1);
        if (line.empty()) {
          state_ = State::Done;
          return;
        }
      }
    }
  }

 private:
  enum class State { ReadSize, ReadData, ReadDataCrlf, ReadTrailers, Done, Error };
  static constexpr unsigned long long kMaxSingleChunkBytes = 64ULL * 1024ULL * 1024ULL;

  State state_ = State::ReadSize;
  std::size_t remaining_ = 0;
  std::string buf_;
  std::string error_;

  void fail(const char* msg) {
    state_ = State::Error;
    error_ = msg;
  }
};

// Buffers decoded response bytes and emits complete lines (stripping trailing \r).
// Handles multiple lines per read, lines split across reads, and trailing EOF flush.
class LineEmitter {
 public:
  explicit LineEmitter(const std::function<void(const std::string&)>& cb) : cb_(cb) {}

  void feed(const std::string& bytes) {
    if (!cb_ || bytes.empty()) return;
    buf_.append(bytes);
    std::size_t nl = std::string::npos;
    while ((nl = buf_.find('\n')) != std::string::npos) {
      std::string line = buf_.substr(0, nl);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      buf_.erase(0, nl + 1);
      cb_(line);
    }
  }

  void flush() {
    if (!cb_ || buf_.empty()) return;
    std::string line = std::move(buf_);
    buf_.clear();
    if (!line.empty() && line.back() == '\r') line.pop_back();
    cb_(line);
  }

 private:
  const std::function<void(const std::string&)>& cb_;
  std::string buf_;
};

}  // namespace

HttpResponse PosixHttpTransport::execute(const HttpRequest& request) {
  HttpResponse resp;
  const std::int64_t started = monotonic_ms();

  if (request.host.empty() || request.port == 0) {
    resp.error_kind = TransportErrorKind::InvalidRequest;
    resp.error = "Invalid HTTP host or port";
    return resp;
  }

  const int connect_ms = clamp_timeout_ms(request.connect_timeout_ms, 4000);
  const int write_ms = clamp_timeout_ms(request.write_timeout_ms, connect_ms);
  const int header_ms = clamp_timeout_ms(request.header_timeout_ms, request.read_timeout_ms);
  const int idle_ms = clamp_timeout_ms(request.stream_idle_timeout_ms, request.read_timeout_ms);
  const int total_read_ms = clamp_timeout_ms(request.read_timeout_ms, 30000);

  if (request.cancel_flag && request.cancel_flag->load()) {
    resp.error_kind = TransportErrorKind::Cancelled;
    resp.error = "Request cancelled";
    return resp;
  }

  TransportErrorKind err_kind = TransportErrorKind::None;
  std::string err;
  const int fd = connect_with_timeout(request.host, request.port, connect_ms, err_kind, err);
  if (fd < 0) {
    resp.error_kind = err_kind;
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

  if (!send_all(fd, req_stream.str(), write_ms, request.cancel_flag, err_kind, err)) {
    close(fd);
    resp.error_kind = err_kind;
    resp.error = err;
    return resp;
  }

  std::string header_buf;
  bool headers_parsed = false;
  bool is_chunked = false;
  bool has_length = false;
  std::size_t content_length = 0;

  ChunkedDecoder chunk_decoder;
  LineEmitter line_emitter(request.on_line);

  auto consume_body_bytes = [&](const char* data, std::size_t len) -> bool {
    if (len == 0) return true;
    std::string decoded;
    if (is_chunked) {
      chunk_decoder.feed(data, len, decoded);
      if (chunk_decoder.failed()) {
        resp.error_kind = TransportErrorKind::ProtocolError;
        resp.error = chunk_decoder.error();
        return false;
      }
    } else {
      decoded.assign(data, len);
      if (has_length && resp.body.size() + decoded.size() > content_length) {
        decoded.resize(content_length - resp.body.size());
      }
    }
    if (!decoded.empty()) {
      resp.body.append(decoded);
      if (request.on_line) {
        line_emitter.feed(decoded);
      }
    }
    return true;
  };

  std::int64_t read_deadline = monotonic_ms() + header_ms;
  char chunk[4096];
  bool transport_failed = false;

  while (true) {
    if (request.cancel_flag && request.cancel_flag->load()) {
      resp.error_kind = TransportErrorKind::Cancelled;
      resp.error = "Request cancelled";
      transport_failed = true;
      break;
    }
    const int remaining = static_cast<int>(read_deadline - monotonic_ms());
    if (remaining <= 0) {
      resp.error_kind =
          headers_parsed ? TransportErrorKind::ReadTimeout : TransportErrorKind::HeaderTimeout;
      resp.error = headers_parsed ? "Read timed out" : "Header timed out";
      transport_failed = true;
      break;
    }

    const int wait_ms = request.cancel_flag ? std::min(remaining, 100) : remaining;
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, wait_ms);
    if (pr < 0) {
      if (errno == EINTR) continue;
      resp.error_kind = TransportErrorKind::NetworkError;
      resp.error = std::string("Receive poll failed: ") + std::strerror(errno);
      transport_failed = true;
      break;
    }
    if (pr == 0) {
      if (request.cancel_flag) continue;
      resp.error_kind =
          headers_parsed ? TransportErrorKind::ReadTimeout : TransportErrorKind::HeaderTimeout;
      resp.error = headers_parsed ? "Read timed out" : "Header timed out";
      transport_failed = true;
      break;
    }

    const ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      resp.error_kind = TransportErrorKind::NetworkError;
      resp.error = std::string("Receive failed: ") + std::strerror(errno);
      transport_failed = true;
      break;
    }
    if (n == 0) break;  // EOF

    if (headers_parsed && request.on_line) {
      // Refresh streaming idle deadline upon receiving bytes.
      read_deadline = monotonic_ms() + idle_ms;
    }

    if (!headers_parsed) {
      header_buf.append(chunk, static_cast<std::size_t>(n));
      std::size_t hdr_end = header_buf.find("\r\n\r\n");
      std::size_t sep_len = 4;
      if (hdr_end == std::string::npos) {
        hdr_end = header_buf.find("\n\n");
        sep_len = 2;
      }
      if (hdr_end == std::string::npos) {
        if (header_buf.size() > 65536) {
          resp.error_kind = TransportErrorKind::ProtocolError;
          resp.error = "HTTP response headers exceeded maximum size";
          transport_failed = true;
          break;
        }
        continue;
      }

      headers_parsed = true;
      read_deadline = monotonic_ms() + (request.on_line ? idle_ms : total_read_ms);
      const std::string header_block = header_buf.substr(0, hdr_end);
      const std::string initial_body = header_buf.substr(hdr_end + sep_len);
      header_buf.clear();

      std::istringstream hss(header_block);
      std::string line;
      if (std::getline(hss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t sp = line.find(' ');
        if (sp != std::string::npos) {
          resp.status_code = std::atoi(line.c_str() + sp + 1);
        }
      }
      while (std::getline(hss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = to_lower(trim_ows(line.substr(0, colon)));
        const std::string val = trim_ows(line.substr(colon + 1));
        resp.headers.emplace_back(key, val);

        if (key == "transfer-encoding" && to_lower(val).find("chunked") != std::string::npos) {
          is_chunked = true;
        } else if (key == "content-length") {
          errno = 0;
          char* endptr = nullptr;
          const unsigned long long len = std::strtoull(val.c_str(), &endptr, 10);
          if (errno == 0 && endptr != nullptr && *endptr == '\0' &&
              len <= static_cast<unsigned long long>(std::numeric_limits<std::size_t>::max())) {
            content_length = static_cast<std::size_t>(len);
            has_length = true;
          }
        }
      }

      // Per RFC 7230 §3.3.3, Transfer-Encoding takes precedence over Content-Length.
      if (is_chunked) {
        has_length = false;
      }

      if (!consume_body_bytes(initial_body.data(), initial_body.size())) {
        transport_failed = true;
        break;
      }
    } else {
      if (!consume_body_bytes(chunk, static_cast<std::size_t>(n))) {
        transport_failed = true;
        break;
      }
    }

    if ((is_chunked && chunk_decoder.done()) ||
        (has_length && resp.body.size() >= content_length)) {
      break;
    }
  }

  close(fd);
  resp.latency_ms = monotonic_ms() - started;

  if (transport_failed) {
    return resp;
  }

  if (!headers_parsed) {
    resp.error_kind = TransportErrorKind::ProtocolError;
    resp.error = "Incomplete HTTP response received";
    return resp;
  }

  if (is_chunked && !chunk_decoder.done()) {
    resp.error_kind = TransportErrorKind::ProtocolError;
    resp.error = "Incomplete chunked HTTP response: EOF before terminating chunk";
    return resp;
  }

  if (has_length && resp.body.size() < content_length) {
    resp.error_kind = TransportErrorKind::ProtocolError;
    resp.error = "Incomplete HTTP response: received " + std::to_string(resp.body.size()) +
                 " of " + std::to_string(content_length) + " bytes";
    return resp;
  }

  // Safely flush a final trailing event line that arrived without a terminating '\n'.
  if (request.on_line) {
    line_emitter.flush();
  }

  resp.transport_ok = true;
  return resp;
}

}  // namespace orbit
