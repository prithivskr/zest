#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zest {
class Envelope;
}

struct RaftPeer {
  std::string id;
  std::string host;
  int port = 0;
};

struct RaftTimingConfig {
  int election_timeout_min_ms = 300;
  int election_timeout_max_ms = 600;
  int heartbeat_interval_ms = 120;
  int rpc_timeout_ms = 250;
  int inbound_worker_threads = 4;
};

class RaftNode {
public:
  RaftNode(std::string node_id, int listen_port, std::vector<RaftPeer> peers,
           RaftTimingConfig timing);
  ~RaftNode();

  bool start();
  void stop();

  [[nodiscard]] const std::string &node_id() const { return node_id_; }
  [[nodiscard]] int listen_port() const { return listen_port_; }

private:
  enum class Role { Follower, Candidate, Leader };

  struct VoteReply {
    std::string peer_id;
    bool got_response = false;
    bool vote_granted = false;
    std::uint64_t term = 0;
  };

  struct HeartbeatReply {
    std::string peer_id;
    bool got_response = false;
    bool success = false;
    std::uint64_t term = 0;
  };

  struct PersistentPeerConnection {
    RaftPeer peer;
    int fd = -1;
    std::mutex mutex;
  };

  void accept_loop();
  void inbound_worker_loop();
  void outbound_worker_loop();
  void schedule_outbound_task(std::function<void()> task);
  void handle_connection(int client_fd);

  void election_loop();
  void heartbeat_loop();
  void start_election_round();
  void send_heartbeat_round(std::uint64_t term);

  VoteReply request_vote_from_peer(const RaftPeer &peer, std::uint64_t term);
  HeartbeatReply send_heartbeat_to_peer(const RaftPeer &peer,
                                        std::uint64_t term);
  bool send_request_to_peer(const RaftPeer &peer, const zest::Envelope &request,
                            zest::Envelope &response);

  void reset_election_deadline_locked();
  void become_follower_locked(std::uint64_t new_term);
  void log_line(const std::string &line);
  bool load_persistent_state_locked();
  bool persist_state_locked(std::uint64_t term,
                            const std::optional<std::string> &voted_for);
  bool update_persistent_state_locked(std::uint64_t term,
                                      std::optional<std::string> voted_for);

  void initialize_peer_connections();
  void close_peer_connections();
  std::shared_ptr<PersistentPeerConnection>
  get_peer_connection(const std::string &peer_id) const;
  bool ensure_peer_connection_locked(PersistentPeerConnection &connection);
  void close_peer_connection_locked(PersistentPeerConnection &connection);

  std::optional<int> connect_to_peer(const RaftPeer &peer) const;
  bool set_socket_timeouts(int fd) const;

  const std::string node_id_;
  const std::string state_file_path_;
  const int listen_port_;
  const std::vector<RaftPeer> peers_;
  const RaftTimingConfig timing_;

  int listen_fd_ = -1;

  std::atomic<bool> running_{false};
  std::atomic<std::uint64_t> next_request_id_{1};

  std::thread accept_thread_;
  std::vector<std::thread> inbound_workers_;
  std::vector<std::thread> outbound_workers_;
  std::thread election_thread_;
  std::thread heartbeat_thread_;

  mutable std::mutex inbound_mutex_;
  std::condition_variable inbound_cv_;
  std::queue<int> inbound_fds_;

  mutable std::mutex outbound_mutex_;
  std::condition_variable outbound_cv_;
  std::queue<std::function<void()>> outbound_tasks_;

  mutable std::mutex peer_connections_mutex_;
  std::unordered_map<std::string, std::shared_ptr<PersistentPeerConnection>>
      peer_connections_;

  std::mutex active_conn_mutex_;
  std::unordered_set<int> active_connections_;

  mutable std::mutex state_mutex_;
  Role role_ = Role::Follower;
  std::uint64_t current_term_ = 0;
  std::optional<std::string> voted_for_;
  std::string leader_id_;
  std::unordered_set<std::string> votes_received_;
  std::chrono::steady_clock::time_point election_deadline_{};
  std::mt19937 rng_;

  mutable std::mutex log_mutex_;
};
