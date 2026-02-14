#include "messages.pb.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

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

int parse_port_arg(const char *value, int fallback) {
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

int connect_to_server(const std::string &host, int port) {
  addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  addrinfo *results = nullptr;
  const std::string port_string = std::to_string(port);
  const int gai_rc =
      ::getaddrinfo(host.c_str(), port_string.c_str(), &hints, &results);
  if (gai_rc != 0) {
    std::cerr << "getaddrinfo() failed: " << gai_strerror(gai_rc) << "\n";
    return -1;
  }

  int socket_fd = -1;
  for (addrinfo *it = results; it != nullptr; it = it->ai_next) {
    socket_fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (socket_fd < 0) {
      continue;
    }

    if (::connect(socket_fd, it->ai_addr, it->ai_addrlen) == 0) {
      break;
    }

    ::close(socket_fd);
    socket_fd = -1;
  }

  ::freeaddrinfo(results);
  return socket_fd;
}

int main(int argc, char **argv) {
  std::signal(SIGPIPE, SIG_IGN);

  const std::string host = (argc > 1) ? argv[1] : "127.0.0.1";
  const int port = (argc > 2) ? parse_port_arg(argv[2], 50051) : 50051;
  const std::string client_id = (argc > 3) ? argv[3] : "client-1";

  const int socket_fd = connect_to_server(host, port);
  if (socket_fd < 0) {
    std::cerr << "Failed to connect to " << host << ":" << port << "\n";
    return 1;
  }

  std::cout << "Connected to " << host << ":" << port << " as " << client_id
            << "\n";
  std::cout << "Type a key and press enter to send a ClientGet message."
            << " Type 'quit' to exit.\n";

  std::uint64_t request_id = 1;
  std::string key;
  while (true) {
    std::cout << "key> " << std::flush;
    if (!std::getline(std::cin, key)) {
      break;
    }

    if (key == "quit" || key == "exit") {
      break;
    }
    if (key.empty()) {
      continue;
    }

    zest::Envelope outbound;
    outbound.set_request_id(request_id);
    outbound.set_from(client_id);
    outbound.set_to("server");

    auto *client_get = outbound.mutable_client_get();
    client_get->set_client_id(client_id);
    client_get->set_seq_num(request_id);
    client_get->set_key(key);

    if (!send_envelope(socket_fd, outbound)) {
      std::cerr << "Failed to send request\n";
      break;
    }

    zest::Envelope inbound;
    const IoStatus read_status = recv_envelope(socket_fd, inbound);
    if (read_status != IoStatus::kOk) {
      std::cerr << "Failed to read response\n";
      break;
    }

    std::cout << "reply in_reply_to=" << inbound.in_reply_to();
    if (inbound.has_client_resp()) {
      const auto &response = inbound.client_resp();
      std::cout << " ok=" << (response.ok() ? "true" : "false")
                << " value=" << response.value();
      if (response.error() != zest::CLIENT_ERROR_NONE) {
        std::cout << " error=" << response.error()
                  << " error_msg=" << response.error_msg();
      }
    }
    std::cout << "\n";

    ++request_id;
  }

  ::close(socket_fd);
  google::protobuf::ShutdownProtobufLibrary();
  return 0;
}
