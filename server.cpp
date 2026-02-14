#include "messages.pb.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <limits>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

enum class IoStatus { kOk, kClosed, kError };

IoStatus read_exact(int fd, void *buffer, std::size_t length) {
  auto *bytes = static_cast<char *>(buffer);
  std::size_t received = 0;
  while (received < length) {
    const ssize_t rc = ::recv(fd, bytes + received, length - received, 0);
    if (rc == 0) {
      return IoStatus::kClosed;
    }
    if (rc < 0) {
      if (errno == EINTR) {
        continue;
      }
      return IoStatus::kError;
    }
    received += static_cast<std::size_t>(rc);
  }
  return IoStatus::kOk;
}

bool write_exact(int fd, const void *buffer, std::size_t length) {
  const auto *bytes = static_cast<const char *>(buffer);
  std::size_t sent = 0;
  while (sent < length) {
    const ssize_t rc = ::send(fd, bytes + sent, length - sent, 0);
    if (rc < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    sent += static_cast<std::size_t>(rc);
  }
  return true;
}

bool send_envelope(int fd, const zest::Envelope &message) {
  std::string payload;
  if (!message.SerializeToString(&payload)) {
    return false;
  }
  if (payload.size() > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }

  const std::uint32_t size =
      htonl(static_cast<std::uint32_t>(payload.size()));
  if (!write_exact(fd, &size, sizeof(size))) {
    return false;
  }
  return write_exact(fd, payload.data(), payload.size());
}

IoStatus recv_envelope(int fd, zest::Envelope &message) {
  std::uint32_t net_size = 0;
  const IoStatus header_status = read_exact(fd, &net_size, sizeof(net_size));
  if (header_status != IoStatus::kOk) {
    return header_status;
  }

  const std::uint32_t size = ntohl(net_size);
  std::string payload(size, '\0');
  const IoStatus payload_status = read_exact(fd, payload.data(), payload.size());
  if (payload_status != IoStatus::kOk) {
    return payload_status;
  }

  if (!message.ParseFromString(payload)) {
    return IoStatus::kError;
  }
  return IoStatus::kOk;
}

std::string describe_body(const zest::Envelope &message) {
  if (message.has_client_get()) {
    return "ClientGet(key=" + message.client_get().key() + ")";
  }
  if (message.has_client_put()) {
    return "ClientPut(key=" + message.client_put().key() + ")";
  }
  if (message.has_client_del()) {
    return "ClientDelete(key=" + message.client_del().key() + ")";
  }
  if (message.has_client_resp()) {
    return "ClientResponse";
  }
  return "Other";
}

class ThreadPool {
public:
  ThreadPool(std::size_t thread_count, std::function<void(int)> handler)
      : handler_(std::move(handler)) {
    workers_.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
      workers_.emplace_back([this]() { worker_loop(); });
    }
  }

  ~ThreadPool() { stop(); }

  void enqueue(int client_fd) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) {
        ::close(client_fd);
        return;
      }
      tasks_.push(client_fd);
    }
    cv_.notify_one();
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) {
        return;
      }
      stopping_ = true;
    }
    cv_.notify_all();
    for (auto &worker : workers_) {
      if (worker.joinable()) {
        worker.join();
      }
    }
    workers_.clear();

    while (!tasks_.empty()) {
      ::close(tasks_.front());
      tasks_.pop();
    }
  }

private:
  void worker_loop() {
    while (true) {
      int client_fd = -1;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this]() { return stopping_ || !tasks_.empty(); });
        if (stopping_ && tasks_.empty()) {
          return;
        }
        client_fd = tasks_.front();
        tasks_.pop();
      }
      handler_(client_fd);
    }
  }

  std::function<void(int)> handler_;
  std::vector<std::thread> workers_;
  std::queue<int> tasks_;
  std::mutex mutex_;
  std::condition_variable cv_;
  bool stopping_ = false;
};

std::mutex g_log_mutex;
std::atomic<std::uint64_t> g_server_message_id{1};

