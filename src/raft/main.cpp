#include "raft/raft_node.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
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

  while (!g_should_stop.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }

  node.stop();
  return 0;
}
