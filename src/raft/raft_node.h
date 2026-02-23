#pragma once

#include "commands/command_parser.h"
#include "kv/store.h"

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
class ClientResponse;
class Envelope;
class SnapshotState;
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
  void set_log_sink(std::function<void(std::string)> sink);

  [[nodiscard]] const std::string &node_id() const { return node_id_; }
  [[nodiscard]] int listen_port() const { return listen_port_; }

private:
  enum class Role { Follower, Candidate, Leader };
  enum class LocalAppendResult { kOk, kNotLeader, kPersistFailed };

  struct CommandResult {
    bool ok = false;
    std::string rendered_value;
    std::string error_msg;
    std::optional<StoreValue> raw_value;
  };

  struct VoteReply {
    std::string peer_id;
    bool got_response = false;
    bool vote_granted = false;
    std::uint64_t term = 0;
  };

  struct AppendReply {
    std::string peer_id;
    bool got_response = false;
    bool success = false;
    std::uint64_t term = 0;
    std::uint64_t match_index = 0;
    std::uint64_t conflict_term = 0;
    std::uint64_t conflict_index = 0;
  };

  struct LogRecord {
    std::uint64_t term = 0;
    std::string command;
  };

  struct PersistentPeerConnection {
    RaftPeer peer;
    int fd = -1;
    std::mutex mutex;
  };

  void accept_loop();
  void inbound_worker_loop();
  void outbound_worker_loop();
  void apply_loop();
  void schedule_outbound_task(std::function<void()> task);
  void handle_connection(int client_fd);

  void election_loop();
  void heartbeat_loop();
  void start_election_round();
  void send_heartbeat_round(std::uint64_t term);

  VoteReply request_vote_from_peer(const RaftPeer &peer, std::uint64_t term);
  AppendReply send_append_entries_to_peer(const RaftPeer &peer,
                                          std::uint64_t term);
  bool send_request_to_peer(const RaftPeer &peer, const zest::Envelope &request,
                            zest::Envelope &response);

  std::size_t quorum_size() const;
  std::uint64_t first_log_index_locked() const;
  std::uint64_t last_log_index_locked() const;
  std::uint64_t last_log_term_locked() const;
  std::uint64_t log_term_at_locked(std::uint64_t index) const;
  bool is_candidate_log_up_to_date_locked(std::uint64_t candidate_last_index,
                                          std::uint64_t candidate_last_term)
      const;
  void initialize_leader_replication_state_locked();
  void maybe_advance_commit_index_locked();

  LocalAppendResult append_local_entry_locked(const std::string &command_bytes,
                                              std::uint64_t expected_term,
                                              std::uint64_t &new_index);
  bool wait_for_commit_or_step_down(std::uint64_t term, std::uint64_t index,
                                    std::chrono::milliseconds timeout);
  bool wait_for_apply(std::uint64_t index, std::chrono::milliseconds timeout);
  bool confirm_leadership_with_majority(std::uint64_t term);

  bool apply_command_locked(const std::string &command_bytes,
                            CommandResult &result);
  bool execute_command_locked(const ParsedCommand &command,
                              CommandResult &result);
  bool process_client_command_local(const std::string &command_line,
                                    zest::ClientResponse &response);
  bool request_read_index_from_leader(std::uint64_t &leader_commit,
                                      zest::ClientResponse &response);
  bool try_forward_client_request(const zest::Envelope &inbound,
                                  zest::ClientResponse &response);
  void set_response_not_leader_locked(zest::ClientResponse &response) const;
  void set_response_internal_error(zest::ClientResponse &response,
                                   std::string_view message) const;
  void set_response_timeout(zest::ClientResponse &response,
                            std::string_view message) const;
  void set_response_from_command_result(const CommandResult &result,
                                        zest::ClientResponse &response) const;
  std::optional<std::string>
  build_command_line_from_legacy_request(const zest::Envelope &inbound) const;
  bool rebuild_state_machine_locked();
  void fill_leader_hint_locked(zest::ClientResponse &response) const;

  void reset_election_deadline_locked();
  void become_follower_locked(std::uint64_t new_term);
  void log_line(const std::string &line);
  bool load_persistent_state_locked();
  bool persist_state_locked(std::uint64_t term,
                            const std::optional<std::string> &voted_for);
  bool update_persistent_state_locked(std::uint64_t term,
                                      std::optional<std::string> voted_for);

  bool load_persistent_log_locked();
  bool persist_log_entries_locked(const std::vector<LogRecord> &entries);
  bool persist_current_log_locked();
  bool load_persistent_snapshot_locked();
  bool persist_snapshot_locked(const zest::SnapshotState &snapshot);
  bool load_snapshot_file(zest::SnapshotState &snapshot) const;
  bool apply_snapshot_state_locked(const zest::SnapshotState &snapshot,
                                   std::string &error);
  std::vector<std::string> build_snapshot_replay_commands_locked() const;
  bool maybe_snapshot_locked();
  bool load_persistent_commit_locked();
  bool persist_commit_locked();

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
  const std::string log_file_path_;
  const std::string snapshot_file_path_;
  const std::string commit_file_path_;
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
  std::thread apply_thread_;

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
  std::condition_variable state_cv_;
  std::mutex replication_mutex_;

  Role role_ = Role::Follower;
  std::uint64_t current_term_ = 0;
  std::optional<std::string> voted_for_;
  std::string leader_id_;
  std::unordered_set<std::string> votes_received_;

  std::vector<LogRecord> log_entries_;
  std::uint64_t snapshot_index_ = 0;
  std::uint64_t snapshot_term_ = 0;
  std::uint64_t commit_index_ = 0;
  std::uint64_t last_applied_ = 0;

  std::unordered_map<std::string, std::uint64_t> next_index_by_peer_;
  std::unordered_map<std::string, std::uint64_t> match_index_by_peer_;
  std::unordered_map<std::uint64_t, CommandResult> applied_results_;

  CommandRegistry command_registry_;
  std::unique_ptr<CommandParser> command_parser_;
  Store store_;

  std::chrono::steady_clock::time_point election_deadline_{};
  std::mt19937 rng_;

  mutable std::mutex log_mutex_;
  std::function<void(std::string)> log_sink_;
};
