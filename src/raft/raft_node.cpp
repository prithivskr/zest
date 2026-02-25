#include "raft/raft_node.h"

#include "commands/command_catalog.h"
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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>

enum class IoStatus
{
    kOk,
    kClosed,
    kError
};

constexpr std::string_view kRaftLogMagic { "RLOG1\n" };
constexpr std::string_view kRaftSnapshotMagic { "RSNAP1\n" };
constexpr std::uint64_t kSnapshotMinNewEntries = 256;

IoStatus read_exact(int fd, void* buffer, std::size_t length)
{
    auto* bytes = static_cast<char*>(buffer);
    std::size_t received = 0;
    while (received < length)
    {
        const ssize_t rc = ::recv(fd, bytes + received, length - received, 0);
        if (rc == 0)
        {
            return IoStatus::kClosed;
        }
        if (rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return IoStatus::kError;
        }
        received += static_cast<std::size_t>(rc);
    }
    return IoStatus::kOk;
}

bool write_exact(int fd, const void* buffer, std::size_t length)
{
    const auto* bytes = static_cast<const char*>(buffer);
    std::size_t sent = 0;
    while (sent < length)
    {
        const ssize_t rc = ::send(fd, bytes + sent, length - sent, 0);
        if (rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        sent += static_cast<std::size_t>(rc);
    }
    return true;
}

bool send_envelope(int fd, const zest::Envelope& message)
{
    std::string payload;
    if (!message.SerializeToString(&payload))
    {
        return false;
    }
    if (payload.size() > std::numeric_limits<std::uint32_t>::max())
    {
        return false;
    }

    const std::uint32_t net_size = htonl(static_cast<std::uint32_t>(payload.size()));
    if (!write_exact(fd, &net_size, sizeof(net_size)))
    {
        return false;
    }
    return write_exact(fd, payload.data(), payload.size());
}

IoStatus recv_envelope(int fd, zest::Envelope& message)
{
    std::uint32_t net_size = 0;
    const IoStatus header_status = read_exact(fd, &net_size, sizeof(net_size));
    if (header_status != IoStatus::kOk)
    {
        return header_status;
    }

    const std::uint32_t payload_size = ntohl(net_size);
    std::string payload(payload_size, '\0');
    const IoStatus payload_status = read_exact(fd, payload.data(), payload.size());
    if (payload_status != IoStatus::kOk)
    {
        return payload_status;
    }

    if (!message.ParseFromString(payload))
    {
        return IoStatus::kError;
    }
    return IoStatus::kOk;
}

bool write_all_to_fd(int fd, const char* data, std::size_t length)
{
    std::size_t written = 0;
    while (written < length)
    {
        const ssize_t rc = ::write(fd, data + written, length - written);
        if (rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        written += static_cast<std::size_t>(rc);
    }
    return true;
}

bool write_file_atomically(const std::string& path,
    const std::string& contents)
{
    const std::string temp_path = path + ".tmp";
    const int fd = ::open(temp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
    {
        return false;
    }

    bool ok = write_all_to_fd(fd, contents.data(), contents.size());
    if (ok)
    {
        ok = ::fsync(fd) == 0;
    }

    const int close_rc = ::close(fd);
    if (close_rc < 0)
    {
        ok = false;
    }

    if (!ok)
    {
        ::unlink(temp_path.c_str());
        return false;
    }

    if (::rename(temp_path.c_str(), path.c_str()) < 0)
    {
        ::unlink(temp_path.c_str());
        return false;
    }

    return true;
}

std::string sanitize_for_filename(std::string_view value)
{
    std::string result;
    result.reserve(value.size());
    for (const char c : value)
    {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc) != 0 || c == '-' || c == '_')
        {
            result.push_back(c);
        }
        else
        {
            result.push_back('_');
        }
    }

    if (result.empty())
    {
        return "node";
    }
    return result;
}

bool parse_uint64_line(const std::string& line, std::uint64_t& value)
{
    if (line.empty())
    {
        return false;
    }

    std::uint64_t parsed = 0;
    for (const char c : line)
    {
        if (c < '0' || c > '9')
        {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
        {
            return false;
        }
        parsed = parsed * 10 + digit;
    }

    value = parsed;
    return true;
}

std::string quote_token_for_command(std::string_view value)
{
    std::ostringstream out;
    out << '"';
    for (const char c : value)
    {
        if (c == '"' || c == '\\')
        {
            out << '\\';
        }
        out << c;
    }
    out << '"';
    return out.str();
}

std::string quote_string(std::string_view value)
{
    std::ostringstream out;
    out << std::quoted(std::string(value));
    return out.str();
}

std::string format_double_for_command(double value)
{
    if (std::isinf(value))
    {
        return value > 0 ? "inf" : "-inf";
    }

    std::ostringstream out;
    out << std::setprecision(17) << value;
    std::string text = out.str();
    if (text.find('.') != std::string::npos)
    {
        while (!text.empty() && text.back() == '0')
        {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.')
        {
            text.pop_back();
        }
    }
    if (text == "-0")
    {
        return "0";
    }
    return text;
}

std::optional<std::string> render_value(const StoreValue& value, bool quote)
{
    if (const auto* str_obj = std::get_if<StringObject>(&value))
    {
        const auto text = str_obj->to_string();
        return quote ? quote_string(text) : text;
    }
    if (const auto* list_obj = std::get_if<ListObject>(&value))
    {
        std::ostringstream out;
        out << "[";
        for (std::size_t i = 0; i < list_obj->values.size(); ++i)
        {
            if (i > 0)
            {
                out << ", ";
            }
            out << quote_string(list_obj->values[i].to_string());
        }
        out << "]";
        return out.str();
    }
    if (const auto* zset_obj = std::get_if<SortedSetObject>(&value))
    {
        std::ostringstream out;
        out << "[";
        const auto items = zset_obj->values.range_by_rank(0, -1);
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            if (i > 0)
            {
                out << ", ";
            }
            out << "[" << quote_string(items[i].item) << ", " << items[i].score
                << "]";
        }
        out << "]";
        return out.str();
    }
    if (const auto* set_obj = std::get_if<SetObject>(&value))
    {
        std::vector<std::string> members(set_obj->values.begin(),
            set_obj->values.end());
        std::sort(members.begin(), members.end());

        std::ostringstream out;
        out << "{";
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            if (i > 0)
            {
                out << ", ";
            }
            out << quote_string(members[i]);
        }
        out << "}";
        return out.str();
    }
    if (const auto* hash_obj = std::get_if<HashObject>(&value))
    {
        std::vector<std::string> fields;
        fields.reserve(hash_obj->values.size());
        for (const auto& kv : hash_obj->values)
        {
            fields.push_back(kv.first);
        }
        std::sort(fields.begin(), fields.end());

        std::ostringstream out;
        out << "{";
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            if (i > 0)
            {
                out << ", ";
            }
            out << quote_string(fields[i]) << ": "
                << quote_string(hash_obj->values.at(fields[i]).to_string());
        }
        out << "}";
        return out.str();
    }
    return std::nullopt;
}

bool should_quote_scalar(CommandType type)
{
    return type == CommandType::Get || type == CommandType::LPop || type == CommandType::RPop || type == CommandType::LIndex || type == CommandType::ZScore || type == CommandType::ZIncrBy || type == CommandType::HGet;
}

std::chrono::milliseconds
client_request_timeout(const RaftTimingConfig& timing)
{
    const int timeout_ms = std::max(
        { timing.rpc_timeout_ms * 6, timing.heartbeat_interval_ms * 6, 1000 });
    return std::chrono::milliseconds(timeout_ms);
}

RaftNode::RaftNode(std::string node_id, int listen_port,
    std::vector<RaftPeer> peers, RaftTimingConfig timing)
    : node_id_(std::move(node_id))
    , state_file_path_("raft_state_" + sanitize_for_filename(node_id_) + ".txt")
    , log_file_path_("raft_log_" + sanitize_for_filename(node_id_) + ".bin")
    , snapshot_file_path_("raft_snapshot_" + sanitize_for_filename(node_id_) + ".bin")
    , commit_file_path_("raft_commit_" + sanitize_for_filename(node_id_) + ".txt")
    , listen_port_(listen_port)
    , peers_(std::move(peers))
    , timing_(timing)
    , rng_(static_cast<std::uint32_t>(
          std::chrono::steady_clock::now().time_since_epoch().count() ^ std::hash<std::string> { }(node_id_)))
{
    if (register_builtin_commands(command_registry_))
    {
        command_parser_ = std::make_unique<CommandParser>(command_registry_);
    }
}

RaftNode::~RaftNode() { stop(); }

void RaftNode::set_log_sink(std::function<void(std::string)> sink)
{
    std::lock_guard<std::mutex> lock(log_mutex_);
    log_sink_ = std::move(sink);
}

