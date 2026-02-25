#include "raft/raft_node.h"

#include "commands/command_parser.h"
#include "messages.pb.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{

std::atomic<bool> g_should_stop { false };
constexpr int kEscapeReadTimeoutMs = 25;
constexpr std::size_t kMaxCommandHistory = 500;

constexpr const char* kAnsiReset = "\x1b[0m";
constexpr const char* kAnsiLogMeta = "\x1b[38;5;111m";
constexpr const char* kAnsiRightPane = "\x1b[38;5;152m";
constexpr const char* kAnsiInputRow = "\x1b[38;5;222m";

void signal_handler(int) { g_should_stop.store(true); }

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

int connect_to_server(const std::string& host, int port)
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

void print_usage(const char* program_name)
{
    std::cerr << "Usage:\n"
              << "  " << program_name
              << " <node_id> <listen_port> [peers] [election_min_ms] "
                 "[election_max_ms] [heartbeat_ms] [rpc_timeout_ms] [workers]\n\n"
              << "Peer list format:\n"
              << "  node2@127.0.0.1:5002,node3@127.0.0.1:5003\n";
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

std::optional<RaftPeer> parse_peer(std::string_view raw)
{
    const std::size_t at = raw.find('@');
    const std::size_t colon = raw.rfind(':');
    if (at == std::string_view::npos || colon == std::string_view::npos || at == 0 || colon <= at + 1 || colon + 1 >= raw.size())
    {
        return std::nullopt;
    }

    RaftPeer peer;
    peer.id = std::string(raw.substr(0, at));
    peer.host = std::string(raw.substr(at + 1, colon - at - 1));
    auto port = parse_positive_int(raw.substr(colon + 1));
    if (!port.has_value())
    {
        return std::nullopt;
    }
    peer.port = *port;
    return peer;
}

std::optional<std::vector<RaftPeer>>
parse_peer_list(const std::string& raw_peers, const std::string& self_id)
{
    std::vector<RaftPeer> peers;
    if (raw_peers.empty())
    {
        return peers;
    }

    std::size_t start = 0;
    while (start <= raw_peers.size())
    {
        const std::size_t comma = raw_peers.find(',', start);
        const std::size_t end = (comma == std::string::npos) ? raw_peers.size() : comma;
        const std::string_view token(raw_peers.data() + start, end - start);
        if (token.empty())
        {
            return std::nullopt;
        }

        auto parsed = parse_peer(token);
        if (!parsed.has_value())
        {
            return std::nullopt;
        }
        if (parsed->id != self_id)
        {
            peers.push_back(*parsed);
        }

        if (comma == std::string::npos)
        {
            break;
        }
        start = comma + 1;
    }

    return peers;
}

bool read_byte_with_timeout(int fd, int timeout_ms, char& out)
{
    for (;;)
    {
        pollfd pfd { };
        pfd.fd = fd;
        pfd.events = POLLIN;

        const int poll_rc = ::poll(&pfd, 1, timeout_ms);
        if (poll_rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        if (poll_rc == 0 || (pfd.revents & POLLIN) == 0)
        {
            return false;
        }

        const ssize_t nread = ::read(fd, &out, 1);
        if (nread == 1)
        {
            return true;
        }
        if (nread < 0 && errno == EINTR)
        {
            continue;
        }
        return false;
    }
}

std::string read_escape_sequence(int fd)
{
    std::string sequence;
    char ch = '\0';
    if (!read_byte_with_timeout(fd, kEscapeReadTimeoutMs, ch))
    {
        return sequence;
    }
    sequence.push_back(ch);

    if (ch != '[' && ch != 'O')
    {
        return sequence;
    }

    for (int i = 0; i < 8; ++i)
    {
        if (!read_byte_with_timeout(fd, kEscapeReadTimeoutMs, ch))
        {
            break;
        }
        sequence.push_back(ch);
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalpha(uc) || ch == '~')
        {
            break;
        }
    }

    return sequence;
}

std::string format_client_response(const zest::ClientResponse& response)
{
    if (response.ok())
    {
        return response.value();
    }

    std::string rendered = "(error) ";
    rendered += response.error_msg().empty() ? "request failed" : response.error_msg();

    if (response.error() == zest::CLIENT_ERROR_NOT_LEADER && response.has_leader_hint())
    {
        const auto& hint = response.leader_hint();
        if (!hint.leader_id().empty())
        {
            rendered += " (leader=" + hint.leader_id();
            if (!hint.leader_addr().empty())
            {
                rendered += "@" + hint.leader_addr();
            }
            rendered += ")";
        }
    }

    return rendered;
}

class RawTerminalGuard
{
public:
    RawTerminalGuard()
    {
        if (!::isatty(STDIN_FILENO))
        {
            return;
        }
        if (::tcgetattr(STDIN_FILENO, &original_) != 0)
        {
            return;
        }

        termios raw = original_;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL));
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;

        if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == 0)
        {
            enabled_ = true;
        }
    }

    ~RawTerminalGuard()
    {
        if (enabled_)
        {
            ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &original_);
        }
    }

    RawTerminalGuard(const RawTerminalGuard&) = delete;
    RawTerminalGuard& operator=(const RawTerminalGuard&) = delete;

    [[nodiscard]] bool enabled() const { return enabled_; }

