#include "api.grpc.pb.h"
#include "messages.pb.h"

#include <arpa/inet.h>
#include <grpcpp/grpcpp.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace
{

enum class IoStatus
{
    kOk,
    kClosed,
    kError
};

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

std::optional<int> parse_positive_int(std::string_view value)
{
    if (value.empty())
    {
        return std::nullopt;
    }

    int parsed = 0;
    for (char c : value)
    {
        if (c < '0' || c > '9')
        {
            return std::nullopt;
        }
        const int digit = c - '0';
        if (parsed > (std::numeric_limits<int>::max() - digit) / 10)
        {
            return std::nullopt;
        }
        parsed = parsed * 10 + digit;
    }

    if (parsed <= 0)
    {
        return std::nullopt;
    }
    return parsed;
}

int clamp_timeout_ms(std::uint32_t value, int fallback)
{
    if (value == 0)
    {
        return fallback;
    }
    if (value > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
    {
        return std::numeric_limits<int>::max();
    }
    return std::max(1, static_cast<int>(value));
}

void set_socket_timeout(int fd, int timeout_ms)
{
    timeval tv { };
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

int connect_to_server(const std::string& host, int port, int timeout_ms)
{
    addrinfo hints { };
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* results = nullptr;
    const std::string port_string = std::to_string(port);
    const int gai_rc = ::getaddrinfo(host.c_str(), port_string.c_str(), &hints, &results);
    if (gai_rc != 0)
    {
        return -1;
    }

    int socket_fd = -1;
    for (addrinfo* it = results; it != nullptr; it = it->ai_next)
    {
        socket_fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (socket_fd < 0)
        {
            continue;
        }

        set_socket_timeout(socket_fd, timeout_ms);
        if (::connect(socket_fd, it->ai_addr, it->ai_addrlen) == 0)
        {
            break;
        }

        ::close(socket_fd);
        socket_fd = -1;
    }

    ::freeaddrinfo(results);
    return socket_fd;
}

class RaftCommandServiceImpl final
    : public zest::api::v1::RaftCommandService::Service
{
public:
    RaftCommandServiceImpl(std::string raft_host, int raft_port,
        std::string default_target_node,
        int default_timeout_ms)
        : raft_host_(std::move(raft_host))
        , raft_port_(raft_port)
        , default_target_node_(std::move(default_target_node))
        , default_timeout_ms_(std::max(1, default_timeout_ms))
    { }

    grpc::Status Execute(grpc::ServerContext*,
        const zest::api::v1::ExecuteRequest* request,
        zest::ClientResponse* response) override
    {
        if (request == nullptr || response == nullptr)
        {
            return grpc::Status(grpc::StatusCode::INTERNAL, "invalid rpc state");
        }

        if (request->command().empty())
        {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                "command must not be empty");
        }

        const int timeout_ms = clamp_timeout_ms(request->timeout_ms(), default_timeout_ms_);
        const int fd = connect_to_server(raft_host_, raft_port_, timeout_ms);
        if (fd < 0)
        {
            return grpc::Status(grpc::StatusCode::UNAVAILABLE,
                "failed to connect to raft node");
        }

        const std::uint64_t request_id = next_request_id_.fetch_add(1);
        std::uint64_t seq_num = request->seq_num();
        if (seq_num == 0)
        {
            seq_num = request_id;
        }

        std::string client_id = request->client_id();
        if (client_id.empty())
        {
            client_id = "grpc-client";
        }

        std::string target_node = request->target_node();
        if (target_node.empty())
        {
            target_node = default_target_node_;
        }

        zest::Envelope outbound;
        outbound.set_request_id(request_id);
        outbound.set_from("grpc-gateway");
        outbound.set_to(target_node);

        auto* client_cmd = outbound.mutable_client_cmd();
        client_cmd->set_client_id(client_id);
        client_cmd->set_seq_num(seq_num);
        client_cmd->set_command(request->command());

        if (!send_envelope(fd, outbound))
        {
            ::close(fd);
            return grpc::Status(grpc::StatusCode::UNAVAILABLE,
                "failed to send command to raft node");
        }

        zest::Envelope inbound;
        const IoStatus status = recv_envelope(fd, inbound);
        ::close(fd);

        if (status != IoStatus::kOk)
        {
            return grpc::Status(grpc::StatusCode::UNAVAILABLE,
                "failed to read response from raft node");
        }

        if (!inbound.has_client_resp())
        {
            return grpc::Status(grpc::StatusCode::INTERNAL,
                "raft node returned non-client response");
        }

        response->CopyFrom(inbound.client_resp());
        return grpc::Status::OK;
    }

    grpc::Status Health(grpc::ServerContext*,
        const zest::api::v1::HealthRequest*,
        zest::api::v1::HealthResponse* response) override
    {
        if (response == nullptr)
        {
            return grpc::Status(grpc::StatusCode::INTERNAL, "invalid rpc state");
        }

        const int fd = connect_to_server(raft_host_, raft_port_, default_timeout_ms_);
        if (fd < 0)
        {
            response->set_ok(false);
            response->set_detail("raft node is unreachable");
            return grpc::Status::OK;
        }

        ::close(fd);
        response->set_ok(true);
        response->set_detail("ok");
        return grpc::Status::OK;
    }

private:
    const std::string raft_host_;
    const int raft_port_ = 0;
    const std::string default_target_node_;
    const int default_timeout_ms_ = 1000;
    std::atomic<std::uint64_t> next_request_id_ { 1 };
};

void print_usage(const char* program_name)
{
    std::cerr << "Usage:\n"
              << "  " << program_name
              << " <grpc_listen_addr> <raft_host> <raft_port>"
                 " [default_target_node] [default_timeout_ms]\n\n"
              << "Example:\n"
              << "  " << program_name << " 0.0.0.0:6000 127.0.0.1 5001 n1 1000\n";
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        print_usage(argv[0]);
        return 1;
    }

    const std::string grpc_listen_addr = argv[1];
    const std::string raft_host = argv[2];
    auto raft_port = parse_positive_int(argv[3]);
    if (!raft_port.has_value())
    {
        std::cerr << "Invalid raft_port\n";
        print_usage(argv[0]);
        return 1;
    }

    const std::string default_target_node = (argc >= 5) ? argv[4] : "";
    int default_timeout_ms = 1000;
    if (argc >= 6)
    {
        auto parsed = parse_positive_int(argv[5]);
        if (!parsed.has_value())
        {
            std::cerr << "Invalid default_timeout_ms\n";
            print_usage(argv[0]);
            return 1;
        }
        default_timeout_ms = *parsed;
    }

    RaftCommandServiceImpl service(raft_host, *raft_port, default_target_node,
        default_timeout_ms);

    grpc::ServerBuilder builder;
    builder.AddListeningPort(grpc_listen_addr, grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    if (!server)
    {
        std::cerr << "Failed to start gRPC server on " << grpc_listen_addr << "\n";
        return 1;
    }

    std::cout << "gRPC gateway listening on " << grpc_listen_addr
              << ", forwarding to " << raft_host << ":" << *raft_port;
    if (!default_target_node.empty())
    {
        std::cout << ", default_target_node=" << default_target_node;
    }
    std::cout << "\n";
    server->Wait();
    return 0;
}