bool RaftNode::start()
{
    if (running_.exchange(true))
    {
        return false;
    }

    if (!command_parser_)
    {
        log_line("Failed to initialize command registry/parser");
        running_.store(false);
        return false;
    }

    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0)
    {
        log_line("socket() failed: " + std::string(std::strerror(errno)));
        running_.store(false);
        return false;
    }

    int reuse = 1;
    if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0)
    {
        log_line("setsockopt(SO_REUSEADDR) failed: " + std::string(std::strerror(errno)));
        ::close(listen_fd);
        running_.store(false);
        return false;
    }

    sockaddr_in address { };
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<std::uint16_t>(listen_port_));

    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&address),
            sizeof(address))
        < 0)
    {
        log_line("bind() failed: " + std::string(std::strerror(errno)));
        ::close(listen_fd);
        running_.store(false);
        return false;
    }

    if (::listen(listen_fd, SOMAXCONN) < 0)
    {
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
        next_index_by_peer_.clear();
        match_index_by_peer_.clear();

        if (!load_persistent_state_locked())
        {
            log_line("Failed to load persistent raft state from " + state_file_path_);
            ::close(listen_fd);
            listen_fd_ = -1;
            running_.store(false);
            return false;
        }

        if (!load_persistent_snapshot_locked())
        {
            log_line("Failed to load persistent raft snapshot from " + snapshot_file_path_);
            ::close(listen_fd);
            listen_fd_ = -1;
            running_.store(false);
            return false;
        }

        if (!load_persistent_log_locked())
        {
            log_line("Failed to load persistent raft log from " + log_file_path_);
            ::close(listen_fd);
            listen_fd_ = -1;
            running_.store(false);
            return false;
        }

        if (!load_persistent_commit_locked())
        {
            log_line("Failed to load persistent commit index from " + commit_file_path_);
            ::close(listen_fd);
            listen_fd_ = -1;
            running_.store(false);
            return false;
        }

        if (commit_index_ < snapshot_index_)
        {
            commit_index_ = snapshot_index_;
        }
        if (commit_index_ > last_log_index_locked())
        {
            commit_index_ = last_log_index_locked();
        }

        if (!rebuild_state_machine_locked())
        {
            log_line("Failed to rebuild state machine from committed log");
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
    for (int i = 0; i < worker_count; ++i)
    {
        inbound_workers_.emplace_back([this]() { inbound_worker_loop(); });
    }

    const std::size_t desired_outbound_workers = std::max<std::size_t>(1, peers_.size());
    const int outbound_worker_count = static_cast<int>(std::min<std::size_t>(desired_outbound_workers, 32));
    outbound_workers_.reserve(static_cast<std::size_t>(outbound_worker_count));
    for (int i = 0; i < outbound_worker_count; ++i)
    {
        outbound_workers_.emplace_back([this]() { outbound_worker_loop(); });
    }

    accept_thread_ = std::thread([this]() { accept_loop(); });
    election_thread_ = std::thread([this]() { election_loop(); });
    heartbeat_thread_ = std::thread([this]() { heartbeat_loop(); });
    apply_thread_ = std::thread([this]() { apply_loop(); });

    std::ostringstream out;
    out << "Listening on port " << listen_port_ << ", peers=" << peers_.size()
        << ", election_timeout_ms=[" << timing_.election_timeout_min_ms << ", "
        << timing_.election_timeout_max_ms
        << "], heartbeat_interval_ms=" << timing_.heartbeat_interval_ms;
    log_line(out.str());

    return true;
}

void RaftNode::stop()
{
    if (!running_.exchange(false))
    {
        return;
    }

    if (listen_fd_ >= 0)
    {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }

    close_peer_connections();

    {
        std::lock_guard<std::mutex> lock(active_conn_mutex_);
        for (const int fd : active_connections_)
        {
            ::shutdown(fd, SHUT_RDWR);
        }
    }

    inbound_cv_.notify_all();
    outbound_cv_.notify_all();
    state_cv_.notify_all();

    if (accept_thread_.joinable())
    {
        accept_thread_.join();
    }
    if (election_thread_.joinable())
    {
        election_thread_.join();
    }
    if (heartbeat_thread_.joinable())
    {
        heartbeat_thread_.join();
    }
    if (apply_thread_.joinable())
    {
        apply_thread_.join();
    }

    for (auto& worker : inbound_workers_)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }
    inbound_workers_.clear();

    for (auto& worker : outbound_workers_)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }
    outbound_workers_.clear();

    {
        std::lock_guard<std::mutex> lock(inbound_mutex_);
        while (!inbound_fds_.empty())
        {
            ::close(inbound_fds_.front());
            inbound_fds_.pop();
        }
    }

    {
        std::lock_guard<std::mutex> lock(outbound_mutex_);
        while (!outbound_tasks_.empty())
        {
            outbound_tasks_.pop();
        }
    }

    google::protobuf::ShutdownProtobufLibrary();
}

void RaftNode::accept_loop()
{
    while (running_.load())
    {
        sockaddr_in client_address { };
        socklen_t client_address_len = sizeof(client_address);
        const int client_fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_address),
            &client_address_len);
        if (client_fd < 0)
        {
            if (!running_.load())
            {
                break;
            }
            if (errno == EINTR)
            {
                continue;
            }
            log_line("accept() failed: " + std::string(std::strerror(errno)));
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(inbound_mutex_);
            if (!running_.load())
            {
                ::close(client_fd);
                continue;
            }
            inbound_fds_.push(client_fd);
        }
        inbound_cv_.notify_one();
    }
}

void RaftNode::inbound_worker_loop()
{
    while (true)
    {
        int client_fd = -1;
        {
            std::unique_lock<std::mutex> lock(inbound_mutex_);
            inbound_cv_.wait(
                lock, [this]() { return !running_.load() || !inbound_fds_.empty(); });

            if (!running_.load() && inbound_fds_.empty())
            {
                return;
            }

            if (!inbound_fds_.empty())
            {
                client_fd = inbound_fds_.front();
                inbound_fds_.pop();
            }
        }

        if (client_fd < 0)
        {
            continue;
        }

        if (!running_.load())
        {
            ::close(client_fd);
            continue;
        }

        handle_connection(client_fd);
    }
}

void RaftNode::outbound_worker_loop()
{
    while (true)
    {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(outbound_mutex_);
            outbound_cv_.wait(lock, [this]() {
                return !running_.load() || !outbound_tasks_.empty();
            });

            if (!running_.load() && outbound_tasks_.empty())
            {
                return;
            }

            if (!outbound_tasks_.empty())
            {
                task = std::move(outbound_tasks_.front());
                outbound_tasks_.pop();
            }
        }

        if (task)
        {
            task();
        }
    }
}

void RaftNode::apply_loop()
{
    while (running_.load())
    {
        std::uint64_t apply_index = 0;
        {
            std::unique_lock<std::mutex> lock(state_mutex_);
            state_cv_.wait(lock, [this]() {
                return !running_.load() || last_applied_ < commit_index_;
            });

            if (!running_.load())
            {
                return;
            }

            apply_index = last_applied_ + 1;
            if (apply_index == 0 || apply_index <= snapshot_index_ || apply_index > last_log_index_locked())
            {
                last_applied_ = commit_index_;
                state_cv_.notify_all();
                continue;
            }

            const std::size_t offset = static_cast<std::size_t>(apply_index - first_log_index_locked());
            if (offset >= log_entries_.size())
            {
                last_applied_ = commit_index_;
                state_cv_.notify_all();
                continue;
            }

            CommandResult command_result;
            const bool applied = apply_command_locked(log_entries_[offset].command, command_result);
            if (!applied)
            {
                std::ostringstream out;
                out << "Failed to apply command at index " << apply_index;
                log_line(out.str());
                command_result.ok = false;
                command_result.error_msg = "failed to apply command";
            }
            applied_results_[apply_index] = std::move(command_result);
            if (apply_index > 4096)
            {
                applied_results_.erase(apply_index - 4096);
            }

            last_applied_ = apply_index;
            state_cv_.notify_all();
            if (!maybe_snapshot_locked())
            {
                log_line("Failed to create/persist raft snapshot");
            }
        }
    }
}

void RaftNode::schedule_outbound_task(std::function<void()> task)
{
    {
        std::lock_guard<std::mutex> lock(outbound_mutex_);
        if (!running_.load())
        {
            return;
        }
        outbound_tasks_.push(std::move(task));
    }
    outbound_cv_.notify_one();
}