private:
    bool enabled_ = false;
    termios original_ { };
};

class RaftTui
{
public:
    explicit RaftTui(std::string prompt_prefix)
        : prompt_prefix_(std::move(prompt_prefix))
        , enabled_(::isatty(STDOUT_FILENO) && ::isatty(STDIN_FILENO))
    {
        if (enabled_)
        {
            std::cout << "\x1b[?1049h\x1b[2J\x1b[H\x1b[?25l" << std::flush;
            render_locked();
        }
    }

    ~RaftTui()
    {
        if (enabled_)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::cout << "\x1b[?25h\x1b[2J\x1b[H\x1b[?1049l" << std::flush;
        }
    }

    void append_left(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clean = sanitize(line);
        if (!enabled_)
        {
            std::cout << clean << "\n"
                      << std::flush;
            return;
        }
        push_history_locked(left_history_, clean);
        render_locked();
    }

    void append_right(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clean = sanitize(line);
        if (!enabled_)
        {
            std::cout << clean << "\n"
                      << std::flush;
            return;
        }
        push_history_locked(right_history_, clean);
        render_locked();
    }

    void set_input(const std::string& line,
        std::size_t cursor_pos = std::string::npos)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        input_line_ = sanitize(line);
        if (cursor_pos == std::string::npos)
        {
            input_cursor_pos_ = input_line_.size();
        }
        else
        {
            input_cursor_pos_ = std::min(cursor_pos, input_line_.size());
        }
        render_locked();
    }

    [[nodiscard]] bool enabled() const { return enabled_; }

