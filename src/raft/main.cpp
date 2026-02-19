#include "raft/raft_node.h"

#include "messages.pb.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_should_stop{false};

void signal_handler(int) { g_should_stop.store(true); }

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

  const std::uint32_t net_size =
      htonl(static_cast<std::uint32_t>(payload.size()));
  if (!write_exact(fd, &net_size, sizeof(net_size))) {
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

  const std::uint32_t payload_size = ntohl(net_size);
  std::string payload(payload_size, '\0');
  const IoStatus payload_status =
      read_exact(fd, payload.data(), payload.size());
  if (payload_status != IoStatus::kOk) {
    return payload_status;
  }

  if (!message.ParseFromString(payload)) {
    return IoStatus::kError;
  }
  return IoStatus::kOk;
}

int connect_to_server(const std::string &host, int port) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  addrinfo *results = nullptr;
  const std::string port_string = std::to_string(port);
  const int gai_rc =
      ::getaddrinfo(host.c_str(), port_string.c_str(), &hints, &results);
  if (gai_rc != 0) {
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

void print_client_response(const zest::ClientResponse &response) {
  if (response.ok()) {
    std::cout << response.value() << "\n";
    return;
  }

  std::cout << "(error) "
            << (response.error_msg().empty() ? "request failed"
                                             : response.error_msg());
  if (response.error() == zest::CLIENT_ERROR_NOT_LEADER &&
      response.has_leader_hint()) {
    const auto &hint = response.leader_hint();
    if (!hint.leader_id().empty()) {
      std::cout << " (leader=" << hint.leader_id();
      if (!hint.leader_addr().empty()) {
        std::cout << "@" << hint.leader_addr();
      }
      std::cout << ")";
    }
  }
  std::cout << "\n";
}

void print_usage(const char *program_name) {
  std::cerr << "Usage:\n"
            << "  " << program_name
            << " <node_id> <listen_port> [peers] [election_min_ms] "
               "[election_max_ms] [heartbeat_ms] [rpc_timeout_ms] [workers]\n\n"
            << "Peer list format:\n"
            << "  node2@127.0.0.1:5002,node3@127.0.0.1:5003\n";
}

std::optional<int> parse_positive_int(std::string_view value) {
  if (value.empty()) {
    return std::nullopt;
  }
  int parsed = 0;
  for (char c : value) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    const int digit = c - '0';
    if (parsed > (std::numeric_limits<int>::max() - digit) / 10) {
      return std::nullopt;
    }
    parsed = parsed * 10 + digit;
  }
  if (parsed <= 0) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<RaftPeer> parse_peer(std::string_view raw) {
  const std::size_t at = raw.find('@');
  const std::size_t colon = raw.rfind(':');
  if (at == std::string_view::npos || colon == std::string_view::npos ||
      at == 0 || colon <= at + 1 || colon + 1 >= raw.size()) {
    return std::nullopt;
  }

  RaftPeer peer;
  peer.id = std::string(raw.substr(0, at));
  peer.host = std::string(raw.substr(at + 1, colon - at - 1));
  auto port = parse_positive_int(raw.substr(colon + 1));
  if (!port.has_value()) {
    return std::nullopt;
  }
  peer.port = *port;
  return peer;
}

std::optional<std::vector<RaftPeer>>
parse_peer_list(const std::string &raw_peers, const std::string &self_id) {
  std::vector<RaftPeer> peers;
  if (raw_peers.empty()) {
    return peers;
  }

  std::size_t start = 0;
  while (start <= raw_peers.size()) {
    const std::size_t comma = raw_peers.find(',', start);
    const std::size_t end =
        (comma == std::string::npos) ? raw_peers.size() : comma;
    const std::string_view token(raw_peers.data() + start, end - start);
    if (token.empty()) {
      return std::nullopt;
    }

    auto parsed = parse_peer(token);
    if (!parsed.has_value()) {
      return std::nullopt;
    }
    if (parsed->id != self_id) {
      peers.push_back(*parsed);
    }

    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }

  return peers;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    print_usage(argv[0]);
    return 1;
  }

  const std::string node_id = argv[1];
  auto listen_port = parse_positive_int(argv[2]);
  if (!listen_port.has_value()) {
    std::cerr << "Invalid listen port\n";
    print_usage(argv[0]);
    return 1;
  }

  const std::string peers_arg = (argc >= 4) ? argv[3] : "";
  auto peers = parse_peer_list(peers_arg, node_id);
  if (!peers.has_value()) {
    std::cerr << "Invalid peer list format\n";
    print_usage(argv[0]);
    return 1;
  }

  RaftTimingConfig timing;
  if (argc >= 5) {
    auto value = parse_positive_int(argv[4]);
    if (!value.has_value()) {
      std::cerr << "Invalid election_min_ms\n";
      return 1;
    }
    timing.election_timeout_min_ms = *value;
  }
  if (argc >= 6) {
    auto value = parse_positive_int(argv[5]);
    if (!value.has_value()) {
      std::cerr << "Invalid election_max_ms\n";
      return 1;
    }
    timing.election_timeout_max_ms = *value;
  }
  if (argc >= 7) {
    auto value = parse_positive_int(argv[6]);
    if (!value.has_value()) {
      std::cerr << "Invalid heartbeat_ms\n";
      return 1;
    }
    timing.heartbeat_interval_ms = *value;
  }
  if (argc >= 8) {
    auto value = parse_positive_int(argv[7]);
    if (!value.has_value()) {
      std::cerr << "Invalid rpc_timeout_ms\n";
      return 1;
    }
    timing.rpc_timeout_ms = *value;
  }
  if (argc >= 9) {
    auto value = parse_positive_int(argv[8]);
    if (!value.has_value()) {
      std::cerr << "Invalid workers\n";
      return 1;
    }
    timing.inbound_worker_threads = *value;
  }

  if (timing.election_timeout_min_ms > timing.election_timeout_max_ms) {
    std::swap(timing.election_timeout_min_ms, timing.election_timeout_max_ms);
  }

  std::signal(SIGINT, signal_handler);
  std::signal(SIGTERM, signal_handler);

  RaftNode node(node_id, *listen_port, *peers, timing);
  if (!node.start()) {
    return 1;
  }

  int repl_fd = connect_to_server("127.0.0.1", *listen_port);
  if (repl_fd < 0) {
    std::cerr << "Failed to initialize node REPL connection\n";
    node.stop();
    return 1;
  }

  std::cout << "Node " << node_id << " REPL is ready. Type QUIT to exit.\n";
  std::cout << "All commands are routed through Raft and follower requests are "
               "forwarded to leader.\n";

  std::uint64_t request_id = 1;
  std::string line;
  while (!g_should_stop.load()) {
    std::cout << node_id << "> " << std::flush;
    if (!std::getline(std::cin, line)) {
      break;
    }

    if (line.empty()) {
      continue;
    }

    if (line == "QUIT" || line == "EXIT") {
      break;
    }

    zest::Envelope outbound;
    outbound.set_request_id(request_id);
    outbound.set_from("repl-" + node_id);
    outbound.set_to(node_id);

    auto *client_cmd = outbound.mutable_client_cmd();
    client_cmd->set_client_id("repl-" + node_id);
    client_cmd->set_seq_num(request_id);
    client_cmd->set_command(line);

    if (!send_envelope(repl_fd, outbound)) {
      std::cerr << "(error) failed to send request\n";
      break;
    }

    zest::Envelope inbound;
    const IoStatus status = recv_envelope(repl_fd, inbound);
    if (status != IoStatus::kOk) {
      std::cerr << "(error) failed to read response\n";
      break;
    }
    if (!inbound.has_client_resp()) {
      std::cerr << "(error) invalid response from node\n";
      break;
    }

    print_client_response(inbound.client_resp());
    ++request_id;
  }

  ::close(repl_fd);
  node.stop();
  google::protobuf::ShutdownProtobufLibrary();
  return 0;
}