void RaftNode::handle_connection(int client_fd)
{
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

    while (running_.load())
    {
        zest::Envelope inbound;
        const IoStatus read_status = recv_envelope(client_fd, inbound);
        if (read_status == IoStatus::kClosed)
        {
            break;
        }
        if (read_status == IoStatus::kError)
        {
            break;
        }

        zest::Envelope outbound;
        outbound.set_request_id(next_request_id_.fetch_add(1));
        outbound.set_in_reply_to(inbound.request_id());
        outbound.set_from(node_id_);
        outbound.set_to(inbound.from());

        bool should_reply = false;

        if (inbound.has_request_vote())
        {
            const auto& request = inbound.request_vote();
            bool granted = false;
            bool saw_higher_term = false;
            bool persist_failed = false;
            std::uint64_t term_snapshot = 0;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (request.term() > current_term_)
                {
                    if (update_persistent_state_locked(request.term(), std::nullopt))
                    {
                        become_follower_locked(request.term());
                        saw_higher_term = true;
                    }
                    else
                    {
                        persist_failed = true;
                    }
                }

                if (!persist_failed && request.term() == current_term_)
                {
                    const bool can_vote_for_candidate = !voted_for_ || *voted_for_ == request.candidate_id();
                    const bool candidate_up_to_date = is_candidate_log_up_to_date_locked(
                        request.last_log_index(), request.last_log_term());

                    if (can_vote_for_candidate && candidate_up_to_date)
                    {
                        if (!voted_for_)
                        {
                            if (update_persistent_state_locked(current_term_,
                                    request.candidate_id()))
                            {
                                granted = true;
                                reset_election_deadline_locked();
                            }
                            else
                            {
                                persist_failed = true;
                            }
                        }
                        else
                        {
                            granted = true;
                            reset_election_deadline_locked();
                        }
                    }
                }

                term_snapshot = current_term_;
            }

            if (persist_failed)
            {
                log_line(
                    "Failed to persist vote/term state while handling RequestVote");
            }

            auto* response = outbound.mutable_request_vote_resp();
            response->set_term(term_snapshot);
            response->set_vote_granted(granted);
            response->set_pre_vote(false);
            response->set_voter_id(node_id_);
            should_reply = true;

            std::ostringstream out;
            out << "RequestVote from=" << inbound.from()
                << " candidate=" << request.candidate_id()
                << " req_term=" << request.term() << " local_term=" << term_snapshot
                << " vote_granted=" << (granted ? "true" : "false")
                << " candidate_last_index=" << request.last_log_index()
                << " candidate_last_term=" << request.last_log_term();
            if (saw_higher_term)
            {
                out << " (updated_term)";
            }
            log_line(out.str());
        }
        else if (inbound.has_append_entries())
        {
            const auto& request = inbound.append_entries();
            bool success = false;
            bool stepped_down = false;
            bool persist_failed = false;
            std::uint64_t term_snapshot = 0;
            std::uint64_t match_index = 0;
            std::uint64_t conflict_term = 0;
            std::uint64_t conflict_index = 0;

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (request.term() > current_term_)
                {
                    if (update_persistent_state_locked(request.term(), std::nullopt))
                    {
                        become_follower_locked(request.term());
                        stepped_down = true;
                    }
                    else
                    {
                        persist_failed = true;
                    }
                }

                if (!persist_failed)
                {
                    if (request.term() < current_term_)
                    {
                        success = false;
                        conflict_index = last_log_index_locked() + 1;
                    }
                    else
                    {
                        if (role_ != Role::Follower)
                        {
                            role_ = Role::Follower;
                            votes_received_.clear();
                            next_index_by_peer_.clear();
                            match_index_by_peer_.clear();
                            stepped_down = true;
                        }

                        leader_id_ = request.leader_id().empty() ? inbound.from()
                                                                 : request.leader_id();
                        reset_election_deadline_locked();

                        const std::uint64_t prev_index = request.prev_log_index();
                        const std::uint64_t prev_term = request.prev_log_term();

                        if (prev_index > last_log_index_locked())
                        {
                            success = false;
                            conflict_index = last_log_index_locked() + 1;
                        }
                        else if (prev_index < snapshot_index_)
                        {
                            success = false;
                            conflict_term = snapshot_term_;
                            conflict_index = snapshot_index_ + 1;
                        }
                        else if (prev_index > 0 && log_term_at_locked(prev_index) != prev_term)
                        {
                            success = false;
                            conflict_term = log_term_at_locked(prev_index);
                            std::uint64_t first_index = prev_index;
                            while (first_index > first_log_index_locked() && log_term_at_locked(first_index - 1) == conflict_term)
                            {
                                --first_index;
                            }
                            conflict_index = first_index;
                        }
                        else
                        {
                            std::vector<LogRecord> candidate_log = log_entries_;
                            bool changed = false;
                            std::uint64_t insert_index = prev_index + 1;

                            for (int i = 0; i < request.entries_size(); ++i)
                            {
                                const auto& incoming = request.entries(i);
                                if (insert_index <= snapshot_index_)
                                {
                                    ++insert_index;
                                    continue;
                                }

                                const std::uint64_t candidate_last_index = snapshot_index_ + static_cast<std::uint64_t>(candidate_log.size());

                                if (insert_index <= candidate_last_index)
                                {
                                    const std::size_t offset = static_cast<std::size_t>(
                                        insert_index - snapshot_index_ - 1);
                                    const auto& local_entry = candidate_log[offset];
                                    if (local_entry.term != incoming.term() || local_entry.command != incoming.command())
                                    {
                                        candidate_log.resize(offset);
                                        changed = true;
                                    }
                                }

                                if (insert_index > snapshot_index_ + static_cast<std::uint64_t>(candidate_log.size()))
                                {
                                    LogRecord next;
                                    next.term = incoming.term();
                                    next.command = incoming.command();
                                    candidate_log.push_back(std::move(next));
                                    changed = true;
                                }

                                ++insert_index;
                            }

                            if (changed)
                            {
                                if (!persist_log_entries_locked(candidate_log))
                                {
                                    persist_failed = true;
                                }
                                else
                                {
                                    log_entries_.swap(candidate_log);
                                }
                            }

                            if (!persist_failed)
                            {
                                success = true;
                                match_index = request.prev_log_index() + static_cast<std::uint64_t>(request.entries_size());
                                if (request.entries_size() == 0)
                                {
                                    match_index = request.prev_log_index();
                                }
                                match_index = std::max(match_index, snapshot_index_);

                                const std::uint64_t last_index = last_log_index_locked();
                                const std::uint64_t new_commit = std::min(request.leader_commit(), last_index);
                                if (new_commit > commit_index_)
                                {
                                    commit_index_ = new_commit;
                                    if (!persist_commit_locked())
                                    {
                                        log_line("Failed to persist commit index while handling "
                                                 "AppendEntries");
                                    }
                                    state_cv_.notify_all();
                                }
                            }
                        }
                    }
                }

                term_snapshot = current_term_;
            }

            if (persist_failed)
            {
                log_line("Failed to persist state/log while handling AppendEntries");
            }

            auto* response = outbound.mutable_append_entries_resp();
            response->set_term(term_snapshot);
            response->set_success(success);
            response->set_match_index(match_index);
            response->set_conflict_term(conflict_term);
            response->set_conflict_index(conflict_index);
            response->set_follower_id(node_id_);
            should_reply = true;

            if (stepped_down)
            {
                std::ostringstream out;
                out << "AppendEntries from=" << inbound.from()
                    << " leader=" << request.leader_id()
                    << " req_term=" << request.term() << " local_term=" << term_snapshot
                    << " transitioned_to_follower=true";
                log_line(out.str());
            }
        }
        else if (inbound.has_install_snapshot())
        {
            should_reply = true;
            auto* response = outbound.mutable_install_snapshot_resp();

            const auto& request = inbound.install_snapshot();
            bool persist_failed = false;
            bool success = false;
            std::uint64_t term_snapshot = 0;
            std::string apply_error;

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (request.term() > current_term_)
                {
                    if (update_persistent_state_locked(request.term(), std::nullopt))
                    {
                        become_follower_locked(request.term());
                    }
                    else
                    {
                        persist_failed = true;
                    }
                }

                if (!persist_failed)
                {
                    if (request.term() < current_term_)
                    {
                        success = false;
                    }
                    else
                    {
                        if (role_ != Role::Follower)
                        {
                            role_ = Role::Follower;
                            votes_received_.clear();
                            next_index_by_peer_.clear();
                            match_index_by_peer_.clear();
                        }

                        leader_id_ = request.leader_id().empty() ? inbound.from()
                                                                 : request.leader_id();
                        reset_election_deadline_locked();

                        if (request.offset() != 0 || !request.done())
                        {
                            success = false;
                        }
                        else
                        {
                            zest::SnapshotState snapshot;
                            if (!snapshot.ParseFromString(request.data()))
                            {
                                success = false;
                            }
                            else if (snapshot.last_included_index() != request.last_included_index() || snapshot.last_included_term() != request.last_included_term())
                            {
                                success = false;
                            }
                            else
                            {
                                const std::uint64_t previous_snapshot_index = snapshot_index_;
                                success = apply_snapshot_state_locked(snapshot, apply_error);
                                if (!success)
                                {
                                    persist_failed = true;
                                }
                                else
                                {
                                    const std::uint64_t compact_count = (snapshot_index_ > previous_snapshot_index)
                                        ? (snapshot_index_ - previous_snapshot_index)
                                        : 0;
                                    if (compact_count >= static_cast<std::uint64_t>(log_entries_.size()))
                                    {
                                        log_entries_.clear();
                                    }
                                    else if (compact_count > 0)
                                    {
                                        log_entries_.erase(
                                            log_entries_.begin(),
                                            log_entries_.begin() + static_cast<std::ptrdiff_t>(compact_count));
                                    }

                                    if (commit_index_ < snapshot_index_)
                                    {
                                        commit_index_ = snapshot_index_;
                                    }
                                    if (last_applied_ < snapshot_index_)
                                    {
                                        last_applied_ = snapshot_index_;
                                    }
                                    for (auto it = applied_results_.begin();
                                        it != applied_results_.end();)
                                    {
                                        if (it->first <= snapshot_index_)
                                        {
                                            it = applied_results_.erase(it);
                                        }
                                        else
                                        {
                                            ++it;
                                        }
                                    }

                                    if (!persist_snapshot_locked(snapshot) || !persist_current_log_locked() || !persist_commit_locked())
                                    {
                                        success = false;
                                        persist_failed = true;
                                    }
                                    state_cv_.notify_all();
                                }
                            }
                        }
                    }
                }

                term_snapshot = current_term_;
            }

            if (persist_failed)
            {
                log_line("Failed to apply install snapshot: " + apply_error);
            }

            response->set_term(term_snapshot);
            response->set_offset(request.offset() + static_cast<std::uint64_t>(request.data().size()));
            response->set_success(success);
            response->set_follower_id(node_id_);
        }
        else if (inbound.has_read_index_req())
        {
            should_reply = true;
            auto* response = outbound.mutable_read_index_resp();

            const auto& request = inbound.read_index_req();
            bool persist_failed = false;
            bool success = false;
            bool should_confirm_with_quorum = false;
            bool quorum_confirmed = false;
            std::uint64_t term_snapshot = 0;
            std::uint64_t read_index = 0;
            std::string leader_snapshot;

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (request.term() > current_term_)
                {
                    if (update_persistent_state_locked(request.term(), std::nullopt))
                    {
                        become_follower_locked(request.term());
                    }
                    else
                    {
                        persist_failed = true;
                    }
                }

                term_snapshot = current_term_;
                if (!persist_failed && role_ == Role::Leader && request.term() == current_term_)
                {
                    should_confirm_with_quorum = true;
                    leader_snapshot = node_id_;
                }
                else
                {
                    leader_snapshot = leader_id_;
                }
            }

            if (should_confirm_with_quorum)
            {
                quorum_confirmed = confirm_leadership_with_majority(term_snapshot);
            }

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                term_snapshot = current_term_;
                if (!persist_failed && should_confirm_with_quorum && quorum_confirmed && role_ == Role::Leader && current_term_ == request.term())
                {
                    success = true;
                    read_index = commit_index_;
                    leader_snapshot = node_id_;
                }
                else if (role_ == Role::Leader)
                {
                    leader_snapshot = node_id_;
                }
                else
                {
                    leader_snapshot = leader_id_;
                }
            }

            if (persist_failed)
            {
                log_line("Failed to persist higher term while handling ReadIndex");
            }

            response->set_term(term_snapshot);
            response->set_success(success);
            response->set_read_index(read_index);
            if (!leader_snapshot.empty())
            {
                response->set_leader_id(leader_snapshot);
            }
        }
        else if (inbound.has_client_cmd())
        {
            should_reply = true;
            auto* response = outbound.mutable_client_resp();
            response->set_ok(false);
            response->set_error(zest::CLIENT_ERROR_INTERNAL);

            const std::string command_line = inbound.client_cmd().command();
            if (command_line.empty())
            {
                set_response_internal_error(*response, "empty client command");
            }
            else if (!command_parser_)
            {
                set_response_internal_error(*response, "command parser unavailable");
            }
            else
            {
                bool should_forward = false;
                auto parse_result = command_parser_->parse(command_line);
                if (std::holds_alternative<ParseError>(parse_result))
                {
                    const auto& error = std::get<ParseError>(parse_result);
                    set_response_internal_error(*response, std::string("parse error: ") + error.message);
                }
                else
                {
                    const ParsedCommand parsed = std::get<ParsedCommand>(parse_result);
                    should_forward = parsed.mutating;
                }

                if (response->error_msg().empty())
                {
                    if (should_forward && try_forward_client_request(inbound, *response))
                    {
                        // Writes are forwarded to leader when not the leader locally.
                    }
                    else if (!process_client_command_local(command_line, *response))
                    {
                        if (response->error_msg().empty())
                        {
                            set_response_internal_error(*response,
                                "failed to execute client command");
                        }
                    }
                }
            }
        }

        if (should_reply && !send_envelope(client_fd, outbound))
        {
            break;
        }
    }

    cleanup();
}

