#include "raft/raft_node.h"

#include "messages.pb.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>

namespace {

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

bool write_all_to_fd(int fd, const char *data, std::size_t length) {
  std::size_t written = 0;
  while (written < length) {
    const ssize_t rc = ::write(fd, data + written, length - written);
    if (rc < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    written += static_cast<std::size_t>(rc);
  }
  return true;
}

bool write_file_atomically(const std::string &path,
                           const std::string &contents) {
  const std::string temp_path = path + ".tmp";
  const int fd = ::open(temp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    return false;
  }

  bool ok = write_all_to_fd(fd, contents.data(), contents.size());
  if (ok) {
    ok = ::fsync(fd) == 0;
  }

  const int close_rc = ::close(fd);
  if (close_rc < 0) {
    ok = false;
  }

  if (!ok) {
    ::unlink(temp_path.c_str());
    return false;
  }

  if (::rename(temp_path.c_str(), path.c_str()) < 0) {
    ::unlink(temp_path.c_str());
    return false;
  }

  return true;
}

std::string sanitize_for_filename(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (const char c : value) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '-' || c == '_') {
      result.push_back(c);
    } else {
      result.push_back('_');
    }
  }

  if (result.empty()) {
    return "node";
  }
  return result;
}

} // namespace

RaftNode::RaftNode(std::string node_id, int listen_port,
                   std::vector<RaftPeer> peers, RaftTimingConfig timing)
    : node_id_(std::move(node_id)),
      state_file_path_("raft_state_" + sanitize_for_filename(node_id_) +
                       ".txt"),
      listen_port_(listen_port), peers_(std::move(peers)), timing_(timing),
      rng_(static_cast<std::uint32_t>(
          std::chrono::steady_clock::now().time_since_epoch().count() ^
          std::hash<std::string>{}(node_id_))) {}

RaftNode::~RaftNode() { stop(); }

bool RaftNode::start() {
  if (running_.exchange(true)) {
    return false;
  }

  int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    log_line("socket() failed: " + std::string(std::strerror(errno)));
    running_.store(false);
    return false;
  }

  int reuse = 1;
  if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) <
      0) {
    log_line("setsockopt(SO_REUSEADDR) failed: " +
             std::string(std::strerror(errno)));
    ::close(listen_fd);
    running_.store(false);
    return false;
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(static_cast<std::uint16_t>(listen_port_));

  if (::bind(listen_fd, reinterpret_cast<sockaddr *>(&address),
             sizeof(address)) < 0) {
    log_line("bind() failed: " + std::string(std::strerror(errno)));
    ::close(listen_fd);
    running_.store(false);
    return false;
  }

  if (::listen(listen_fd, SOMAXCONN) < 0) {
    log_line("listen() failed: " + std::string(std::strerror(errno)));
    ::close(listen_fd);
    running_.store(false);
    return false;
  }

  listen_fd_ = listen_fd;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    role_ = Role::Follower;
    leader_id_.clear();
    votes_received_.clear();
    if (!load_persistent_state_locked()) {
      log_line("Failed to load persistent raft state from " + state_file_path_);
      ::close(listen_fd);
      listen_fd_ = -1;
      running_.store(false);
      return false;
    }
    reset_election_deadline_locked();
  }

  initialize_peer_connections();

  const int worker_count = std::max(1, timing_.inbound_worker_threads);
  inbound_workers_.reserve(static_cast<std::size_t>(worker_count));
  for (int i = 0; i < worker_count; ++i) {
    inbound_workers_.emplace_back([this]() { inbound_worker_loop(); });
  }

  const std::size_t desired_outbound_workers =
      std::max<std::size_t>(1, peers_.size());
  const int outbound_worker_count =
      static_cast<int>(std::min<std::size_t>(desired_outbound_workers, 32));
  outbound_workers_.reserve(static_cast<std::size_t>(outbound_worker_count));
  for (int i = 0; i < outbound_worker_count; ++i) {
    outbound_workers_.emplace_back([this]() { outbound_worker_loop(); });
  }

  accept_thread_ = std::thread([this]() { accept_loop(); });
  election_thread_ = std::thread([this]() { election_loop(); });
  heartbeat_thread_ = std::thread([this]() { heartbeat_loop(); });

  std::ostringstream out;
  out << "Listening on port " << listen_port_ << ", peers=" << peers_.size()
      << ", election_timeout_ms=[" << timing_.election_timeout_min_ms << ", "
      << timing_.election_timeout_max_ms
      << "], heartbeat_interval_ms=" << timing_.heartbeat_interval_ms;
  log_line(out.str());

  return true;
}