int parse_int_arg(const char *value, int fallback) {
  if (value == nullptr) {
    return fallback;
  }
  char *end = nullptr;
  const long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || parsed <= 0 ||
      parsed > std::numeric_limits<int>::max()) {
    return fallback;
  }
  return static_cast<int>(parsed);
}

void handle_client(int client_fd) {
  {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cout << "Accepted client fd " << client_fd << "\n";
  }

  while (true) {
    zest::Envelope inbound;
    const IoStatus read_status = recv_envelope(client_fd, inbound);
    if (read_status == IoStatus::kClosed) {
      break;
    }
    if (read_status == IoStatus::kError) {
      std::lock_guard<std::mutex> lock(g_log_mutex);
      std::cerr << "Read error on client fd " << client_fd << "\n";
      break;
    }

    {
      std::lock_guard<std::mutex> lock(g_log_mutex);
      std::cout << "Received request_id=" << inbound.request_id()
                << " body=" << describe_body(inbound) << " from fd "
                << client_fd << "\n";
    }

    zest::Envelope outbound;
    outbound.set_request_id(g_server_message_id.fetch_add(1));
    outbound.set_in_reply_to(inbound.request_id());
    outbound.set_from("server");
    outbound.set_to(inbound.from());

    auto *response = outbound.mutable_client_resp();
    response->set_ok(true);
    response->set_error(zest::CLIENT_ERROR_NONE);
    response->set_value("received");

    if (inbound.has_client_get()) {
      response->set_value("get:" + inbound.client_get().key());
    } else if (inbound.has_client_put()) {
      response->set_value(inbound.client_put().value());
    } else if (inbound.has_client_del()) {
      response->set_value("delete:" + inbound.client_del().key());
    }

    if (!send_envelope(client_fd, outbound)) {
      std::lock_guard<std::mutex> lock(g_log_mutex);
      std::cerr << "Write error on client fd " << client_fd << "\n";
      break;
    }
  }

  ::close(client_fd);
  {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cout << "Closed client fd " << client_fd << "\n";
  }
}

int main(int argc, char **argv) {
  std::signal(SIGPIPE, SIG_IGN);

  const int port = (argc > 1) ? parse_int_arg(argv[1], 50051) : 50051;
  const int worker_count = (argc > 2) ? parse_int_arg(argv[2], 4) : 4;

  int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    std::cerr << "socket() failed: " << std::strerror(errno) << "\n";
    return 1;
  }

  int reuse = 1;
  if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse,
                   sizeof(reuse)) < 0) {
    std::cerr << "setsockopt(SO_REUSEADDR) failed: " << std::strerror(errno)
              << "\n";
    ::close(listen_fd);
    return 1;
  }

  sockaddr_in address {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(static_cast<std::uint16_t>(port));

  if (::bind(listen_fd, reinterpret_cast<sockaddr *>(&address),
             sizeof(address)) < 0) {
    std::cerr << "bind() failed: " << std::strerror(errno) << "\n";
    ::close(listen_fd);
    return 1;
  }

  if (::listen(listen_fd, SOMAXCONN) < 0) {
    std::cerr << "listen() failed: " << std::strerror(errno) << "\n";
    ::close(listen_fd);
    return 1;
  }

  std::cout << "Server listening on 0.0.0.0:" << port << " with "
            << worker_count << " worker threads\n";

  ThreadPool pool(static_cast<std::size_t>(worker_count), handle_client);

  while (true) {
    sockaddr_in client_address {};
    socklen_t client_address_len = sizeof(client_address);
    const int client_fd =
        ::accept(listen_fd, reinterpret_cast<sockaddr *>(&client_address),
                 &client_address_len);
    if (client_fd < 0) {
      if (errno == EINTR) {
        continue;
      }
      std::cerr << "accept() failed: " << std::strerror(errno) << "\n";
      continue;
    }

    pool.enqueue(client_fd);
  }

  ::close(listen_fd);
  google::protobuf::ShutdownProtobufLibrary();
  return 0;
}