void RaftNode::election_loop()
{
    while (running_.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        bool should_start_election = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!running_.load())
            {
                break;
            }
            if (role_ != Role::Leader && std::chrono::steady_clock::now() >= election_deadline_)
            {
                should_start_election = true;
            }
        }

        if (should_start_election)
        {
            start_election_round();
        }
    }
}

void RaftNode::heartbeat_loop()
{
    while (running_.load())
    {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(timing_.heartbeat_interval_ms));
        std::uint64_t term_snapshot = 0;
        bool should_send = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!running_.load())
            {
                break;
            }
            should_send = role_ == Role::Leader;
            term_snapshot = current_term_;
        }

        if (should_send)
        {
            send_heartbeat_round(term_snapshot);
        }
    }
}

void RaftNode::start_election_round()
{
    std::uint64_t election_term = 0;
    std::vector<RaftPeer> peers_snapshot;
    std::size_t majority = 1;
    bool persist_failed = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!running_.load())
        {
            return;
        }
        const std::uint64_t new_term = current_term_ + 1;
        if (!update_persistent_state_locked(new_term, node_id_))
        {
            persist_failed = true;
            reset_election_deadline_locked();
        }
        else
        {
            role_ = Role::Candidate;
            leader_id_.clear();
            votes_received_.clear();
            votes_received_.insert(node_id_);
            next_index_by_peer_.clear();
            match_index_by_peer_.clear();
            reset_election_deadline_locked();

            election_term = current_term_;
            peers_snapshot = peers_;
            majority = quorum_size();
        }
    }

    if (persist_failed)
    {
        log_line("Failed to persist new term/vote before starting election");
        return;
    }

    {
        std::ostringstream out;
        out << "Starting election term=" << election_term
            << " self_vote=1 majority=" << majority;
        log_line(out.str());
    }

    if (majority <= 1)
    {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (role_ == Role::Candidate && current_term_ == election_term)
            {
                role_ = Role::Leader;
                leader_id_ = node_id_;
                initialize_leader_replication_state_locked();
            }
        }
        log_line("Single-node quorum reached, became leader for term " + std::to_string(election_term));
        send_heartbeat_round(election_term);
        return;
    }

    struct VoteCollector
    {
        std::mutex mutex;
        std::condition_variable cv;
        std::queue<VoteReply> replies;
        std::size_t completed = 0;
        bool closed = false;
    };

    auto collector = std::make_shared<VoteCollector>();
    const std::size_t total_requests = peers_snapshot.size();
    for (const auto& peer : peers_snapshot)
    {
        schedule_outbound_task([this, peer, election_term, collector]() {
            VoteReply reply = request_vote_from_peer(peer, election_term);
            {
                std::lock_guard<std::mutex> lock(collector->mutex);
                ++collector->completed;
                if (!collector->closed)
                {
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

    while (running_.load())
    {
        VoteReply reply;
        bool has_reply = false;
        std::size_t completed = 0;
        {
            std::unique_lock<std::mutex> lock(collector->mutex);
            collector->cv.wait(lock, [this, &collector, total_requests]() {
                return !running_.load() || !collector->replies.empty() || collector->completed >= total_requests;
            });

            if (!running_.load())
            {
                return;
            }

            if (!collector->replies.empty())
            {
                reply = std::move(collector->replies.front());
                collector->replies.pop();
                has_reply = true;
            }
            completed = collector->completed;
        }

        if (!has_reply)
        {
            if (completed >= total_requests)
            {
                break;
            }
            continue;
        }

        bool became_leader = false;
        bool stepped_down = false;
        bool election_stale = false;
        bool persist_failed_resp = false;
        std::uint64_t new_term = 0;
        std::size_t votes = 0;

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!running_.load())
            {
                close_collector();
                return;
            }

            if (reply.got_response && reply.term > current_term_)
            {
                if (update_persistent_state_locked(reply.term, std::nullopt))
                {
                    become_follower_locked(reply.term);
                    stepped_down = true;
                    new_term = current_term_;
                }
                else
                {
                    persist_failed_resp = true;
                }
            }

            if (role_ != Role::Candidate || current_term_ != election_term)
            {
                election_stale = true;
            }
            else
            {
                if (reply.got_response && reply.vote_granted)
                {
                    votes_received_.insert(reply.peer_id);
                }

                votes = votes_received_.size();
                if (votes >= majority)
                {
                    role_ = Role::Leader;
                    leader_id_ = node_id_;
                    initialize_leader_replication_state_locked();
                    became_leader = true;
                }
            }
        }

        if (stepped_down)
        {
            log_line("Stepped down to follower due to higher term " + std::to_string(new_term));
            close_collector();
            return;
        }

        if (persist_failed_resp)
        {
            log_line("Failed to persist higher term from RequestVote response");
            close_collector();
            return;
        }

        if (election_stale)
        {
            close_collector();
            return;
        }

        if (became_leader)
        {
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

void RaftNode::send_heartbeat_round(std::uint64_t term)
{
    std::lock_guard<std::mutex> replication_lock(replication_mutex_);

    std::vector<RaftPeer> peers_snapshot;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!running_.load() || role_ != Role::Leader || current_term_ != term)
        {
            return;
        }
        peers_snapshot = peers_;
        maybe_advance_commit_index_locked();
    }

    if (peers_snapshot.empty())
    {
        return;
    }

    struct AppendCollector
    {
        std::mutex mutex;
        std::condition_variable cv;
        std::queue<AppendReply> replies;
        std::size_t completed = 0;
        bool closed = false;
    };

    auto collector = std::make_shared<AppendCollector>();
    const std::size_t total_requests = peers_snapshot.size();
    for (const auto& peer : peers_snapshot)
    {
        schedule_outbound_task([this, peer, term, collector]() {
            AppendReply reply = send_append_entries_to_peer(peer, term);
            {
                std::lock_guard<std::mutex> lock(collector->mutex);
                ++collector->completed;
                if (!collector->closed)
                {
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

    while (running_.load())
    {
        AppendReply reply;
        bool has_reply = false;
        std::size_t completed = 0;
        {
            std::unique_lock<std::mutex> lock(collector->mutex);
            collector->cv.wait(lock, [this, &collector, total_requests]() {
                return !running_.load() || !collector->replies.empty() || collector->completed >= total_requests;
            });

            if (!running_.load())
            {
                return;
            }

            if (!collector->replies.empty())
            {
                reply = std::move(collector->replies.front());
                collector->replies.pop();
                has_reply = true;
            }
            completed = collector->completed;
        }

        if (!has_reply)
        {
            if (completed >= total_requests)
            {
                break;
            }
            continue;
        }

        bool stepped_down = false;
        bool still_leader = true;
        bool persist_failed = false;
        std::uint64_t new_term = 0;

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!running_.load() || role_ != Role::Leader || current_term_ != term)
            {
                still_leader = false;
            }
            else if (reply.got_response && reply.term > current_term_)
            {
                if (update_persistent_state_locked(reply.term, std::nullopt))
                {
                    become_follower_locked(reply.term);
                    stepped_down = true;
                    new_term = current_term_;
                }
                else
                {
                    persist_failed = true;
                }
            }
            else if (reply.got_response && reply.term == current_term_)
            {
                auto next_it = next_index_by_peer_.find(reply.peer_id);
                auto match_it = match_index_by_peer_.find(reply.peer_id);
                if (next_it != next_index_by_peer_.end() && match_it != match_index_by_peer_.end())
                {
                    if (reply.success)
                    {
                        match_it->second = std::max(match_it->second, reply.match_index);
                        next_it->second = std::max(next_it->second, reply.match_index + 1);
                    }
                    else
                    {
                        const std::uint64_t current_next = std::max<std::uint64_t>(1, next_it->second);
                        const std::uint64_t local_last = last_log_index_locked();

                        std::uint64_t hinted_next = 0;
                        if (reply.conflict_term != 0)
                        {
                            std::uint64_t last_with_conflict_term = 0;
                            for (std::uint64_t index = local_last; index >= 1; --index)
                            {
                                if (log_term_at_locked(index) == reply.conflict_term)
                                {
                                    last_with_conflict_term = index;
                                    break;
                                }
                                if (index == 1)
                                {
                                    break;
                                }
                            }

                            if (last_with_conflict_term > 0)
                            {
                                hinted_next = last_with_conflict_term + 1;
                            }
                            else if (reply.conflict_index > 0)
                            {
                                hinted_next = reply.conflict_index;
                            }
                        }
                        else if (reply.conflict_index > 0)
                        {
                            hinted_next = reply.conflict_index;
                        }

                        if (hinted_next == 0)
                        {
                            hinted_next = (current_next > 1) ? (current_next - 1) : 1;
                        }

                        hinted_next = std::clamp<std::uint64_t>(hinted_next, 1, local_last + 1);

                        hinted_next = std::min(hinted_next, current_next - 1);

                        next_it->second = std::max<std::uint64_t>(1, hinted_next);
                    }
                }

                maybe_advance_commit_index_locked();
            }
        }

        if (!still_leader)
        {
            close_collector();
            return;
        }

        if (stepped_down)
        {
            log_line(
                "Stepped down to follower after AppendEntries response with term " + std::to_string(new_term));
            close_collector();
            return;
        }

        if (persist_failed)
        {
            log_line("Failed to persist higher term from AppendEntries response");
            close_collector();
            return;
        }
    }

    close_collector();
}

RaftNode::VoteReply RaftNode::request_vote_from_peer(const RaftPeer& peer,
    std::uint64_t term)
{
    VoteReply reply;
    reply.peer_id = peer.id;
    reply.term = term;

    std::uint64_t last_index = 0;
    std::uint64_t last_term = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        last_index = last_log_index_locked();
        last_term = last_log_term_locked();
    }

    zest::Envelope request;
    request.set_request_id(next_request_id_.fetch_add(1));
    request.set_from(node_id_);
    request.set_to(peer.id);
    auto* body = request.mutable_request_vote();
    body->set_term(term);
    body->set_candidate_id(node_id_);
    body->set_last_log_index(last_index);
    body->set_last_log_term(last_term);
    body->set_pre_vote(false);

    zest::Envelope response;
    if (!send_request_to_peer(peer, request, response))
    {
        return reply;
    }

    if (!response.has_request_vote_resp())
    {
        return reply;
    }

    reply.got_response = true;
    reply.vote_granted = response.request_vote_resp().vote_granted();
    reply.term = response.request_vote_resp().term();
    return reply;
}

RaftNode::AppendReply
RaftNode::send_append_entries_to_peer(const RaftPeer& peer,
    std::uint64_t term)
{
    AppendReply reply;
    reply.peer_id = peer.id;
    reply.term = term;

    zest::Envelope request;
    request.set_request_id(next_request_id_.fetch_add(1));
    request.set_from(node_id_);
    request.set_to(peer.id);
    bool is_snapshot_rpc = false;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!running_.load() || role_ != Role::Leader || current_term_ != term)
        {
            return reply;
        }

        auto next_it = next_index_by_peer_.find(peer.id);
        auto match_it = match_index_by_peer_.find(peer.id);
        if (next_it == next_index_by_peer_.end() || match_it == match_index_by_peer_.end())
        {
            const std::uint64_t default_next = last_log_index_locked() + 1;
            next_index_by_peer_[peer.id] = default_next;
            match_index_by_peer_[peer.id] = 0;
            next_it = next_index_by_peer_.find(peer.id);
            match_it = match_index_by_peer_.find(peer.id);
        }

        std::uint64_t next_index = std::max<std::uint64_t>(1, next_it->second);
        const std::uint64_t last_index = last_log_index_locked();
        if (next_index > last_index + 1)
        {
            next_index = last_index + 1;
            next_it->second = next_index;
        }

        if (next_index <= snapshot_index_)
        {
            zest::SnapshotState snapshot_state;
            if (!load_snapshot_file(snapshot_state))
            {
                return reply;
            }

            std::string payload;
            if (!snapshot_state.SerializeToString(&payload))
            {
                return reply;
            }

            auto* body = request.mutable_install_snapshot();
            body->set_term(term);
            body->set_leader_id(node_id_);
            body->set_last_included_index(snapshot_index_);
            body->set_last_included_term(snapshot_term_);
            body->set_offset(0);
            body->set_data(payload);
            body->set_done(true);
            is_snapshot_rpc = true;
        }
        else
        {
            auto* body = request.mutable_append_entries();
            body->set_term(term);
            body->set_leader_id(node_id_);
            body->set_prev_log_index(next_index - 1);
            body->set_prev_log_term(
                next_index > 1 ? log_term_at_locked(next_index - 1) : 0);
            body->set_leader_commit(commit_index_);

            for (std::uint64_t index = next_index; index <= last_index; ++index)
            {
                const std::size_t offset = static_cast<std::size_t>(index - first_log_index_locked());
                if (offset >= log_entries_.size())
                {
                    break;
                }
                const auto& record = log_entries_[offset];
                auto* entry = body->add_entries();
                entry->set_index(index);
                entry->set_term(record.term);
                entry->set_command(record.command);
            }
        }
    }

    zest::Envelope response;
    if (!send_request_to_peer(peer, request, response))
    {
        return reply;
    }

    if (is_snapshot_rpc)
    {
        if (!response.has_install_snapshot_resp())
        {
            return reply;
        }
        const auto& rpc_reply = response.install_snapshot_resp();
        reply.got_response = true;
        reply.success = rpc_reply.success();
        reply.term = rpc_reply.term();
        if (reply.success)
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            reply.match_index = snapshot_index_;
        }
        return reply;
    }

    if (!response.has_append_entries_resp())
    {
        return reply;
    }

    const auto& rpc_reply = response.append_entries_resp();
    reply.got_response = true;
    reply.success = rpc_reply.success();
    reply.term = rpc_reply.term();
    reply.match_index = rpc_reply.match_index();
    reply.conflict_term = rpc_reply.conflict_term();
    reply.conflict_index = rpc_reply.conflict_index();
    return reply;
}

void RaftNode::initialize_peer_connections()
{
    std::lock_guard<std::mutex> lock(peer_connections_mutex_);
    peer_connections_.clear();
    for (const auto& peer : peers_)
    {
        auto connection = std::make_shared<PersistentPeerConnection>();
        connection->peer = peer;
        peer_connections_.emplace(peer.id, std::move(connection));
    }
}

void RaftNode::close_peer_connections()
{
    std::vector<std::shared_ptr<PersistentPeerConnection>> connections;
    {
        std::lock_guard<std::mutex> lock(peer_connections_mutex_);
        connections.reserve(peer_connections_.size());
        for (const auto& [_, connection] : peer_connections_)
        {
            connections.push_back(connection);
        }
        peer_connections_.clear();
    }

    for (const auto& connection : connections)
    {
        if (!connection)
        {
            continue;
        }
        std::lock_guard<std::mutex> lock(connection->mutex);
        close_peer_connection_locked(*connection);
    }
}

std::shared_ptr<RaftNode::PersistentPeerConnection>
RaftNode::get_peer_connection(const std::string& peer_id) const
{
    std::lock_guard<std::mutex> lock(peer_connections_mutex_);
    const auto it = peer_connections_.find(peer_id);
    if (it == peer_connections_.end())
    {
        return nullptr;
    }
    return it->second;
}

bool RaftNode::ensure_peer_connection_locked(
    PersistentPeerConnection& connection)
{
    if (connection.fd >= 0)
    {
        return true;
    }

    auto connected_fd = connect_to_peer(connection.peer);
    if (!connected_fd.has_value())
    {
        return false;
    }

    connection.fd = *connected_fd;
    return true;
}

void RaftNode::close_peer_connection_locked(
    PersistentPeerConnection& connection)
{
    if (connection.fd < 0)
    {
        return;
    }

    ::shutdown(connection.fd, SHUT_RDWR);
    ::close(connection.fd);
    connection.fd = -1;
}

bool RaftNode::send_request_to_peer(const RaftPeer& peer,
    const zest::Envelope& request,
    zest::Envelope& response)
{
    auto connection = get_peer_connection(peer.id);
    if (!connection)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(connection->mutex);
    constexpr int kMaxAttempts = 2;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
    {
        if (!running_.load())
        {
            return false;
        }

        if (!ensure_peer_connection_locked(*connection))
        {
            return false;
        }

        if (send_envelope(connection->fd, request))
        {
            response.Clear();
            const IoStatus status = recv_envelope(connection->fd, response);
            if (status == IoStatus::kOk && response.in_reply_to() == request.request_id())
            {
                return true;
            }
        }

        close_peer_connection_locked(*connection);
    }

    return false;
}

std::size_t RaftNode::quorum_size() const
{
    return (peers_.size() + 1) / 2 + 1;
}

std::uint64_t RaftNode::first_log_index_locked() const
{
    return snapshot_index_ + 1;
}

std::uint64_t RaftNode::last_log_index_locked() const
{
    return snapshot_index_ + static_cast<std::uint64_t>(log_entries_.size());
}

std::uint64_t RaftNode::last_log_term_locked() const
{
    if (!log_entries_.empty())
    {
        return log_entries_.back().term;
    }
    return snapshot_term_;
}

std::uint64_t RaftNode::log_term_at_locked(std::uint64_t index) const
{
    if (index == 0)
    {
        return 0;
    }
    if (index == snapshot_index_)
    {
        return snapshot_term_;
    }
    if (index < first_log_index_locked() || index > last_log_index_locked())
    {
        return 0;
    }

    const std::size_t offset = static_cast<std::size_t>(index - first_log_index_locked());
    if (offset >= log_entries_.size())
    {
        return 0;
    }
    return log_entries_[offset].term;
}

bool RaftNode::is_candidate_log_up_to_date_locked(
    std::uint64_t candidate_last_index,
    std::uint64_t candidate_last_term) const
{
    const std::uint64_t local_last_term = last_log_term_locked();
    if (candidate_last_term != local_last_term)
    {
        return candidate_last_term > local_last_term;
    }

    return candidate_last_index >= last_log_index_locked();
}

void RaftNode::initialize_leader_replication_state_locked()
{
    next_index_by_peer_.clear();
    match_index_by_peer_.clear();

    const std::uint64_t next_index = last_log_index_locked() + 1;
    for (const auto& peer : peers_)
    {
        next_index_by_peer_[peer.id] = next_index;
        match_index_by_peer_[peer.id] = 0;
    }
}

void RaftNode::maybe_advance_commit_index_locked()
{
    if (role_ != Role::Leader)
    {
        return;
    }

    const std::uint64_t previous_commit = commit_index_;
    const std::uint64_t last_index = last_log_index_locked();
    const std::size_t majority = quorum_size();

    for (std::uint64_t index = commit_index_ + 1; index <= last_index; ++index)
    {
        if (log_term_at_locked(index) != current_term_)
        {
            continue;
        }

        std::size_t replicated = 1;
        for (const auto& peer : peers_)
        {
            const auto it = match_index_by_peer_.find(peer.id);
            if (it != match_index_by_peer_.end() && it->second >= index)
            {
                ++replicated;
            }
        }

        if (replicated >= majority)
        {
            commit_index_ = index;
        }
    }

    if (commit_index_ > previous_commit)
    {
        if (!persist_commit_locked())
        {
            log_line("Failed to persist commit index after leader advancement");
        }
        state_cv_.notify_all();
    }
}

RaftNode::LocalAppendResult
RaftNode::append_local_entry_locked(const std::string& command_bytes,
    std::uint64_t expected_term,
    std::uint64_t& new_index)
{
    if (role_ != Role::Leader || current_term_ != expected_term)
    {
        return LocalAppendResult::kNotLeader;
    }

    std::vector<LogRecord> candidate_log = log_entries_;
    LogRecord record;
    record.term = current_term_;
    record.command = command_bytes;
    candidate_log.push_back(std::move(record));

    if (!persist_log_entries_locked(candidate_log))
    {
        return LocalAppendResult::kPersistFailed;
    }

    log_entries_.swap(candidate_log);
    new_index = last_log_index_locked();
    maybe_advance_commit_index_locked();
    return LocalAppendResult::kOk;
}

bool RaftNode::wait_for_commit_or_step_down(std::uint64_t term,
    std::uint64_t index,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    while (running_.load())
    {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (role_ != Role::Leader || current_term_ != term)
            {
                return false;
            }
            if (commit_index_ >= index)
            {
                return true;
            }
        }

        send_heartbeat_round(term);

        std::unique_lock<std::mutex> lock(state_mutex_);
        if (role_ != Role::Leader || current_term_ != term)
        {
            return false;
        }
        if (commit_index_ >= index)
        {
            return true;
        }

        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }

        state_cv_.wait_until(lock, deadline, [this, term, index]() {
            return !running_.load() || role_ != Role::Leader || current_term_ != term || commit_index_ >= index;
        });

        if (commit_index_ >= index)
        {
            return true;
        }
        if (!running_.load() || role_ != Role::Leader || current_term_ != term)
        {
            return false;
        }

        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
    }

    return false;
}