void RaftNode::stop() {
  if (!running_.exchange(false)) {
    return;
  }

  if (listen_fd_ >= 0) {
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
  }

  close_peer_connections();

  {
    std::lock_guard<std::mutex> lock(active_conn_mutex_);
    for (const int fd : active_connections_) {
      ::shutdown(fd, SHUT_RDWR);
    }
  }

  inbound_cv_.notify_all();
  outbound_cv_.notify_all();

  if (accept_thread_.joinable()) {
    accept_thread_.join();
  }
  if (election_thread_.joinable()) {
    election_thread_.join();
  }
  if (heartbeat_thread_.joinable()) {
    heartbeat_thread_.join();
  }

  for (auto &worker : inbound_workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  inbound_workers_.clear();

  for (auto &worker : outbound_workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  outbound_workers_.clear();

  {
    std::lock_guard<std::mutex> lock(inbound_mutex_);
    while (!inbound_fds_.empty()) {
      ::close(inbound_fds_.front());
      inbound_fds_.pop();
    }
  }

  {
    std::lock_guard<std::mutex> lock(outbound_mutex_);
    while (!outbound_tasks_.empty()) {
      outbound_tasks_.pop();
    }
  }

  google::protobuf::ShutdownProtobufLibrary();
}

void RaftNode::accept_loop() {
  while (running_.load()) {
    sockaddr_in client_address{};
    socklen_t client_address_len = sizeof(client_address);
    const int client_fd =
        ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&client_address),
                 &client_address_len);
    if (client_fd < 0) {
      if (!running_.load()) {
        break;
      }
      if (errno == EINTR) {
        continue;
      }
      log_line("accept() failed: " + std::string(std::strerror(errno)));
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(inbound_mutex_);
      if (!running_.load()) {
        ::close(client_fd);
        continue;
      }
      inbound_fds_.push(client_fd);
    }
    inbound_cv_.notify_one();
  }
}

void RaftNode::inbound_worker_loop() {
  while (true) {
    int client_fd = -1;
    {
      std::unique_lock<std::mutex> lock(inbound_mutex_);
      inbound_cv_.wait(
          lock, [this]() { return !running_.load() || !inbound_fds_.empty(); });

      if (!running_.load() && inbound_fds_.empty()) {
        return;
      }

      if (!inbound_fds_.empty()) {
        client_fd = inbound_fds_.front();
        inbound_fds_.pop();
      }
    }

    if (client_fd < 0) {
      continue;
    }

    if (!running_.load()) {
      ::close(client_fd);
      continue;
    }

    handle_connection(client_fd);
  }
}

void RaftNode::outbound_worker_loop() {
  while (true) {
    std::function<void()> task;
    {
      std::unique_lock<std::mutex> lock(outbound_mutex_);
      outbound_cv_.wait(lock, [this]() {
        return !running_.load() || !outbound_tasks_.empty();
      });

      if (!running_.load() && outbound_tasks_.empty()) {
        return;
      }

      if (!outbound_tasks_.empty()) {
        task = std::move(outbound_tasks_.front());
        outbound_tasks_.pop();
      }
    }

    if (task) {
      task();
    }
  }
}

void RaftNode::schedule_outbound_task(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lock(outbound_mutex_);
    if (!running_.load()) {
      return;
    }
    outbound_tasks_.push(std::move(task));
  }
  outbound_cv_.notify_one();
}

