#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/config_store.hpp"
#include "orbit_app.hpp"
#include "orbit_ui_state.hpp"
#include "providers/http_transport.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace fs = std::filesystem;

namespace {

int g_checks = 0;

void check(bool cond, const char* expr, int line) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
    std::exit(1);
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct ScopedTempDir {
  fs::path path;
  explicit ScopedTempDir(const std::string& tag) {
    std::string tmpl = "/tmp/orbit_stage4_" + tag + "_XXXXXX";
    char* created = mkdtemp(tmpl.data());
    CHECK(created != nullptr);
    path = created;
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string read_file_all(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

void set_env_var(const char* name, const char* val) {
  if (val) {
    setenv(name, val, 1);
  } else {
    unsetenv(name);
  }
}

// Minimal loopback HTTP server simulating ORBIT-Android-Host (Ktor 3.0.3 CIO contract).
class MockAndroidHostServer {
 public:
  struct RequestRecord {
    std::string method;
    std::string target;
    std::string auth_header;
    std::string body;
  };

  std::string expected_token = "s4_test_secret_token_9876543210";
  std::atomic<int> health_status{200};
  std::atomic<int> models_status{200};
  std::atomic<int> chat_status{200};
  std::atomic<bool> health_malformed{false};
  std::atomic<bool> models_empty{false};
  std::atomic<int> chat_delay_ms{0};
  std::string model_id = "qwen3.5-android-q4";
  std::string reply_text = "Android host response ok.";

  bool start() {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return false;
    int yes = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
    port_ = ntohs(addr.sin_port);
    if (::listen(listen_fd_, 16) != 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
    running_.store(true);
    thread_ = std::thread([this] { serve(); });
    return true;
  }

  void stop() {
    if (!running_.exchange(false)) return;
    if (listen_fd_ >= 0) {
      ::shutdown(listen_fd_, SHUT_RDWR);
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
    if (thread_.joinable()) thread_.join();
  }

  ~MockAndroidHostServer() { stop(); }

  std::uint16_t port() const { return port_; }

  std::vector<RequestRecord> requests() const {
    std::lock_guard<std::mutex> lock(mu_);
    return requests_;
  }

  void clear_requests() {
    std::lock_guard<std::mutex> lock(mu_);
    requests_.clear();
  }

  int count_target(const std::string& target) const {
    std::lock_guard<std::mutex> lock(mu_);
    int n = 0;
    for (const auto& r : requests_) {
      if (r.target == target) ++n;
    }
    return n;
  }

 private:
  void send_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
      const ssize_t w = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
      if (w <= 0) break;
      off += static_cast<std::size_t>(w);
    }
  }

  void send_http(int fd, int code, const char* reason, const std::string& ctype, const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << code << " " << reason << "\r\n"
        << "Content-Type: " << ctype << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    send_all(fd, oss.str());
  }

  bool authorized(const std::string& auth_header) const {
    return expected_token.empty() || auth_header == ("Bearer " + expected_token);
  }

  void handle_client(int fd) {
    std::string raw;
    char buf[4096];
    std::size_t header_end = std::string::npos;
    std::size_t content_len = 0;

    while (raw.size() < 65536) {
      const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      raw.append(buf, static_cast<std::size_t>(n));
      if (header_end == std::string::npos) {
        header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos) {
          std::istringstream hss(raw.substr(0, header_end));
          std::string line;
          while (std::getline(hss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string lower = line;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (lower.rfind("content-length:", 0) == 0) {
              content_len = static_cast<std::size_t>(std::strtoul(line.c_str() + 15, nullptr, 10));
            }
          }
        }
      }
      if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_len) {
        break;
      }
    }

    if (header_end == std::string::npos) {
      ::close(fd);
      return;
    }

    std::istringstream hss(raw.substr(0, header_end));
    std::string req_line;
    std::getline(hss, req_line);
    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();
    std::istringstream rls(req_line);
    RequestRecord rec;
    rls >> rec.method >> rec.target;
    std::string line;
    while (std::getline(hss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::string lower = line;
      for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (lower.rfind("authorization:", 0) == 0) {
        std::string v = line.substr(14);
        while (!v.empty() && v.front() == ' ') v.erase(v.begin());
        rec.auth_header = v;
      }
    }
    rec.body = raw.substr(header_end + 4);
    {
      std::lock_guard<std::mutex> lock(mu_);
      requests_.push_back(rec);
    }

    if (rec.method == "GET" && rec.target == "/health") {
      const int st = health_status.load();
      if (st != 200) {
        send_http(fd, st, "Error", "application/json", R"({"status":"degraded"})");
      } else if (health_malformed.load()) {
        send_http(fd, 200, "OK", "application/json", "{not-valid-json");
      } else {
        send_http(fd, 200, "OK", "application/json", R"({"status":"ok"})");
      }
    } else if (rec.method == "GET" && rec.target == "/v1/models") {
      const int st = models_status.load();
      if (st != 200) {
        send_http(fd, st, st == 401 ? "Unauthorized" : (st == 429 ? "Too Many Requests" : "Error"),
                  "application/json",
                  R"({"error":{"message":"mock error","type":"server_error"}})");
      } else if (!authorized(rec.auth_header)) {
        send_http(fd, 401, "Unauthorized", "application/json",
                  R"({"error":{"message":"invalid key","type":"auth_error"}})");
      } else if (models_empty.load()) {
        send_http(fd, 200, "OK", "application/json", R"({"object":"list","data":[]})");
      } else {
        send_http(fd, 200, "OK", "application/json",
                  std::string(R"({"object":"list","data":[{"id":")") + model_id + R"("}]})");
      }
    } else if (rec.method == "POST" && rec.target == "/v1/chat/completions") {
      const int delay = chat_delay_ms.load();
      if (delay > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
      }
      const int st = chat_status.load();
      if (st != 200) {
        send_http(fd, st, st == 429 ? "Too Many Requests" : (st == 401 ? "Unauthorized" : "Error"),
                  "application/json",
                  R"({"error":{"message":"remote rejected","type":"api_error"}})");
      } else if (!authorized(rec.auth_header)) {
        send_http(fd, 401, "Unauthorized", "application/json",
                  R"({"error":{"message":"unauthorized","type":"auth_error"}})");
      } else {
        std::ostringstream sse;
        sse << "data: {\"id\":\"chatcmpl-s4\",\"model\":\"" << model_id
            << "\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"" << reply_text
            << "\"},\"finish_reason\":null}]}\n\n"
            << "data: {\"id\":\"chatcmpl-s4\",\"model\":\"" << model_id
            << "\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}],"
            << "\"usage\":{\"prompt_tokens\":14,\"completion_tokens\":5,\"total_tokens\":19}}\n\n"
            << "data: [DONE]\n\n";
        send_http(fd, 200, "OK", "text/event-stream", sse.str());
      }
    } else {
      send_http(fd, 404, "Not Found", "application/json", R"({"error":{"message":"not found"}})");
    }

    ::close(fd);
  }

  void serve() {
    while (running_.load()) {
      sockaddr_in cli{};
      socklen_t clen = sizeof(cli);
      const int cfd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&cli), &clen);
      if (cfd < 0) {
        if (!running_.load()) break;
        if (errno == EINTR) continue;
        break;
      }
      handle_client(cfd);
    }
  }

  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> running_{false};
  std::thread thread_;
  mutable std::mutex mu_;
  std::vector<RequestRecord> requests_;
};

// Deterministic transport to verify OpenAiHttpProvider::update_config_if_idle() while in flight.
class BlockingTransport : public orbit::IHttpTransport {
 public:
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};

  orbit::HttpResponse execute(const orbit::HttpRequest& request) override {
    entered.store(true);
    while (!release.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const std::string l1 =
        "data: {\"id\":\"c1\",\"model\":\"m1\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hi\"},\"finish_reason\":\"stop\"}]}";
    const std::string l2 = "data: [DONE]";
    if (request.on_line) {
      request.on_line(l1);
      request.on_line(l2);
    }
    orbit::HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.push_back({"content-type", "text/event-stream"});
    resp.body = l1 + "\n\n" + l2 + "\n\n";
    return resp;
  }
};

void test_validation_and_token_file() {
  std::string err;
  CHECK(orbit::is_valid_ipv4_or_host("192.168.1.50", &err));
  CHECK(orbit::is_valid_ipv4_or_host("127.0.0.1", &err));
  CHECK(orbit::is_valid_ipv4_or_host("android-host.local", &err));
  CHECK(orbit::is_valid_ipv4_or_host("phone-13r", &err));

  CHECK(!orbit::is_valid_ipv4_or_host("", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("http://192.168.1.50", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("192.168.1.50:8080", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("user@192.168.1.50", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("192.168.1.50/v1", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("192.168.1.999", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("192.168.01.5", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("bad host", &err));
  CHECK(!orbit::is_valid_ipv4_or_host("bad\nhost", &err));

  CHECK(orbit::normalize_path_prefix("") == "/v1");
  CHECK(orbit::normalize_path_prefix("v1") == "/v1");
  CHECK(orbit::normalize_path_prefix("//v1///") == "/v1");
  CHECK(orbit::normalize_path_prefix("/api//v1/") == "/api/v1");

  orbit::RemoteHostConfig rc;
  rc.host = "192.168.1.50";
  rc.port = 8080;
  rc.path_prefix = "//v1/";
  std::string label;
  CHECK(orbit::build_remote_endpoint_label(rc, label, &err));
  CHECK(label == "192.168.1.50:8080/v1");

  rc.max_tokens = 99999;
  orbit::sanitize_remote_host_config(rc);
  CHECK(rc.max_tokens == 4096);
  CHECK(rc.path_prefix == "/v1");

  const auto pcfg = orbit::build_remote_provider_config(rc, "tok_abc");
  CHECK(pcfg.target_mode == orbit::ProviderTargetMode::RemoteLanHost);
  CHECK(!pcfg.auto_fallback_offline);
  CHECK(!pcfg.remote_cancel_verified);
  CHECK(pcfg.api_key == "tok_abc");

  ScopedTempDir tmp("tok");
  const fs::path tok_path = tmp.path / "orbit_remote_token";
  CHECK(!orbit::save_secret_token_file(tok_path.string(), "", err));
  CHECK(!orbit::save_secret_token_file(tok_path.string(), "bad\ntoken", err));
  CHECK(!orbit::save_secret_token_file(tok_path.string(), std::string(1025, 'a'), err));

  std::string bad_nul("abc", 3);
  bad_nul.push_back('\0');
  bad_nul.push_back('d');
  CHECK(!orbit::save_secret_token_file(tok_path.string(), bad_nul, err));

  const std::string good_tok = "orbit_s4_token_0600_check";
  CHECK(orbit::save_secret_token_file(tok_path.string(), good_tok, err));
  struct stat st{};
  CHECK(::lstat(tok_path.c_str(), &st) == 0);
  CHECK(S_ISREG(st.st_mode));
  CHECK((st.st_mode & 0777) == 0600);

  std::string loaded;
  CHECK(orbit::load_secret_token_file(tok_path.string(), loaded, err));
  CHECK(loaded == good_tok);

  // Symlink target must be rejected.
  const fs::path sym_path = tmp.path / "sym_token";
  CHECK(::symlink(tok_path.c_str(), sym_path.c_str()) == 0);
  CHECK(!orbit::load_secret_token_file(sym_path.string(), loaded, err));
  CHECK(!orbit::save_secret_token_file(sym_path.string(), "another_tok", err));
  CHECK(!orbit::clear_secret_token_file(sym_path.string(), err));

  // Symlink temp file must be rejected.
  const fs::path real_tok2 = tmp.path / "orbit_remote_token_2";
  const fs::path real_tok2_tmp = tmp.path / "orbit_remote_token_2.tmp";
  CHECK(::symlink(tok_path.c_str(), real_tok2_tmp.c_str()) == 0);
  CHECK(!orbit::save_secret_token_file(real_tok2.string(), "another_tok", err));

  CHECK(orbit::clear_secret_token_file(tok_path.string(), err));
  CHECK(!fs::exists(tok_path));
}

void test_config_round_trip_no_secret() {
  ScopedTempDir tmp("cfg");
  const fs::path cfg_path = tmp.path / "orbit_config.json";
  const std::string secret = "SUPER_SECRET_REMOTE_KEY_DO_NOT_SAVE";

  orbit::RuntimeConfig cfg;
  cfg.active_target_mode = orbit::ProviderTargetMode::RemoteLanHost;
  cfg.remote_host.enabled = true;
  cfg.remote_host.host = "192.168.43.1";
  cfg.remote_host.port = 8080;
  cfg.remote_host.path_prefix = "/v1";
  cfg.remote_host.model = "my-android-model";
  cfg.remote_host.max_tokens = 1024;
  cfg.provider.api_key = secret;

  std::string err;
  CHECK(orbit::save_runtime_config(cfg_path.string(), cfg, err));
  const std::string raw = read_file_all(cfg_path);
  CHECK(raw.find(secret) == std::string::npos);
  CHECK(raw.find("api_key\"") == std::string::npos);
  CHECK(raw.find("remote_lan_host") != std::string::npos);

  orbit::RuntimeConfig loaded;
  CHECK(orbit::load_runtime_config(cfg_path.string(), loaded, err));
  CHECK(loaded.active_target_mode == orbit::ProviderTargetMode::RemoteLanHost);
  CHECK(loaded.remote_host.enabled);
  CHECK(loaded.remote_host.host == "192.168.43.1");
  CHECK(loaded.remote_host.port == 8080);
  CHECK(loaded.remote_host.model == "my-android-model");
  CHECK(loaded.remote_host.max_tokens == 1024);
  CHECK(loaded.provider.api_key.empty());
}

void test_provider_health_and_concurrency() {
  MockAndroidHostServer srv;
  CHECK(srv.start());

  orbit::PosixHttpTransport transport;
  orbit::RemoteHostConfig rc;
  rc.enabled = true;
  rc.host = "127.0.0.1";
  rc.port = srv.port();
  rc.path_prefix = "/v1";
  orbit::OpenAiHttpProvider provider(transport, orbit::build_remote_provider_config(rc, srv.expected_token));

  // Healthy + models present => Connected.
  auto t1 = provider.test_connection();
  CHECK(t1.ok);
  CHECK(t1.health.ok);
  CHECK(t1.status.state == orbit::EndpointState::Connected);
  CHECK(t1.selected_model == srv.model_id);

  // Healthy + empty models => ModelUnavailable (NOT Connected).
  srv.models_empty.store(true);
  auto t2 = provider.test_connection();
  CHECK(!t2.ok);
  CHECK(t2.health.ok);
  CHECK(t2.status.state == orbit::EndpointState::ModelUnavailable);
  srv.models_empty.store(false);

  // Healthy + 401 on /v1/models => AuthFailed.
  srv.models_status.store(401);
  auto t3 = provider.test_connection();
  CHECK(!t3.ok);
  CHECK(t3.status.state == orbit::EndpointState::AuthFailed);
  srv.models_status.store(200);

  // Malformed /health => test fails honestly.
  srv.health_malformed.store(true);
  auto h_bad = provider.check_health();
  CHECK(!h_bad.ok);
  srv.health_malformed.store(false);

  // Non-200 /health => test fails honestly.
  srv.health_status.store(503);
  auto t4 = provider.test_connection();
  CHECK(!t4.ok);
  CHECK(!t4.health.ok);
  srv.health_status.store(200);

  srv.stop();

  // update_config_if_idle() must reject mutations while a request is in flight.
  BlockingTransport bt;
  orbit::ProviderConfig bcfg;
  bcfg.host = "127.0.0.1";
  bcfg.port = 8080;
  bcfg.path_prefix = "/v1";
  orbit::OpenAiHttpProvider busy_provider(bt, bcfg);

  orbit::InferenceRequest req;
  orbit::ChatMessage um;
  um.role = orbit::MessageRole::User;
  um.content = "hello";
  req.messages.push_back(um);
  orbit::InferenceResponse resp;
  std::thread worker([&] { resp = busy_provider.complete(req); });
  while (!bt.entered.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  CHECK(busy_provider.is_request_in_flight());
  orbit::ProviderConfig mutated = bcfg;
  mutated.port = 9999;
  CHECK(!busy_provider.update_config_if_idle(mutated));
  CHECK(busy_provider.config_snapshot().port == 8080);

  bt.release.store(true);
  worker.join();
  CHECK(resp.ok);
  CHECK(busy_provider.update_config_if_idle(mutated));
  CHECK(busy_provider.config_snapshot().port == 9999);
}

void test_orbit_app_end_to_end() {
  MockAndroidHostServer srv;
  CHECK(srv.start());

  ScopedTempDir tmp("app");
  set_env_var("ORBIT_API_KEY", nullptr);

  // 1. Default LocalPs5 behavior & sync_runtime_endpoint() does not clobber remote config.
  {
    orbit::ps5::OrbitApp app;
    std::string err;
    CHECK(app.init(tmp.path.string(), 8081, {}, err));
    CHECK(app.provider_mode() == orbit::ProviderTargetMode::LocalPs5);

    auto snap0 = app.ui_snapshot();
    CHECK(!snap0.remote_cancel_verified);

    // Local offline fallback works when in LocalPs5 mode (acts as primary when server isn't serving).
    auto local_turn = app.ask_sync("Local hello");
    CHECK(local_turn.ok);
    CHECK(local_turn.assistant_message.is_fallback ||
          local_turn.assistant_message.provider_id == "offline-fallback");

    // Configure Android Remote Host and persist 0600 token file.
    orbit::RemoteHostConfig rc;
    rc.enabled = true;
    rc.host = "127.0.0.1";
    rc.port = srv.port();
    rc.path_prefix = "/v1";
    rc.max_tokens = 256;
    CHECK(app.update_remote_host_config(rc, err));
    CHECK(app.set_remote_api_key(srv.expected_token, /*persist_token_file=*/true, err));
    CHECK(app.has_remote_api_key());
    CHECK(app.remote_api_key_source() == "token-file");

    // Local sync must NOT overwrite persisted remote config.
    app.sync_runtime_endpoint(8081, "local-gguf", "LOCAL_KEY_123456", true);
    CHECK(app.remote_host_config().host == "127.0.0.1");
    CHECK(app.remote_host_config().port == srv.port());

    // Switch to RemoteLanHost.
    CHECK(app.set_provider_mode(orbit::ProviderTargetMode::RemoteLanHost, err));
    CHECK(app.provider_mode() == orbit::ProviderTargetMode::RemoteLanHost);

    // Explicit connection test + discovery.
    auto test_res = app.test_remote_connection();
    CHECK(test_res.ok);
    CHECK(app.ui_snapshot().remote_endpoint_state == orbit::EndpointState::Connected);
    CHECK(app.ui_snapshot().remote_discovered_model == srv.model_id);

    auto disc = app.discover_remote_models();
    CHECK(disc.ok);
    CHECK(!disc.models.empty());

    // Send a turn and verify NO per-turn model discovery + diagnostics + secret redaction.
    srv.clear_requests();
    std::string streamed;
    auto turn = app.ask_sync("Status check from PS5", [&](const std::string& d) { streamed += d; });
    CHECK(turn.ok);
    CHECK(!turn.assistant_message.is_fallback);
    CHECK(streamed == srv.reply_text);
    CHECK(srv.count_target("/v1/models") == 0);
    CHECK(srv.count_target("/v1/chat/completions") == 1);

    auto snap = app.ui_snapshot();
    CHECK(snap.remote_last_http_status == 200);
    CHECK(snap.remote_last_usage_reported);
    CHECK(snap.remote_last_prompt_tokens == 14);
    CHECK(snap.remote_last_completion_tokens == 5);
    CHECK(snap.remote_last_total_tokens == 19);
    CHECK(!snap.remote_cancel_verified);

    // Secret redaction check across config, status report, summary, and snapshot.
    CHECK(app.write_status_file(err));
    const std::string cfg_raw = read_file_all(tmp.path / "orbit_config.json");
    const std::string status_raw = read_file_all(tmp.path / "orbit_runtime_status.txt");
    const std::string summary = app.status_summary();
    CHECK(cfg_raw.find(srv.expected_token) == std::string::npos);
    CHECK(status_raw.find(srv.expected_token) == std::string::npos);
    CHECK(summary.find(srv.expected_token) == std::string::npos);
    CHECK(snap.remote_status_message.find(srv.expected_token) == std::string::npos);
    CHECK(snap.remote_last_error.find(srv.expected_token) == std::string::npos);
    CHECK(status_raw.find("LOCAL_KEY_123456") == std::string::npos);

    // Remote failures must NEVER silently fall back to LocalPs5 or offline recall.
    srv.chat_status.store(401);
    auto r401 = app.ask_sync("should fail auth");
    CHECK(!r401.ok);
    CHECK(!r401.assistant_message.is_fallback);
    CHECK(app.ui_snapshot().remote_endpoint_state == orbit::EndpointState::AuthFailed);
    CHECK(app.ui_snapshot().remote_last_error.find(srv.expected_token) == std::string::npos);

    srv.chat_status.store(429);
    auto r429 = app.ask_sync("should fail busy");
    CHECK(!r429.ok);
    CHECK(!r429.assistant_message.is_fallback);
    CHECK(app.ui_snapshot().remote_endpoint_state == orbit::EndpointState::Busy);

    srv.chat_status.store(500);
    auto r500 = app.ask_sync("should fail 500");
    CHECK(!r500.ok);
    CHECK(!r500.assistant_message.is_fallback);
    CHECK(app.ui_snapshot().remote_endpoint_state == orbit::EndpointState::ServerError);
    srv.chat_status.store(200);

    // Disabled remote host must fail explicitly without fallback.
    rc.enabled = false;
    CHECK(app.update_remote_host_config(rc, err));
    auto r_disabled = app.ask_sync("should fail disabled");
    CHECK(!r_disabled.ok);
    CHECK(!r_disabled.assistant_message.is_fallback);

    // Re-enable before shutdown to test restart persistence.
    rc.enabled = true;
    CHECK(app.update_remote_host_config(rc, err));

    app.shutdown();
  }

  // 2. Restart recovery: loads persisted mode, host, and token file, starts Disconnected.
  {
    orbit::ps5::OrbitApp app;
    std::string err;
    CHECK(app.init(tmp.path.string(), 8081, {}, err));
    CHECK(app.provider_mode() == orbit::ProviderTargetMode::RemoteLanHost);
    CHECK(app.remote_host_config().host == "127.0.0.1");
    CHECK(app.remote_host_config().port == srv.port());
    CHECK(app.has_remote_api_key());
    CHECK(app.remote_api_key_source() == "token-file");
    CHECK(app.ui_snapshot().remote_endpoint_state == orbit::EndpointState::Disconnected);

    // Unreachable server must fail without fallback.
    srv.stop();
    auto r_down = app.ask_sync("server stopped");
    CHECK(!r_down.ok);
    CHECK(!r_down.assistant_message.is_fallback);

    CHECK(app.clear_remote_api_key(err));
    CHECK(!app.has_remote_api_key());
    CHECK(app.remote_api_key_source() == "none");
    app.shutdown();
  }

  // 3. UI state honesty across RemoteLanHost states.
  {
    orbit::ps5::OrbitUiSnapshot s;
    s.initialized = true;
    s.active_provider_mode = orbit::ProviderTargetMode::RemoteLanHost;
    s.remote_enabled = true;
    s.remote_host = "192.168.1.50";
    s.remote_port = 8080;

    auto derive = [&](orbit::EndpointState st) {
      s.remote_endpoint_state = st;
      return orbit::ps5::ui_state::derive_runtime_status(false, false, false, false, "", "", s);
    };

    CHECK(derive(orbit::EndpointState::Connected).title == "Connected");
    CHECK(derive(orbit::EndpointState::Connecting).title == "Connecting");
    CHECK(derive(orbit::EndpointState::AuthFailed).title == "Authentication failed");
    CHECK(derive(orbit::EndpointState::ModelUnavailable).title == "Model unavailable");
    CHECK(derive(orbit::EndpointState::Busy).title == "Server busy");
    CHECK(derive(orbit::EndpointState::ServerError).title == "Server error");
    CHECK(derive(orbit::EndpointState::ClientError).title == "Client error");
    CHECK(derive(orbit::EndpointState::Disconnected).title == "Disconnected");
    s.remote_enabled = false;
    CHECK(derive(orbit::EndpointState::Connected).title == "Disconnected");
  }
}

}  // namespace

int main() {
  test_validation_and_token_file();
  test_config_round_trip_no_secret();
  test_provider_health_and_concurrency();
  test_orbit_app_end_to_end();
  std::cout << "stage4_runtime_integration_tests PASS (" << g_checks << " checks)\n";
  return 0;
}