bool RaftNode::wait_for_apply(std::uint64_t index,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(state_mutex_);
    while (running_.load() && last_applied_ < index)
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }

        state_cv_.wait_until(lock, deadline, [this, index]() {
            return !running_.load() || last_applied_ >= index;
        });
    }

    return last_applied_ >= index;
}

bool RaftNode::confirm_leadership_with_majority(std::uint64_t term)
{
    std::lock_guard<std::mutex> replication_lock(replication_mutex_);

    std::vector<RaftPeer> peers_snapshot;
    std::size_t majority = 1;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!running_.load() || role_ != Role::Leader || current_term_ != term)
        {
            return false;
        }
        peers_snapshot = peers_;
        majority = quorum_size();
    }

    if (majority <= 1)
    {
        return true;
    }

    struct AppendCollector
    {
        std::mutex mutex;
        std::condition_variable cv;
        std::queue<AppendReply> replies;
        std::size_t completed = 0;
        bool closed = false;
    };

    auto collector = std::make_shared<AppendCollector>();
    const std::size_t total_requests = peers_snapshot.size();
    for (const auto& peer : peers_snapshot)
    {
        schedule_outbound_task([this, peer, term, collector]() {
            AppendReply reply = send_append_entries_to_peer(peer, term);
            {
                std::lock_guard<std::mutex> lock(collector->mutex);
                ++collector->completed;
                if (!collector->closed)
                {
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

    std::size_t confirmations = 1;
    const auto deadline = std::chrono::steady_clock::now() + client_request_timeout(timing_);

    while (running_.load())
    {
        if (confirmations >= majority)
        {
            close_collector();
            return true;
        }

        AppendReply reply;
        bool has_reply = false;
        std::size_t completed = 0;
        {
            std::unique_lock<std::mutex> lock(collector->mutex);
            collector->cv.wait_until(
                lock, deadline, [this, &collector, total_requests] {
                    return !running_.load() || !collector->replies.empty() || collector->completed >= total_requests;
                });

            if (!running_.load())
            {
                close_collector();
                return false;
            }

            if (!collector->replies.empty())
            {
                reply = std::move(collector->replies.front());
                collector->replies.pop();
                has_reply = true;
            }
            completed = collector->completed;
        }

        if (!has_reply)
        {
            if (std::chrono::steady_clock::now() >= deadline || completed >= total_requests)
            {
                break;
            }
            continue;
        }

        if (!reply.got_response)
        {
            continue;
        }

        bool still_leader = true;
        bool stepped_down = false;
        bool persist_failed = false;
        std::uint64_t new_term = 0;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!running_.load() || role_ != Role::Leader || current_term_ != term)
            {
                still_leader = false;
            }
            else if (reply.term > current_term_)
            {
                if (update_persistent_state_locked(reply.term, std::nullopt))
                {
                    become_follower_locked(reply.term);
                    stepped_down = true;
                    new_term = current_term_;
                }
                else
                {
                    persist_failed = true;
                }
            }
            else if (reply.term == current_term_)
            {
                ++confirmations;
            }
        }

        if (!still_leader)
        {
            close_collector();
            return false;
        }

        if (stepped_down)
        {
            log_line(
                "Stepped down to follower after ReadIndex confirmation term update " + std::to_string(new_term));
            close_collector();
            return false;
        }

        if (persist_failed)
        {
            log_line("Failed to persist higher term during ReadIndex confirmation");
            close_collector();
            return false;
        }
    }

    close_collector();
    return confirmations >= majority;
}

bool RaftNode::execute_command_locked(const ParsedCommand& command,
    CommandResult& result)
{
    result = CommandResult { };
    if (command.type == CommandType::Unknown)
    {
        result.ok = false;
        result.error_msg = "unsupported command";
        return true;
    }
    if (command.type == CommandType::Replay)
    {
        result.ok = false;
        result.error_msg = "REPLAY is not supported in raft mode";
        return true;
    }

    auto exec_result = store_.execute(command);
    if (command.pipe_store_key.has_value() && exec_result.has_value())
    {
        store_.apply_set(*command.pipe_store_key, *exec_result);
    }
    result.raw_value = exec_result;

    if (command.type == CommandType::Set || command.type == CommandType::Del || command.type == CommandType::Clear || command.type == CommandType::LTrim)
    {
        result.ok = true;
        result.rendered_value = "OK";
        return true;
    }

    if (command.type == CommandType::LSet)
    {
        if (exec_result.has_value())
        {
            result.ok = true;
            result.rendered_value = "OK";
        }
        else
        {
            result.ok = false;
            result.error_msg = "index out of range";
        }
        return true;
    }

    if (!exec_result.has_value())
    {
        result.ok = true;
        result.rendered_value = "(nil)";
        return true;
    }

    auto rendered = render_value(*exec_result, should_quote_scalar(command.type));
    if (!rendered.has_value())
    {
        result.ok = true;
        result.rendered_value = "(unsupported type)";
        return true;
    }

    result.ok = true;
    result.rendered_value = std::move(*rendered);
    return true;
}

void RaftNode::set_response_not_leader_locked(
    zest::ClientResponse& response) const
{
    response.set_ok(false);
    response.set_error(zest::CLIENT_ERROR_NOT_LEADER);
    response.set_error_msg("not leader");
    fill_leader_hint_locked(response);
}

void RaftNode::set_response_internal_error(zest::ClientResponse& response,
    std::string_view message) const
{
    response.set_ok(false);
    response.set_error(zest::CLIENT_ERROR_INTERNAL);
    response.set_error_msg(std::string(message));
}

void RaftNode::set_response_timeout(zest::ClientResponse& response,
    std::string_view message) const
{
    response.set_ok(false);
    response.set_error(zest::CLIENT_ERROR_TIMEOUT);
    response.set_error_msg(std::string(message));
}

void RaftNode::set_response_from_command_result(
    const CommandResult& result, zest::ClientResponse& response) const
{
    if (!result.ok)
    {
        set_response_internal_error(response, result.error_msg.empty() ? "command failed" : result.error_msg);
        return;
    }

    response.set_ok(true);
    response.set_error(zest::CLIENT_ERROR_NONE);
    response.set_error_msg("");
    response.set_value(result.rendered_value);
}

bool RaftNode::request_read_index_from_leader(std::uint64_t& leader_commit,
    zest::ClientResponse& response)
{
    std::optional<RaftPeer> leader_peer;
    std::uint64_t term_snapshot = 0;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (role_ == Role::Leader)
        {
            leader_commit = commit_index_;
            return true;
        }

        term_snapshot = current_term_;
        if (leader_id_.empty() || leader_id_ == node_id_)
        {
            set_response_not_leader_locked(response);
            return false;
        }

        for (const auto& peer : peers_)
        {
            if (peer.id == leader_id_)
            {
                leader_peer = peer;
                break;
            }
        }
        if (!leader_peer.has_value())
        {
            set_response_not_leader_locked(response);
            return false;
        }
    }

    zest::Envelope request;
    request.set_request_id(next_request_id_.fetch_add(1));
    request.set_from(node_id_);
    request.set_to(leader_peer->id);
    auto* body = request.mutable_read_index_req();
    body->set_term(term_snapshot);
    body->set_requester_id(node_id_);

    zest::Envelope rpc_response;
    if (!send_request_to_peer(*leader_peer, request, rpc_response) || !rpc_response.has_read_index_resp())
    {
        set_response_timeout(response, "failed to obtain read index from leader");
        return false;
    }

    const auto& read_index = rpc_response.read_index_resp();
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (read_index.term() > current_term_)
        {
            if (!update_persistent_state_locked(read_index.term(), std::nullopt))
            {
                set_response_internal_error(
                    response, "failed to persist higher term from read index response");
                return false;
            }
            become_follower_locked(read_index.term());
        }

        if (!read_index.success())
        {
            if (!read_index.leader_id().empty())
            {
                leader_id_ = read_index.leader_id();
            }
            set_response_not_leader_locked(response);
            return false;
        }
    }

    leader_commit = read_index.read_index();
    return true;
}