void RaftNode::handle_connection(int client_fd) {
  {
    std::lock_guard<std::mutex> lock(active_conn_mutex_);
    active_connections_.insert(client_fd);
  }

  auto cleanup = [this, client_fd]() {
    {
      std::lock_guard<std::mutex> lock(active_conn_mutex_);
      active_connections_.erase(client_fd);
    }
    ::close(client_fd);
  };

  while (running_.load()) {
    zest::Envelope inbound;
    const IoStatus read_status = recv_envelope(client_fd, inbound);
    if (read_status == IoStatus::kClosed) {
      break;
    }
    if (read_status == IoStatus::kError) {
      break;
    }

    zest::Envelope outbound;
    bool should_reply = false;

    if (inbound.has_request_vote()) {
      const auto &request = inbound.request_vote();
      bool granted = false;
      std::uint64_t term_snapshot = 0;
      bool saw_higher_term = false;
      bool persist_failed = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (request.term() > current_term_) {
          if (update_persistent_state_locked(request.term(), std::nullopt)) {
            become_follower_locked(request.term());
            saw_higher_term = true;
          } else {
            persist_failed = true;
          }
        }

        if (!persist_failed && request.term() == current_term_) {
          if (!voted_for_ || *voted_for_ == request.candidate_id()) {
            if (!voted_for_) {
              if (update_persistent_state_locked(current_term_,
                                                 request.candidate_id())) {
                granted = true;
                reset_election_deadline_locked();
              } else {
                persist_failed = true;
              }
            } else {
              granted = true;
              reset_election_deadline_locked();
            }
          }
        }

        term_snapshot = current_term_;
      }

      if (persist_failed) {
        log_line(
            "Failed to persist vote/term state while handling RequestVote");
      }

      outbound.set_request_id(next_request_id_.fetch_add(1));
      outbound.set_in_reply_to(inbound.request_id());
      outbound.set_from(node_id_);
      outbound.set_to(inbound.from());
      auto *response = outbound.mutable_request_vote_resp();
      response->set_term(term_snapshot);
      response->set_vote_granted(granted);
      response->set_pre_vote(false);
      response->set_voter_id(node_id_);
      should_reply = true;

      std::ostringstream out;
      out << "RequestVote from=" << inbound.from()
          << " candidate=" << request.candidate_id()
          << " req_term=" << request.term() << " local_term=" << term_snapshot
          << " vote_granted=" << (granted ? "true" : "false");
      if (saw_higher_term) {
        out << " (updated_term)";
      }
      log_line(out.str());
    } else if (inbound.has_append_entries()) {
      const auto &request = inbound.append_entries();
      bool success = false;
      std::uint64_t term_snapshot = 0;
      bool stepped_down = false;
      bool persist_failed = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (request.term() > current_term_) {
          if (update_persistent_state_locked(request.term(), std::nullopt)) {
            become_follower_locked(request.term());
            stepped_down = true;
          } else {
            persist_failed = true;
          }
        }

        if (!persist_failed && request.term() == current_term_) {
          if (role_ != Role::Follower) {
            role_ = Role::Follower;
            votes_received_.clear();
            stepped_down = true;
          }
          leader_id_ = request.leader_id().empty() ? inbound.from()
                                                   : request.leader_id();
          reset_election_deadline_locked();
          success = true;
        }

        term_snapshot = current_term_;
      }

      if (persist_failed) {
        log_line("Failed to persist term state while handling AppendEntries");
      }

      outbound.set_request_id(next_request_id_.fetch_add(1));
      outbound.set_in_reply_to(inbound.request_id());
      outbound.set_from(node_id_);
      outbound.set_to(inbound.from());
      auto *response = outbound.mutable_append_entries_resp();
      response->set_term(term_snapshot);
      response->set_success(success);
      response->set_match_index(0);
      response->set_conflict_term(0);
      response->set_conflict_index(0);
      response->set_follower_id(node_id_);
      should_reply = true;

      if (stepped_down) {
        std::ostringstream out;
        out << "AppendEntries from=" << inbound.from()
            << " leader=" << request.leader_id()
            << " req_term=" << request.term() << " local_term=" << term_snapshot
            << " transitioned_to_follower=true";
        log_line(out.str());
      }
    } else {
      continue;
    }

    if (should_reply && !send_envelope(client_fd, outbound)) {
      break;
    }
  }

  cleanup();
}

void RaftNode::election_loop() {
  while (running_.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    bool should_start_election = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!running_.load()) {
        break;
      }
      if (role_ != Role::Leader &&
          std::chrono::steady_clock::now() >= election_deadline_) {
        should_start_election = true;
      }
    }

    if (should_start_election) {
      start_election_round();
    }
  }
}

