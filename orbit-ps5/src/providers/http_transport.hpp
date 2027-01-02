#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/types.hpp"

namespace orbit {

struct HttpRequest {
  std::string method = "GET";  // GET | POST
  std::string host;
  std::uint16_t port = 8080;
  std::string path = "/v1/models";
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  int connect_timeout_ms = 4000;
  int read_timeout_ms = 30000;
  // Separate optional timeouts (<= 0 falls back to connect_timeout_ms / read_timeout_ms).
  int write_timeout_ms = 0;
  int header_timeout_ms = 0;
  int stream_idle_timeout_ms = 0;
  // Optional cooperative cancellation flag checked during send/receive poll loops.
  std::shared_ptr<std::atomic<bool>> cancel_flag;
  // Optional callback invoked per line when streaming SSE responses.
  std::function<void(const std::string& line)> on_line;
};

struct HttpResponse {
  bool transport_ok = false;
  int status_code = 0;
  std::int64_t latency_ms = -1;
  std::vector<std::pair<std::string, std::string>> headers;  // Lowercased header names
  std::string body;
  std::string error;
  TransportErrorKind error_kind = TransportErrorKind::None;

  std::string get_header(const std::string& lower_name) const {
    for (const auto& h : headers) {
      if (h.first == lower_name) return h.second;
    }
    return {};
  }
};

class IHttpTransport {
 public:
  virtual ~IHttpTransport() = default;
  virtual HttpResponse execute(const HttpRequest& request) = 0;
};

}  // namespace orbit