bool RaftNode::try_forward_client_request(const zest::Envelope& inbound,
    zest::ClientResponse& response)
{
    std::optional<RaftPeer> leader_peer;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (role_ == Role::Leader)
        {
            return false;
        }
        if (leader_id_.empty() || leader_id_ == node_id_)
        {
            set_response_not_leader_locked(response);
            return true;
        }

        for (const auto& peer : peers_)
        {
            if (peer.id == leader_id_)
            {
                leader_peer = peer;
                break;
            }
        }
        if (!leader_peer.has_value())
        {
            set_response_not_leader_locked(response);
            return true;
        }
    }

    zest::Envelope forwarded_request;
    forwarded_request.CopyFrom(inbound);
    forwarded_request.set_request_id(next_request_id_.fetch_add(1));
    forwarded_request.clear_in_reply_to();
    forwarded_request.set_from(node_id_);
    forwarded_request.set_to(leader_peer->id);

    zest::Envelope forwarded_response;
    if (send_request_to_peer(*leader_peer, forwarded_request,
            forwarded_response)
        && forwarded_response.has_client_resp())
    {
        response.CopyFrom(forwarded_response.client_resp());
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        set_response_not_leader_locked(response);
    }
    if (response.error_msg().empty())
    {
        response.set_error_msg("failed to forward request to leader");
    }

    return true;
}