void RaftNode::heartbeat_loop() {
  while (running_.load()) {
    std::this_thread::sleep_for(
        std::chrono::milliseconds(timing_.heartbeat_interval_ms));
    std::uint64_t term_snapshot = 0;
    bool should_send = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!running_.load()) {
        break;
      }
      should_send = role_ == Role::Leader;
      term_snapshot = current_term_;
    }

    if (should_send) {
      send_heartbeat_round(term_snapshot);
    }
  }
}

void RaftNode::start_election_round() {
  std::uint64_t election_term = 0;
  std::vector<RaftPeer> peers_snapshot;
  std::size_t majority = 1;
  bool persist_failed = false;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!running_.load()) {
      return;
    }
    const std::uint64_t new_term = current_term_ + 1;
    if (!update_persistent_state_locked(new_term, node_id_)) {
      persist_failed = true;
      reset_election_deadline_locked();
    } else {
      role_ = Role::Candidate;
      leader_id_.clear();
      votes_received_.clear();
      votes_received_.insert(node_id_);
      reset_election_deadline_locked();

      election_term = current_term_;
      peers_snapshot = peers_;
      majority = (peers_snapshot.size() + 1) / 2 + 1;
    }
  }

  if (persist_failed) {
    log_line("Failed to persist new term/vote before starting election");
    return;
  }

  {
    std::ostringstream out;
    out << "Starting election term=" << election_term
        << " self_vote=1 majority=" << majority;
    log_line(out.str());
  }

  if (majority <= 1) {
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (role_ == Role::Candidate && current_term_ == election_term) {
        role_ = Role::Leader;
        leader_id_ = node_id_;
      }
    }
    log_line("Single-node quorum reached, became leader for term " +
             std::to_string(election_term));
    send_heartbeat_round(election_term);
    return;
  }

  struct VoteCollector {
    std::mutex mutex;
    std::condition_variable cv;
    std::queue<VoteReply> replies;
    std::size_t completed = 0;
    bool closed = false;
  };

  auto collector = std::make_shared<VoteCollector>();
  const std::size_t total_requests = peers_snapshot.size();
  for (const auto &peer : peers_snapshot) {
    schedule_outbound_task([this, peer, election_term, collector]() {
      VoteReply reply = request_vote_from_peer(peer, election_term);
      {
        std::lock_guard<std::mutex> lock(collector->mutex);
        ++collector->completed;
        if (!collector->closed) {
          collector->replies.push(std::move(reply));
        }
      }
      collector->cv.notify_one();
    });
  }

  auto close_collector = [&collector]() {
    std::lock_guard<std::mutex> lock(collector->mutex);
    collector->closed = true;
  };

  while (running_.load()) {
    VoteReply reply;
    bool has_reply = false;
    std::size_t completed = 0;
    {
      std::unique_lock<std::mutex> lock(collector->mutex);
      collector->cv.wait(lock, [this, &collector, total_requests]() {
        return !running_.load() || !collector->replies.empty() ||
               collector->completed >= total_requests;
      });

      if (!running_.load()) {
        return;
      }

      if (!collector->replies.empty()) {
        reply = std::move(collector->replies.front());
        collector->replies.pop();
        has_reply = true;
      }
      completed = collector->completed;
    }

    if (!has_reply) {
      if (completed >= total_requests) {
        break;
      }
      continue;
    }

    bool became_leader = false;
    bool stepped_down = false;
    bool election_stale = false;
    bool persist_failed = false;
    std::uint64_t new_term = 0;
    std::size_t votes = 0;

    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!running_.load()) {
        close_collector();
        return;
      }

      if (reply.got_response && reply.term > current_term_) {
        if (update_persistent_state_locked(reply.term, std::nullopt)) {
          become_follower_locked(reply.term);
          stepped_down = true;
          new_term = current_term_;
        } else {
          persist_failed = true;
        }
      }

      if (role_ != Role::Candidate || current_term_ != election_term) {
        election_stale = true;
      } else {
        if (reply.got_response && reply.vote_granted) {
          votes_received_.insert(reply.peer_id);
        }

        votes = votes_received_.size();
        if (votes >= majority) {
          role_ = Role::Leader;
          leader_id_ = node_id_;
          became_leader = true;
        }
      }
    }

    if (stepped_down) {
      log_line("Stepped down to follower due to higher term " +
               std::to_string(new_term));
      close_collector();
      return;
    }

    if (persist_failed) {
      log_line("Failed to persist higher term from RequestVote response");
      close_collector();
      return;
    }

    if (election_stale) {
      close_collector();
      return;
    }

    if (became_leader) {
      std::ostringstream out;
      out << "Won election term=" << election_term << " votes=" << votes << "/"
          << (peers_snapshot.size() + 1);
      log_line(out.str());
      close_collector();
      send_heartbeat_round(election_term);
      return;
    }
  }

  close_collector();
}