private:
    enum class CellStyle
    {
        kDefault,
        kLogMeta,
        kRightOutput,
        kRightInput
    };

    struct StyledLogLine
    {
        std::string text;
        int metadata_prefix_chars = 0;
    };

    static constexpr std::size_t kMaxHistoryLines = 1000;

    static std::string sanitize(const std::string& line)
    {
        std::string clean;
        clean.reserve(line.size());
        for (char c : line)
        {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (c == '\t')
            {
                clean += "    ";
            }
            else if (uc >= 32 && uc != 127)
            {
                clean.push_back(c);
            }
        }
        return clean;
    }

    static void push_history_locked(std::deque<std::string>& history,
        const std::string& line)
    {
        history.push_back(line);
        if (history.size() > kMaxHistoryLines)
        {
            history.pop_front();
        }
    }

    static std::vector<std::string> wrap_line(const std::string& line,
        int width)
    {
        if (width <= 0)
        {
            return { };
        }
        if (line.empty())
        {
            return { "" };
        }

        std::vector<std::string> wrapped;
        for (std::size_t pos = 0; pos < line.size();
            pos += static_cast<std::size_t>(width))
        {
            wrapped.push_back(line.substr(pos, static_cast<std::size_t>(width)));
        }
        return wrapped;
    }

    static std::vector<std::string>
    collect_visible_lines(const std::deque<std::string>& history, int width,
        int visible_rows)
    {
        if (visible_rows <= 0 || width <= 0)
        {
            return { };
        }

        std::vector<std::string> reversed;
        reversed.reserve(static_cast<std::size_t>(visible_rows));

        for (auto it = history.rbegin(); it != history.rend(); ++it)
        {
            auto chunks = wrap_line(*it, width);
            for (auto chunk_it = chunks.rbegin(); chunk_it != chunks.rend();
                ++chunk_it)
            {
                reversed.push_back(*chunk_it);
                if (static_cast<int>(reversed.size()) >= visible_rows)
                {
                    break;
                }
            }
            if (static_cast<int>(reversed.size()) >= visible_rows)
            {
                break;
            }
        }

        std::reverse(reversed.begin(), reversed.end());
        return reversed;
    }

    static int log_metadata_prefix_length(const std::string& line)
    {
        std::size_t pos = 0;
        int groups = 0;

        while (groups < 2 && pos < line.size() && line[pos] == '[')
        {
            const std::size_t close = line.find(']', pos + 1);
            if (close == std::string::npos)
            {
                break;
            }
            pos = close + 1;
            if (pos < line.size() && line[pos] == ' ')
            {
                ++pos;
            }
            ++groups;
        }

        return static_cast<int>(pos);
    }

    static std::vector<StyledLogLine>
    wrap_log_line_with_hanging_indent(const std::string& line, int width)
    {
        if (width <= 0)
        {
            return { };
        }

        if (line.empty())
        {
            return { StyledLogLine { "", 0 } };
        }

        const int metadata_len = std::clamp(log_metadata_prefix_length(line), 0,
            static_cast<int>(line.size()));
        const std::string metadata = line.substr(0, static_cast<std::size_t>(metadata_len));
        const std::string message = line.substr(static_cast<std::size_t>(metadata_len));

        std::vector<std::string> tokens;
        tokens.reserve(16);
        std::string current_token;
        for (const char c : message)
        {
            if (c == ' ')
            {
                if (!current_token.empty())
                {
                    tokens.push_back(std::move(current_token));
                    current_token.clear();
                }
            }
            else
            {
                current_token.push_back(c);
            }
        }
        if (!current_token.empty())
        {
            tokens.push_back(std::move(current_token));
        }

        std::vector<StyledLogLine> wrapped;
        wrapped.reserve(std::max<std::size_t>(1, tokens.size()));

        std::size_t token_index = 0;
        std::string carry_token;
        auto ensure_token = [&]() {
            if (carry_token.empty() && token_index < tokens.size())
            {
                carry_token = tokens[token_index];
            }
        };

        auto consume_token_if_fully_used = [&]() {
            if (carry_token.empty() && token_index < tokens.size())
            {
                ++token_index;
            }
        };

        auto append_wrapped_line = [&](std::string line_text, int capacity,
                                       bool first_line) {
            bool first_word_in_line = true;

            while (token_index < tokens.size() || !carry_token.empty())
            {
                ensure_token();
                if (capacity <= 0 || carry_token.empty())
                {
                    break;
                }

                const int needed = (first_word_in_line ? 0 : 1) + static_cast<int>(carry_token.size());
                if (needed <= capacity)
                {
                    if (!first_word_in_line)
                    {
                        line_text.push_back(' ');
                        --capacity;
                    }
                    line_text += carry_token;
                    capacity -= static_cast<int>(carry_token.size());
                    carry_token.clear();
                    consume_token_if_fully_used();
                    first_word_in_line = false;
                    continue;
                }

                if (first_word_in_line)
                {
                    const int take = std::max(1, capacity);
                    line_text += carry_token.substr(0, static_cast<std::size_t>(take));
                    carry_token.erase(0, static_cast<std::size_t>(take));
                    capacity -= take;
                    first_word_in_line = false;
                    consume_token_if_fully_used();
                }
                break;
            }

            StyledLogLine out_line;
            out_line.text = std::move(line_text);
            out_line.metadata_prefix_chars = first_line
                ? std::min(metadata_len, static_cast<int>(out_line.text.size()))
                : 0;
            wrapped.push_back(std::move(out_line));
        };

        const int first_capacity = std::max(0, width - static_cast<int>(metadata.size()));
        append_wrapped_line(metadata, first_capacity, true);

        const int indent = std::min(metadata_len, std::max(0, width - 1));
        const std::string indent_text(static_cast<std::size_t>(indent), ' ');
        const int continuation_capacity = std::max(1, width - indent);

        while (token_index < tokens.size() || !carry_token.empty())
        {
            append_wrapped_line(indent_text, continuation_capacity, false);
        }

        return wrapped;
    }

    static std::vector<StyledLogLine>
    collect_visible_log_lines(const std::deque<std::string>& history, int width,
        int visible_rows)
    {
        if (visible_rows <= 0 || width <= 0)
        {
            return { };
        }

        std::vector<StyledLogLine> reversed;
        reversed.reserve(static_cast<std::size_t>(visible_rows));

        for (auto it = history.rbegin(); it != history.rend(); ++it)
        {
            auto wrapped = wrap_log_line_with_hanging_indent(*it, width);
            for (auto chunk_it = wrapped.rbegin(); chunk_it != wrapped.rend();
                ++chunk_it)
            {
                reversed.push_back(*chunk_it);
                if (static_cast<int>(reversed.size()) >= visible_rows)
                {
                    break;
                }
            }
            if (static_cast<int>(reversed.size()) >= visible_rows)
            {
                break;
            }
        }

        std::reverse(reversed.begin(), reversed.end());
        return reversed;
    }

    static void write_text(std::vector<std::string>& canvas, int x, int y,
        std::string_view text)
    {
        if (y < 0 || y >= static_cast<int>(canvas.size()))
        {
            return;
        }
        auto& row = canvas[static_cast<std::size_t>(y)];
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const int px = x + static_cast<int>(i);
            if (px < 0 || px >= static_cast<int>(row.size()))
            {
                continue;
            }
            row[static_cast<std::size_t>(px)] = text[i];
        }
    }

    static void draw_box(std::vector<std::string>& canvas, int x, int y, int w,
        int h, const std::string& title)
    {
        if (w < 2 || h < 2 || y < 0 || x < 0)
        {
            return;
        }

        write_text(canvas, x, y, "+" + std::string(std::max(0, w - 2), '-') + "+");
        for (int row = y + 1; row < y + h - 1; ++row)
        {
            write_text(canvas, x, row, "|");
            write_text(canvas, x + w - 1, row, "|");
        }
        write_text(canvas, x, y + h - 1,
            "+" + std::string(std::max(0, w - 2), '-') + "+");

        if (!title.empty() && w > 4)
        {
            const std::string decorated = "[" + title + "]";
            const int max_title = w - 4;
            write_text(canvas, x + 2, y,
                decorated.substr(0, static_cast<std::size_t>(max_title)));
        }
    }

    static void append_styled_char(std::string& out, CellStyle& active_style,
        CellStyle next_style, char ch)
    {
        if (active_style != next_style)
        {
            if (active_style != CellStyle::kDefault)
            {
                out += kAnsiReset;
            }
            if (next_style == CellStyle::kLogMeta)
            {
                out += kAnsiLogMeta;
            }
            else if (next_style == CellStyle::kRightOutput)
            {
                out += kAnsiRightPane;
            }
            else if (next_style == CellStyle::kRightInput)
            {
                out += kAnsiInputRow;
            }
            active_style = next_style;
        }
        out.push_back(ch);
    }

    void render_locked()
    {
        if (!enabled_)
        {
            return;
        }

        winsize ws { };
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0)
        {
            return;
        }

        const int cols = std::max(40, static_cast<int>(ws.ws_col));
        const int rows = std::max(10, static_cast<int>(ws.ws_row));
        std::vector<std::string> canvas(
            static_cast<std::size_t>(rows),
            std::string(static_cast<std::size_t>(cols), ' '));

        const int gap = 1;
        const int usable_cols = cols - gap;
        int left_w = std::max(18, (usable_cols * 3) / 5);
        int right_w = usable_cols - left_w;
        if (right_w < 18)
        {
            right_w = 18;
            left_w = usable_cols - right_w;
        }
        if (left_w < 18)
        {
            left_w = 18;
            right_w = usable_cols - left_w;
        }

        const int left_x = 0;
        const int right_x = left_w + gap;
        const int top_y = 0;

        draw_box(canvas, left_x, top_y, left_w, rows, "Raft/Server Logs");
        draw_box(canvas, right_x, top_y, right_w, rows, "REPL");

        const int left_inner_w = std::max(1, left_w - 2);
        const int right_inner_w = std::max(1, right_w - 2);
        const int inner_h = std::max(1, rows - 2);

        const auto left_lines = collect_visible_log_lines(left_history_, left_inner_w, inner_h);
        for (int i = 0; i < static_cast<int>(left_lines.size()); ++i)
        {
            write_text(canvas, left_x + 1, top_y + 1 + i,
                left_lines[static_cast<std::size_t>(i)].text);
        }

        const int right_output_rows = std::max(0, inner_h - 1);
        const auto right_lines = collect_visible_lines(right_history_, right_inner_w, right_output_rows);
        for (int i = 0; i < static_cast<int>(right_lines.size()); ++i)
        {
            write_text(canvas, right_x + 1, top_y + 1 + i,
                right_lines[static_cast<std::size_t>(i)]);
        }

        const std::string prompt = prompt_prefix_ + "> ";
        const std::string full_input = prompt + input_line_;
        const int full_input_len = static_cast<int>(full_input.size());
        const int cursor_in_full_input = std::min(
            full_input_len, static_cast<int>(prompt.size() + input_cursor_pos_));

        int visible_start = 0;
        if (full_input_len > right_inner_w)
        {
            visible_start = std::clamp(cursor_in_full_input - std::max(1, right_inner_w - 1), 0,
                full_input_len - right_inner_w);
        }

        const int visible_len = std::max(0, std::min(right_inner_w, full_input_len - visible_start));
        const std::string visible_input = full_input.substr(static_cast<std::size_t>(visible_start),
            static_cast<std::size_t>(visible_len));
        const int input_row = top_y + rows - 2;
        write_text(canvas, right_x + 1, input_row, visible_input);

        std::vector<std::string> styled_rows(static_cast<std::size_t>(rows));
        for (int row = 0; row < rows; ++row)
        {
            const std::string& full_row = canvas[static_cast<std::size_t>(row)];
            std::string styled_row;
            styled_row.reserve(static_cast<std::size_t>(cols * 2));
            CellStyle active_style = CellStyle::kDefault;

            for (int col = 0; col < cols; ++col)
            {
                const char ch = full_row[static_cast<std::size_t>(col)];

                const bool in_left_content = row >= top_y + 1 && row <= top_y + rows - 2 && col >= left_x + 1 && col <= left_x + left_w - 2;
                const bool in_right_output_content = row >= top_y + 1 && row <= top_y + rows - 3 && col >= right_x + 1 && col <= right_x + right_w - 2;
                const bool in_right_input_content = row == input_row && col >= right_x + 1 && col <= right_x + right_w - 2;

                int left_line_index = row - (top_y + 1);
                int left_col_offset = col - (left_x + 1);
                bool in_left_metadata = false;
                if (in_left_content && left_line_index >= 0 && left_line_index < static_cast<int>(left_lines.size()) && left_col_offset >= 0)
                {
                    in_left_metadata = left_col_offset < left_lines[static_cast<std::size_t>(left_line_index)]
                                                             .metadata_prefix_chars;
                }

                CellStyle next_style = CellStyle::kDefault;
                if (in_left_metadata && ch != ' ')
                {
                    next_style = CellStyle::kLogMeta;
                }
                else if (in_right_input_content && ch != ' ')
                {
                    next_style = CellStyle::kRightInput;
                }
                else if (in_right_output_content && ch != ' ')
                {
                    next_style = CellStyle::kRightOutput;
                }
                append_styled_char(styled_row, active_style, next_style, ch);
            }
            if (active_style != CellStyle::kDefault)
            {
                styled_row += kAnsiReset;
            }
            styled_rows[static_cast<std::size_t>(row)] = std::move(styled_row);
        }

        const bool size_changed = rows != previous_rows_count_ || cols != previous_cols_;
        std::cout << "\x1b[?25l";
        if (size_changed)
        {
            std::cout << "\x1b[2J";
            previous_rows_.clear();
        }

        for (int row = 0; row < rows; ++row)
        {
            const std::size_t row_index = static_cast<std::size_t>(row);
            const bool row_changed = row_index >= previous_rows_.size() || previous_rows_[row_index] != styled_rows[row_index];
            if (size_changed || row_changed)
            {
                std::cout << "\x1b[" << (row + 1) << ";1H" << styled_rows[row_index];
            }
        }

        const int cursor_visible = std::clamp(cursor_in_full_input - visible_start, 0, right_inner_w);
        const int cursor_col_zero = right_x + 1 + cursor_visible;
        const int cursor_row_one = input_row + 1;
        const int cursor_col_one = cursor_col_zero + 1;

        previous_rows_ = std::move(styled_rows);
        previous_rows_count_ = rows;
        previous_cols_ = cols;

        std::cout << "\x1b[" << cursor_row_one << ";" << cursor_col_one << "H"
                  << "\x1b[?25h" << std::flush;
    }

    const std::string prompt_prefix_;
    const bool enabled_;
    std::mutex mutex_;
    std::deque<std::string> left_history_;
    std::deque<std::string> right_history_;
    std::string input_line_;
    std::size_t input_cursor_pos_ = 0;
    std::vector<std::string> previous_rows_;
    int previous_rows_count_ = 0;
    int previous_cols_ = 0;
};