bool RaftNode::process_client_command_local(const std::string& command_line,
    zest::ClientResponse& response)
{
    if (!command_parser_)
    {
        set_response_internal_error(response, "command parser unavailable");
        return false;
    }

    auto parse_result = command_parser_->parse(command_line);
    if (std::holds_alternative<ParseError>(parse_result))
    {
        const auto& error = std::get<ParseError>(parse_result);
        set_response_internal_error(response,
            std::string("parse error: ") + error.message);
        return false;
    }

    const ParsedCommand command = std::get<ParsedCommand>(parse_result);
    if (command.type == CommandType::Replay)
    {
        set_response_internal_error(response,
            "REPLAY is not supported in raft mode");
        return false;
    }

    const auto timeout = client_request_timeout(timing_);
    if (command.mutating)
    {
        std::uint64_t term_snapshot = 0;
        std::uint64_t entry_index = 0;
        LocalAppendResult append_result = LocalAppendResult::kNotLeader;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            term_snapshot = current_term_;
            append_result = append_local_entry_locked(command_line, term_snapshot, entry_index);
            if (append_result == LocalAppendResult::kNotLeader)
            {
                set_response_not_leader_locked(response);
            }
        }

        if (append_result == LocalAppendResult::kNotLeader)
        {
            return true;
        }
        if (append_result == LocalAppendResult::kPersistFailed)
        {
            set_response_internal_error(response, "failed to persist log entry");
            return false;
        }

        if (!wait_for_commit_or_step_down(term_snapshot, entry_index, timeout))
        {
            bool still_leader = false;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                still_leader = role_ == Role::Leader && current_term_ == term_snapshot;
                if (!still_leader)
                {
                    set_response_not_leader_locked(response);
                }
            }
            if (still_leader)
            {
                set_response_timeout(response, "timed out waiting for commit");
            }
            return false;
        }

        if (!wait_for_apply(entry_index, timeout))
        {
            set_response_timeout(response, "timed out waiting for apply");
            return false;
        }

        CommandResult command_result;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (role_ != Role::Leader || current_term_ != term_snapshot)
            {
                set_response_not_leader_locked(response);
                return true;
            }

            const auto it = applied_results_.find(entry_index);
            if (it == applied_results_.end())
            {
                set_response_internal_error(response, "missing applied command result");
                return false;
            }
            command_result = it->second;
            applied_results_.erase(it);
        }

        set_response_from_command_result(command_result, response);
        return command_result.ok;
    }

    std::uint64_t committed_snapshot = 0;
    bool is_leader = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        is_leader = role_ == Role::Leader;
        if (is_leader)
        {
            committed_snapshot = commit_index_;
        }
    }

    if (!is_leader)
    {
        if (!request_read_index_from_leader(committed_snapshot, response))
        {
            return response.error() == zest::CLIENT_ERROR_NOT_LEADER;
        }
    }

    if (!wait_for_apply(committed_snapshot, timeout))
    {
        set_response_timeout(response, "timed out waiting for apply");
        return false;
    }

    CommandResult command_result;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!execute_command_locked(command, command_result))
        {
            set_response_internal_error(response, "failed to execute command");
            return false;
        }
    }

    set_response_from_command_result(command_result, response);
    return command_result.ok;
}

bool RaftNode::apply_command_locked(const std::string& command_bytes,
    CommandResult& result)
{
    if (!command_parser_)
    {
        result.ok = false;
        result.error_msg = "command parser unavailable";
        return false;
    }

    auto parse_result = command_parser_->parse(command_bytes);
    if (std::holds_alternative<ParseError>(parse_result))
    {
        const auto& error = std::get<ParseError>(parse_result);
        result.ok = false;
        result.error_msg = std::string("parse error: ") + error.message;
        return false;
    }

    const ParsedCommand command = std::get<ParsedCommand>(parse_result);
    if (command.type == CommandType::Replay)
    {
        result.ok = false;
        result.error_msg = "REPLAY is not supported in raft mode";
        return false;
    }

    return execute_command_locked(command, result);
}

bool RaftNode::rebuild_state_machine_locked()
{
    store_.apply_clear();
    applied_results_.clear();
    last_applied_ = snapshot_index_;

    if (snapshot_index_ > 0)
    {
        zest::SnapshotState snapshot;
        if (!load_snapshot_file(snapshot))
        {
            return false;
        }
        std::string snapshot_error;
        if (!apply_snapshot_state_locked(snapshot, snapshot_error))
        {
            return false;
        }
        last_applied_ = snapshot_index_;
    }

    const std::uint64_t target = std::min(commit_index_, last_log_index_locked());
    for (std::uint64_t index = snapshot_index_ + 1; index <= target; ++index)
    {
        const std::size_t offset = static_cast<std::size_t>(index - first_log_index_locked());
        if (offset >= log_entries_.size())
        {
            return false;
        }
        CommandResult result;
        if (!apply_command_locked(log_entries_[offset].command, result))
        {
            return false;
        }
        applied_results_[index] = std::move(result);
        if (index > 4096)
        {
            applied_results_.erase(index - 4096);
        }
        last_applied_ = index;
    }

    return true;
}

void RaftNode::fill_leader_hint_locked(zest::ClientResponse& response) const
{
    if (leader_id_.empty())
    {
        return;
    }

    auto* hint = response.mutable_leader_hint();
    hint->set_leader_id(leader_id_);

    if (leader_id_ == node_id_)
    {
        hint->set_leader_addr("127.0.0.1:" + std::to_string(listen_port_));
        return;
    }

    for (const auto& peer : peers_)
    {
        if (peer.id == leader_id_)
        {
            hint->set_leader_addr(peer.host + ":" + std::to_string(peer.port));
            return;
        }
    }
}

bool RaftNode::load_persistent_state_locked()
{
    std::ifstream in(state_file_path_);
    if (!in.is_open())
    {
        if (!std::filesystem::exists(state_file_path_))
        {
            current_term_ = 0;
            voted_for_.reset();
            return true;
        }
        return false;
    }

    std::uint64_t persisted_term = 0;
    int has_vote = 0;
    if (!(in >> persisted_term) || !(in >> has_vote))
    {
        return false;
    }

    std::string ignored;
    std::getline(in, ignored);

    std::optional<std::string> persisted_vote = std::nullopt;
    if (has_vote != 0)
    {
        std::string vote;
        if (!std::getline(in, vote) || vote.empty())
        {
            return false;
        }
        persisted_vote = std::move(vote);
    }

    current_term_ = persisted_term;
    voted_for_ = std::move(persisted_vote);
    return true;
}

bool RaftNode::persist_state_locked(
    std::uint64_t term, const std::optional<std::string>& voted_for)
{
    std::ostringstream contents;
    contents << term << "\n";
    if (voted_for)
    {
        contents << 1 << "\n"
                 << *voted_for << "\n";
    }
    else
    {
        contents << 0 << "\n";
    }

    return write_file_atomically(state_file_path_, contents.str());
}

bool RaftNode::update_persistent_state_locked(
    std::uint64_t term, std::optional<std::string> voted_for)
{
    if (!persist_state_locked(term, voted_for))
    {
        return false;
    }

    current_term_ = term;
    voted_for_ = std::move(voted_for);
    return true;
}