void RaftNode::send_heartbeat_round(std::uint64_t term) {
  std::vector<RaftPeer> peers_snapshot;
  std::size_t majority = 1;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!running_.load() || role_ != Role::Leader || current_term_ != term) {
      return;
    }
    peers_snapshot = peers_;
    majority = (peers_snapshot.size() + 1) / 2 + 1;
  }

  if (majority <= 1) {
    return;
  }

  struct HeartbeatCollector {
    std::mutex mutex;
    std::condition_variable cv;
    std::queue<HeartbeatReply> replies;
    std::size_t completed = 0;
    bool closed = false;
  };

  auto collector = std::make_shared<HeartbeatCollector>();
  const std::size_t total_requests = peers_snapshot.size();
  for (const auto &peer : peers_snapshot) {
    schedule_outbound_task([this, peer, term, collector]() {
      HeartbeatReply reply = send_heartbeat_to_peer(peer, term);
      {
        std::lock_guard<std::mutex> lock(collector->mutex);
        ++collector->completed;
        if (!collector->closed) {
          collector->replies.push(std::move(reply));
        }
      }
      collector->cv.notify_one();
    });
  }

  auto close_collector = [&collector]() {
    std::lock_guard<std::mutex> lock(collector->mutex);
    collector->closed = true;
  };

  std::size_t successful_acks = 1;
  while (running_.load()) {
    HeartbeatReply reply;
    bool has_reply = false;
    std::size_t completed = 0;
    {
      std::unique_lock<std::mutex> lock(collector->mutex);
      collector->cv.wait(lock, [this, &collector, total_requests]() {
        return !running_.load() || !collector->replies.empty() ||
               collector->completed >= total_requests;
      });

      if (!running_.load()) {
        return;
      }

      if (!collector->replies.empty()) {
        reply = std::move(collector->replies.front());
        collector->replies.pop();
        has_reply = true;
      }
      completed = collector->completed;
    }

    if (!has_reply) {
      if (completed >= total_requests) {
        break;
      }
      continue;
    }

    bool stepped_down = false;
    bool still_leader = true;
    bool quorum_reached = false;
    bool persist_failed = false;
    std::uint64_t new_term = 0;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!running_.load() || role_ != Role::Leader || current_term_ != term) {
        still_leader = false;
      } else if (reply.got_response && reply.term > current_term_) {
        if (update_persistent_state_locked(reply.term, std::nullopt)) {
          become_follower_locked(reply.term);
          stepped_down = true;
          new_term = current_term_;
        } else {
          persist_failed = true;
        }
      } else if (reply.got_response && reply.success &&
                 reply.term == current_term_) {
        ++successful_acks;
        quorum_reached = successful_acks >= majority;
      }
    }

    if (!still_leader) {
      close_collector();
      return;
    }

    if (stepped_down) {
      log_line("Stepped down to follower after heartbeat response with term " +
               std::to_string(new_term));
      close_collector();
      return;
    }

    if (persist_failed) {
      log_line("Failed to persist higher term from heartbeat response");
      close_collector();
      return;
    }

    if (quorum_reached) {
      close_collector();
      return;
    }
  }

  close_collector();
}

RaftNode::VoteReply RaftNode::request_vote_from_peer(const RaftPeer &peer,
                                                     std::uint64_t term) {
  VoteReply reply;
  reply.peer_id = peer.id;
  reply.term = term;

  zest::Envelope request;
  request.set_request_id(next_request_id_.fetch_add(1));
  request.set_from(node_id_);
  request.set_to(peer.id);
  auto *body = request.mutable_request_vote();
  body->set_term(term);
  body->set_candidate_id(node_id_);
  body->set_last_log_index(0);
  body->set_last_log_term(0);
  body->set_pre_vote(false);

  zest::Envelope response;
  if (!send_request_to_peer(peer, request, response)) {
    return reply;
  }

  if (!response.has_request_vote_resp()) {
    return reply;
  }

  reply.got_response = true;
  reply.vote_granted = response.request_vote_resp().vote_granted();
  reply.term = response.request_vote_resp().term();
  return reply;
}