std::optional<std::string> read_repl_line(RaftTui& tui, std::string& buffer,
    bool raw_mode_enabled)
{
    static std::vector<std::string> command_history;
    static std::optional<std::size_t> history_index;
    static std::string history_stash;

    buffer.clear();
    std::size_t cursor_pos = 0;
    tui.set_input(buffer, cursor_pos);

    if (!raw_mode_enabled)
    {
        std::string line;
        if (!std::getline(std::cin, line))
        {
            return std::nullopt;
        }
        return line;
    }

    while (!g_should_stop.load())
    {
        pollfd pfd { };
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;

        const int poll_rc = ::poll(&pfd, 1, 100);
        if (poll_rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return std::nullopt;
        }
        if (poll_rc == 0 || (pfd.revents & POLLIN) == 0)
        {
            continue;
        }

        char ch = '\0';
        const ssize_t nread = ::read(STDIN_FILENO, &ch, 1);
        if (nread <= 0)
        {
            if (nread < 0 && errno == EINTR)
            {
                continue;
            }
            return std::nullopt;
        }

        if (ch == '\r' || ch == '\n')
        {
            const std::string line = buffer;
            if (!line.empty())
            {
                if (command_history.empty() || command_history.back() != line)
                {
                    command_history.push_back(line);
                    if (command_history.size() > kMaxCommandHistory)
                    {
                        command_history.erase(command_history.begin());
                    }
                }
            }
            history_index.reset();
            history_stash.clear();
            buffer.clear();
            cursor_pos = 0;
            tui.set_input(buffer, cursor_pos);
            return line;
        }

        if (ch == 3)
        {
            g_should_stop.store(true);
            return std::nullopt;
        }

        if (ch == 127 || ch == 8)
        {
            if (cursor_pos > 0 && !buffer.empty())
            {
                buffer.erase(cursor_pos - 1, 1);
                --cursor_pos;
                tui.set_input(buffer, cursor_pos);
            }
            continue;
        }

        if (ch == 27)
        {
            const std::string sequence = read_escape_sequence(STDIN_FILENO);
            if (sequence == "[A")
            {
                if (!command_history.empty())
                {
                    if (!history_index.has_value())
                    {
                        history_stash = buffer;
                        history_index = command_history.size() - 1;
                    }
                    else if (*history_index > 0)
                    {
                        --(*history_index);
                    }
                    buffer = command_history[*history_index];
                    cursor_pos = buffer.size();
                    tui.set_input(buffer, cursor_pos);
                }
            }
            else if (sequence == "[B")
            {
                if (history_index.has_value())
                {
                    if (*history_index + 1 < command_history.size())
                    {
                        ++(*history_index);
                        buffer = command_history[*history_index];
                    }
                    else
                    {
                        history_index.reset();
                        buffer = history_stash;
                        history_stash.clear();
                    }
                    cursor_pos = buffer.size();
                    tui.set_input(buffer, cursor_pos);
                }
            }
            else if (sequence == "[C")
            {
                if (cursor_pos < buffer.size())
                {
                    ++cursor_pos;
                    tui.set_input(buffer, cursor_pos);
                }
            }
            else if (sequence == "[D")
            {
                if (cursor_pos > 0)
                {
                    --cursor_pos;
                    tui.set_input(buffer, cursor_pos);
                }
            }
            else if (sequence == "[H" || sequence == "[1~" || sequence == "[7~" || sequence == "OH")
            {
                cursor_pos = 0;
                tui.set_input(buffer, cursor_pos);
            }
            else if (sequence == "[F" || sequence == "[4~" || sequence == "[8~" || sequence == "OF")
            {
                cursor_pos = buffer.size();
                tui.set_input(buffer, cursor_pos);
            }
            else if (sequence == "[3~")
            {
                if (cursor_pos < buffer.size())
                {
                    buffer.erase(cursor_pos, 1);
                    tui.set_input(buffer, cursor_pos);
                }
            }
            continue;
        }

        const unsigned char uc = static_cast<unsigned char>(ch);
        if (uc >= 32 && uc <= 126)
        {
            buffer.insert(buffer.begin() + static_cast<std::ptrdiff_t>(cursor_pos),
                ch);
            ++cursor_pos;
            tui.set_input(buffer, cursor_pos);
        }
    }

    return std::nullopt;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        print_usage(argv[0]);
        return 1;
    }

    const std::string node_id = argv[1];
    auto listen_port = parse_positive_int(argv[2]);
    if (!listen_port.has_value())
    {
        std::cerr << "Invalid listen port\n";
        print_usage(argv[0]);
        return 1;
    }

    const std::string peers_arg = (argc >= 4) ? argv[3] : "";
    auto peers = parse_peer_list(peers_arg, node_id);
    if (!peers.has_value())
    {
        std::cerr << "Invalid peer list format\n";
        print_usage(argv[0]);
        return 1;
    }

    RaftTimingConfig timing;
    if (argc >= 5)
    {
        auto value = parse_positive_int(argv[4]);
        if (!value.has_value())
        {
            std::cerr << "Invalid election_min_ms\n";
            return 1;
        }
        timing.election_timeout_min_ms = *value;
    }
    if (argc >= 6)
    {
        auto value = parse_positive_int(argv[5]);
        if (!value.has_value())
        {
            std::cerr << "Invalid election_max_ms\n";
            return 1;
        }
        timing.election_timeout_max_ms = *value;
    }
    if (argc >= 7)
    {
        auto value = parse_positive_int(argv[6]);
        if (!value.has_value())
        {
            std::cerr << "Invalid heartbeat_ms\n";
            return 1;
        }
        timing.heartbeat_interval_ms = *value;
    }
    if (argc >= 8)
    {
        auto value = parse_positive_int(argv[7]);
        if (!value.has_value())
        {
            std::cerr << "Invalid rpc_timeout_ms\n";
            return 1;
        }
        timing.rpc_timeout_ms = *value;
    }
    if (argc >= 9)
    {
        auto value = parse_positive_int(argv[8]);
        if (!value.has_value())
        {
            std::cerr << "Invalid workers\n";
            return 1;
        }
        timing.inbound_worker_threads = *value;
    }

    if (timing.election_timeout_min_ms > timing.election_timeout_max_ms)
    {
        std::swap(timing.election_timeout_min_ms, timing.election_timeout_max_ms);
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    RawTerminalGuard raw_guard;
    RaftTui tui(node_id);

    RaftNode node(node_id, *listen_port, *peers, timing);
    node.set_log_sink([&tui](std::string line) { tui.append_left(line); });

    if (!node.start())
    {
        tui.append_right("(error) failed to start raft node");
        return 1;
    }

    int repl_fd = connect_to_server("127.0.0.1", *listen_port);
    if (repl_fd < 0)
    {
        tui.append_right("(error) failed to initialize node REPL connection");
        node.stop();
        return 1;
    }

    tui.append_right("Node " + node_id + " REPL is ready. Type QUIT to exit.");

    std::uint64_t request_id = 1;
    std::string input_buffer;

    while (!g_should_stop.load())
    {
        auto maybe_line = read_repl_line(tui, input_buffer, raw_guard.enabled());
        if (!maybe_line.has_value())
        {
            break;
        }

        const std::string line = *maybe_line;
        if (line.empty())
        {
            continue;
        }

        tui.append_right(node_id + "> " + line);

        if (to_upper(line) == "QUIT" || to_upper(line) == "EXIT")
        {
            break;
        }

        zest::Envelope outbound;
        outbound.set_request_id(request_id);
        outbound.set_from("repl-" + node_id);
        outbound.set_to(node_id);

        auto* client_cmd = outbound.mutable_client_cmd();
        client_cmd->set_client_id("repl-" + node_id);
        client_cmd->set_seq_num(request_id);
        client_cmd->set_command(line);

        if (!send_envelope(repl_fd, outbound))
        {
            tui.append_right("(error) failed to send request");
            break;
        }

        zest::Envelope inbound;
        const IoStatus status = recv_envelope(repl_fd, inbound);
        if (status != IoStatus::kOk)
        {
            tui.append_right("(error) failed to read response");
            break;
        }
        if (!inbound.has_client_resp())
        {
            tui.append_right("(error) invalid response from node");
            break;
        }

        tui.append_right(format_client_response(inbound.client_resp()));
        ++request_id;
    }

    ::close(repl_fd);
    node.stop();
    google::protobuf::ShutdownProtobufLibrary();
    return 0;
}