bool RaftNode::load_snapshot_file(zest::SnapshotState& snapshot) const
{
    std::ifstream in(snapshot_file_path_, std::ios::binary);
    if (!in.is_open())
    {
        return false;
    }

    std::string data((std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    if (data.size() < kRaftSnapshotMagic.size() || data.compare(0, kRaftSnapshotMagic.size(), kRaftSnapshotMagic) != 0)
    {
        return false;
    }

    const std::string payload = data.substr(kRaftSnapshotMagic.size());
    return snapshot.ParseFromString(payload);
}

bool RaftNode::load_persistent_snapshot_locked()
{
    if (!std::filesystem::exists(snapshot_file_path_))
    {
        snapshot_index_ = 0;
        snapshot_term_ = 0;
        return true;
    }

    zest::SnapshotState snapshot;
    if (!load_snapshot_file(snapshot))
    {
        return false;
    }

    snapshot_index_ = snapshot.last_included_index();
    snapshot_term_ = snapshot.last_included_term();
    return true;
}

bool RaftNode::persist_snapshot_locked(const zest::SnapshotState& snapshot)
{
    std::string payload;
    if (!snapshot.SerializeToString(&payload))
    {
        return false;
    }

    std::string contents;
    contents.reserve(kRaftSnapshotMagic.size() + payload.size());
    contents.append(kRaftSnapshotMagic.data(), kRaftSnapshotMagic.size());
    contents.append(payload);
    return write_file_atomically(snapshot_file_path_, contents);
}

bool RaftNode::apply_snapshot_state_locked(const zest::SnapshotState& snapshot,
    std::string& error)
{
    if (!command_parser_)
    {
        error = "command parser unavailable";
        return false;
    }

    Store candidate_store;
    for (const auto& line : snapshot.replay_commands())
    {
        auto parse_result = command_parser_->parse(line);
        if (std::holds_alternative<ParseError>(parse_result))
        {
            error = "snapshot parse error: " + std::get<ParseError>(parse_result).message;
            return false;
        }

        const ParsedCommand command = std::get<ParsedCommand>(parse_result);
        if (command.type == CommandType::Unknown || command.type == CommandType::Replay || !command.mutating)
        {
            error = "snapshot contains non-mutating or unsupported command";
            return false;
        }
        (void)candidate_store.execute(command);
    }

    store_.import_entries(candidate_store.export_entries());
    snapshot_index_ = snapshot.last_included_index();
    snapshot_term_ = snapshot.last_included_term();
    return true;
}

std::vector<std::string>
RaftNode::build_snapshot_replay_commands_locked() const
{
    std::vector<std::string> commands;
    const auto entries = store_.export_entries();
    commands.reserve(entries.size());

    for (const auto& entry : entries)
    {
        const std::string key = entry.first;
        if (const auto* str_obj = std::get_if<StringObject>(&entry.second))
        {
            commands.push_back("SET " + key + " " + quote_token_for_command(str_obj->to_string()));
            continue;
        }

        if (const auto* list_obj = std::get_if<ListObject>(&entry.second))
        {
            if (list_obj->values.empty())
            {
                continue;
            }
            std::ostringstream out;
            out << "RPUSH " << key;
            for (const auto& item : list_obj->values)
            {
                out << " " << quote_token_for_command(item.to_string());
            }
            commands.push_back(out.str());
            continue;
        }

        if (const auto* zset_obj = std::get_if<SortedSetObject>(&entry.second))
        {
            const auto items = zset_obj->values.range_by_rank(0, -1);
            if (items.empty())
            {
                continue;
            }
            std::ostringstream out;
            out << "ZADD " << key;
            for (const auto& item : items)
            {
                out << " " << format_double_for_command(item.score) << " "
                    << quote_token_for_command(item.item);
            }
            commands.push_back(out.str());
            continue;
        }

        if (const auto* set_obj = std::get_if<SetObject>(&entry.second))
        {
            if (set_obj->values.empty())
            {
                continue;
            }
            std::vector<std::string> members(set_obj->values.begin(),
                set_obj->values.end());
            std::sort(members.begin(), members.end());
            std::ostringstream out;
            out << "SADD " << key;
            for (const auto& member : members)
            {
                out << " " << quote_token_for_command(member);
            }
            commands.push_back(out.str());
            continue;
        }

        if (const auto* hash_obj = std::get_if<HashObject>(&entry.second))
        {
            if (hash_obj->values.empty())
            {
                continue;
            }
            std::vector<std::string> fields;
            fields.reserve(hash_obj->values.size());
            for (const auto& kv : hash_obj->values)
            {
                fields.push_back(kv.first);
            }
            std::sort(fields.begin(), fields.end());
            std::ostringstream out;
            out << "HSET " << key;
            for (const auto& field : fields)
            {
                out << " " << quote_token_for_command(field) << " "
                    << quote_token_for_command(hash_obj->values.at(field).to_string());
            }
            commands.push_back(out.str());
            continue;
        }
    }

    return commands;
}

bool RaftNode::maybe_snapshot_locked()
{
    if (commit_index_ <= snapshot_index_ || last_applied_ < commit_index_)
    {
        return true;
    }

    const std::uint64_t newly_committed = commit_index_ - snapshot_index_;
    if (newly_committed < kSnapshotMinNewEntries)
    {
        return true;
    }

    const std::uint64_t new_snapshot_index = commit_index_;
    const std::uint64_t new_snapshot_term = log_term_at_locked(new_snapshot_index);
    if (new_snapshot_index == 0 || new_snapshot_term == 0)
    {
        return true;
    }

    zest::SnapshotState snapshot;
    snapshot.set_last_included_index(new_snapshot_index);
    snapshot.set_last_included_term(new_snapshot_term);
    for (const auto& line : build_snapshot_replay_commands_locked())
    {
        snapshot.add_replay_commands(line);
    }

    if (!persist_snapshot_locked(snapshot))
    {
        return false;
    }

    const std::uint64_t compact_count = new_snapshot_index - snapshot_index_;
    if (compact_count >= static_cast<std::uint64_t>(log_entries_.size()))
    {
        log_entries_.clear();
    }
    else
    {
        log_entries_.erase(log_entries_.begin(),
            log_entries_.begin() + static_cast<std::ptrdiff_t>(compact_count));
    }

    snapshot_index_ = new_snapshot_index;
    snapshot_term_ = new_snapshot_term;
    if (commit_index_ < snapshot_index_)
    {
        commit_index_ = snapshot_index_;
    }
    if (last_applied_ < snapshot_index_)
    {
        last_applied_ = snapshot_index_;
    }

    if (!persist_current_log_locked() || !persist_commit_locked())
    {
        return false;
    }

    for (auto it = applied_results_.begin(); it != applied_results_.end();)
    {
        if (it->first <= snapshot_index_)
        {
            it = applied_results_.erase(it);
        }
        else
        {
            ++it;
        }
    }

    std::ostringstream out;
    out << "Created snapshot at index=" << snapshot_index_
        << " term=" << snapshot_term_
        << " remaining_log_entries=" << log_entries_.size();
    log_line(out.str());
    return true;
}

bool RaftNode::load_persistent_log_locked()
{
    std::ifstream in(log_file_path_, std::ios::binary);
    if (!in.is_open())
    {
        if (!std::filesystem::exists(log_file_path_))
        {
            log_entries_.clear();
            return true;
        }
        return false;
    }

    std::string data((std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());

    if (data.empty())
    {
        log_entries_.clear();
        return true;
    }

    if (data.size() < kRaftLogMagic.size() || data.compare(0, kRaftLogMagic.size(), kRaftLogMagic) != 0)
    {
        return false;
    }

    std::vector<LogRecord> loaded;
    std::size_t offset = kRaftLogMagic.size();
    while (offset < data.size())
    {
        if (offset + sizeof(std::uint32_t) > data.size())
        {
            return false;
        }

        std::uint32_t net_size = 0;
        std::memcpy(&net_size, data.data() + offset, sizeof(net_size));
        offset += sizeof(net_size);

        const std::uint32_t payload_size = ntohl(net_size);
        if (offset + payload_size > data.size())
        {
            return false;
        }

        zest::LogEntry entry;
        if (!entry.ParseFromArray(data.data() + offset,
                static_cast<int>(payload_size)))
        {
            return false;
        }

        LogRecord record;
        record.term = entry.term();
        record.command = entry.command();
        const std::uint64_t expected_index = first_log_index_locked() + static_cast<std::uint64_t>(loaded.size());
        if (entry.index() != 0)
        {
            if (entry.index() < expected_index)
            {
                offset += payload_size;
                continue;
            }
            if (entry.index() > expected_index)
            {
                return false;
            }
        }
        loaded.push_back(std::move(record));

        offset += payload_size;
    }

    log_entries_.swap(loaded);
    return true;
}

bool RaftNode::persist_log_entries_locked(
    const std::vector<LogRecord>& entries)
{
    std::string contents;
    contents.reserve(entries.size() * 64 + kRaftLogMagic.size());
    contents.append(kRaftLogMagic.data(), kRaftLogMagic.size());

    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        zest::LogEntry entry;
        entry.set_index(first_log_index_locked() + static_cast<std::uint64_t>(i));
        entry.set_term(entries[i].term);
        entry.set_command(entries[i].command);

        std::string payload;
        if (!entry.SerializeToString(&payload))
        {
            return false;
        }
        if (payload.size() > std::numeric_limits<std::uint32_t>::max())
        {
            return false;
        }

        const std::uint32_t net_size = htonl(static_cast<std::uint32_t>(payload.size()));
        contents.append(reinterpret_cast<const char*>(&net_size),
            sizeof(net_size));
        contents.append(payload);
    }

    return write_file_atomically(log_file_path_, contents);
}

bool RaftNode::persist_current_log_locked()
{
    return persist_log_entries_locked(log_entries_);
}

bool RaftNode::load_persistent_commit_locked()
{
    std::ifstream in(commit_file_path_);
    if (!in.is_open())
    {
        if (!std::filesystem::exists(commit_file_path_))
        {
            commit_index_ = 0;
            return true;
        }
        return false;
    }

    std::string line;
    if (!std::getline(in, line))
    {
        commit_index_ = 0;
        return true;
    }

    std::uint64_t persisted_commit = 0;
    if (!parse_uint64_line(line, persisted_commit))
    {
        return false;
    }

    commit_index_ = persisted_commit;
    return true;
}

bool RaftNode::persist_commit_locked()
{
    std::ostringstream out;
    out << commit_index_ << "\n";
    return write_file_atomically(commit_file_path_, out.str());
}

void RaftNode::reset_election_deadline_locked()
{
    const int min_timeout = std::max(1, std::min(timing_.election_timeout_min_ms, timing_.election_timeout_max_ms));
    const int max_timeout = std::max(min_timeout, std::max(timing_.election_timeout_min_ms, timing_.election_timeout_max_ms));
    std::uniform_int_distribution<int> dist(min_timeout, max_timeout);
    const int timeout_ms = dist(rng_);
    election_deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
}

void RaftNode::become_follower_locked(std::uint64_t new_term)
{
    if (new_term > current_term_)
    {
        current_term_ = new_term;
        voted_for_.reset();
    }
    role_ = Role::Follower;
    leader_id_.clear();
    votes_received_.clear();
    next_index_by_peer_.clear();
    match_index_by_peer_.clear();
    reset_election_deadline_locked();
}

void RaftNode::log_line(const std::string& line)
{
    std::lock_guard<std::mutex> lock(log_mutex_);
    const auto now = std::chrono::system_clock::now();
    const auto now_time = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch())
        % 1000;

    std::tm local_tm { };
#if defined(_WIN32)
    localtime_s(&local_tm, &now_time);
#else
    localtime_r(&now_time, &local_tm);
#endif

    std::ostringstream ts;
    ts << std::put_time(&local_tm, "%Y-%m-%d %H:%M:%S") << '.' << std::setw(3)
       << std::setfill('0') << millis.count();

    const std::string formatted = "[" + ts.str() + "] [" + node_id_ + "] " + line;
    if (log_sink_)
    {
        log_sink_(formatted);
        return;
    }
    std::cout << formatted << std::endl;
}

std::optional<int> RaftNode::connect_to_peer(const RaftPeer& peer) const
{
    addrinfo hints { };
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* results = nullptr;
    const std::string port_string = std::to_string(peer.port);
    const int gai_rc = ::getaddrinfo(peer.host.c_str(), port_string.c_str(), &hints, &results);
    if (gai_rc != 0)
    {
        return std::nullopt;
    }

    std::optional<int> connected_fd = std::nullopt;
    for (addrinfo* it = results; it != nullptr; it = it->ai_next)
    {
        int fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0)
        {
            continue;
        }

        const int original_flags = ::fcntl(fd, F_GETFL, 0);
        if (original_flags < 0)
        {
            ::close(fd);
            continue;
        }

        if (::fcntl(fd, F_SETFL, original_flags | O_NONBLOCK) < 0)
        {
            ::close(fd);
            continue;
        }

        int connect_rc = ::connect(fd, it->ai_addr, it->ai_addrlen);
        if (connect_rc < 0 && errno != EINPROGRESS)
        {
            ::close(fd);
            continue;
        }

        if (connect_rc < 0 && errno == EINPROGRESS)
        {
            pollfd pfd { };
            pfd.fd = fd;
            pfd.events = POLLOUT;
            const int poll_rc = ::poll(&pfd, 1, timing_.rpc_timeout_ms);
            if (poll_rc <= 0)
            {
                ::close(fd);
                continue;
            }

            int connect_error = 0;
            socklen_t error_len = sizeof(connect_error);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &connect_error, &error_len) < 0 || connect_error != 0)
            {
                ::close(fd);
                continue;
            }
        }

        if (::fcntl(fd, F_SETFL, original_flags) < 0)
        {
            ::close(fd);
            continue;
        }

        if (!set_socket_timeouts(fd))
        {
            ::close(fd);
            continue;
        }

        connected_fd = fd;
        break;
    }

    ::freeaddrinfo(results);
    return connected_fd;
}

bool RaftNode::set_socket_timeouts(int fd) const
{
    const int timeout_ms = std::max(1, timing_.rpc_timeout_ms);
    timeval tv { };
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
    {
        return false;
    }
    if (::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0)
    {
        return false;
    }
    return true;
}