RaftNode::HeartbeatReply RaftNode::send_heartbeat_to_peer(const RaftPeer &peer,
                                                          std::uint64_t term) {
  HeartbeatReply reply;
  reply.peer_id = peer.id;
  reply.term = term;

  zest::Envelope request;
  request.set_request_id(next_request_id_.fetch_add(1));
  request.set_from(node_id_);
  request.set_to(peer.id);
  auto *body = request.mutable_append_entries();
  body->set_term(term);
  body->set_leader_id(node_id_);
  body->set_prev_log_index(0);
  body->set_prev_log_term(0);
  body->set_leader_commit(0);

  zest::Envelope response;
  if (!send_request_to_peer(peer, request, response)) {
    return reply;
  }

  if (!response.has_append_entries_resp()) {
    return reply;
  }

  reply.got_response = true;
  reply.success = response.append_entries_resp().success();
  reply.term = response.append_entries_resp().term();
  return reply;
}

void RaftNode::initialize_peer_connections() {
  std::lock_guard<std::mutex> lock(peer_connections_mutex_);
  peer_connections_.clear();
  for (const auto &peer : peers_) {
    auto connection = std::make_shared<PersistentPeerConnection>();
    connection->peer = peer;
    peer_connections_.emplace(peer.id, std::move(connection));
  }
}

void RaftNode::close_peer_connections() {
  std::vector<std::shared_ptr<PersistentPeerConnection>> connections;
  {
    std::lock_guard<std::mutex> lock(peer_connections_mutex_);
    connections.reserve(peer_connections_.size());
    for (const auto &[_, connection] : peer_connections_) {
      connections.push_back(connection);
    }
    peer_connections_.clear();
  }

  for (const auto &connection : connections) {
    if (!connection) {
      continue;
    }
    std::lock_guard<std::mutex> lock(connection->mutex);
    close_peer_connection_locked(*connection);
  }
}

std::shared_ptr<RaftNode::PersistentPeerConnection>
RaftNode::get_peer_connection(const std::string &peer_id) const {
  std::lock_guard<std::mutex> lock(peer_connections_mutex_);
  const auto it = peer_connections_.find(peer_id);
  if (it == peer_connections_.end()) {
    return nullptr;
  }
  return it->second;
}

bool RaftNode::ensure_peer_connection_locked(
    PersistentPeerConnection &connection) {
  if (connection.fd >= 0) {
    return true;
  }

  auto connected_fd = connect_to_peer(connection.peer);
  if (!connected_fd.has_value()) {
    return false;
  }

  connection.fd = *connected_fd;
  return true;
}

void RaftNode::close_peer_connection_locked(
    PersistentPeerConnection &connection) {
  if (connection.fd < 0) {
    return;
  }

  ::shutdown(connection.fd, SHUT_RDWR);
  ::close(connection.fd);
  connection.fd = -1;
}

bool RaftNode::send_request_to_peer(const RaftPeer &peer,
                                    const zest::Envelope &request,
                                    zest::Envelope &response) {
  auto connection = get_peer_connection(peer.id);
  if (!connection) {
    return false;
  }

  std::lock_guard<std::mutex> lock(connection->mutex);
  constexpr int kMaxAttempts = 2;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    if (!running_.load()) {
      return false;
    }

    if (!ensure_peer_connection_locked(*connection)) {
      return false;
    }

    if (send_envelope(connection->fd, request)) {
      response.Clear();
      const IoStatus status = recv_envelope(connection->fd, response);
      if (status == IoStatus::kOk &&
          response.in_reply_to() == request.request_id()) {
        return true;
      }
    }

    close_peer_connection_locked(*connection);
  }

  return false;
}

bool RaftNode::load_persistent_state_locked() {
  std::ifstream in(state_file_path_);
  if (!in.is_open()) {
    if (!std::filesystem::exists(state_file_path_)) {
      current_term_ = 0;
      voted_for_.reset();
      return true;
    }
    return false;
  }

  std::uint64_t persisted_term = 0;
  int has_vote = 0;
  if (!(in >> persisted_term) || !(in >> has_vote)) {
    return false;
  }

  std::string ignored;
  std::getline(in, ignored);

  std::optional<std::string> persisted_vote = std::nullopt;
  if (has_vote != 0) {
    std::string vote;
    if (!std::getline(in, vote) || vote.empty()) {
      return false;
    }
    persisted_vote = std::move(vote);
  }

  current_term_ = persisted_term;
  voted_for_ = std::move(persisted_vote);
  return true;
}

bool RaftNode::persist_state_locked(
    std::uint64_t term, const std::optional<std::string> &voted_for) {
  std::ostringstream contents;
  contents << term << "\n";
  if (voted_for) {
    contents << 1 << "\n" << *voted_for << "\n";
  } else {
    contents << 0 << "\n";
  }

  return write_file_atomically(state_file_path_, contents.str());
}

bool RaftNode::update_persistent_state_locked(
    std::uint64_t term, std::optional<std::string> voted_for) {
  if (!persist_state_locked(term, voted_for)) {
    return false;
  }

  current_term_ = term;
  voted_for_ = std::move(voted_for);
  return true;
}

void RaftNode::reset_election_deadline_locked() {
  const int min_timeout =
      std::max(1, std::min(timing_.election_timeout_min_ms,
                           timing_.election_timeout_max_ms));
  const int max_timeout =
      std::max(min_timeout, std::max(timing_.election_timeout_min_ms,
                                     timing_.election_timeout_max_ms));
  std::uniform_int_distribution<int> dist(min_timeout, max_timeout);
  const int timeout_ms = dist(rng_);
  election_deadline_ =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
}

void RaftNode::become_follower_locked(std::uint64_t new_term) {
  if (new_term > current_term_) {
    current_term_ = new_term;
    voted_for_.reset();
  }
  role_ = Role::Follower;
  leader_id_.clear();
  votes_received_.clear();
  reset_election_deadline_locked();
}

void RaftNode::log_line(const std::string &line) {
  std::lock_guard<std::mutex> lock(log_mutex_);
  std::cout << "[" << node_id_ << "] " << line << std::endl;
}

std::optional<int> RaftNode::connect_to_peer(const RaftPeer &peer) const {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  addrinfo *results = nullptr;
  const std::string port_string = std::to_string(peer.port);
  const int gai_rc =
      ::getaddrinfo(peer.host.c_str(), port_string.c_str(), &hints, &results);
  if (gai_rc != 0) {
    return std::nullopt;
  }

  std::optional<int> connected_fd = std::nullopt;
  for (addrinfo *it = results; it != nullptr; it = it->ai_next) {
    int fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0) {
      continue;
    }

    const int original_flags = ::fcntl(fd, F_GETFL, 0);
    if (original_flags < 0) {
      ::close(fd);
      continue;
    }

    if (::fcntl(fd, F_SETFL, original_flags | O_NONBLOCK) < 0) {
      ::close(fd);
      continue;
    }

    int connect_rc = ::connect(fd, it->ai_addr, it->ai_addrlen);
    if (connect_rc < 0 && errno != EINPROGRESS) {
      ::close(fd);
      continue;
    }

    if (connect_rc < 0 && errno == EINPROGRESS) {
      pollfd pfd{};
      pfd.fd = fd;
      pfd.events = POLLOUT;
      const int poll_rc = ::poll(&pfd, 1, timing_.rpc_timeout_ms);
      if (poll_rc <= 0) {
        ::close(fd);
        continue;
      }

      int connect_error = 0;
      socklen_t error_len = sizeof(connect_error);
      if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &connect_error, &error_len) <
              0 ||
          connect_error != 0) {
        ::close(fd);
        continue;
      }
    }

    if (::fcntl(fd, F_SETFL, original_flags) < 0) {
      ::close(fd);
      continue;
    }

    if (!set_socket_timeouts(fd)) {
      ::close(fd);
      continue;
    }

    connected_fd = fd;
    break;
  }

  ::freeaddrinfo(results);
  return connected_fd;
}

bool RaftNode::set_socket_timeouts(int fd) const {
  const int timeout_ms = std::max(1, timing_.rpc_timeout_ms);
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;

  if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
    return false;
  }
  if (::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0) {
    return false;
  }
  return true;
}
