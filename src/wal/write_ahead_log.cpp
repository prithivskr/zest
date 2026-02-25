#include "write_ahead_log.h"

#include "commands/command_parser.h"
#include "kv/store.h"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <variant>

bool write_all(int fd, std::string_view buffer, std::string& error,
    const std::filesystem::path& path)
{
    std::size_t written = 0;
    while (written < buffer.size())
    {
        const ssize_t bytes = ::write(fd, buffer.data() + written, buffer.size() - written);
        if (bytes < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            error = "failed writing wal file '" + path.string() + "': " + std::strerror(errno);
            return false;
        }
        written += static_cast<std::size_t>(bytes);
    }

    return true;
}

WriteAheadLog::WriteAheadLog(std::filesystem::path file_path, int fd)
    : file_path_(std::move(file_path))
    , fd_(fd)
{ }

WriteAheadLog::WriteAheadLog(WriteAheadLog&& other) noexcept
    : file_path_(std::move(other.file_path_))
    , fd_(other.fd_)
{
    other.fd_ = -1;
}

WriteAheadLog& WriteAheadLog::operator=(WriteAheadLog&& other) noexcept
{
    if (this == &other)
    {
        return *this;
    }

    if (fd_ >= 0)
    {
        ::close(fd_);
    }
    file_path_ = std::move(other.file_path_);
    fd_ = other.fd_;
    other.fd_ = -1;
    return *this;
}

WriteAheadLog::~WriteAheadLog()
{
    if (fd_ >= 0)
    {
        ::close(fd_);
    }
}

std::optional<WriteAheadLog>
WriteAheadLog::create(std::filesystem::path directory, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec)
    {
        error = "failed to create wal directory '" + directory.string() + "': " + ec.message();
        return std::nullopt;
    }

    auto file_path = std::move(directory) / "commands.wal";
    const int fd = ::open(file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0)
    {
        error = "failed to open wal file '" + file_path.string() + "': " + std::strerror(errno);
        return std::nullopt;
    }

    return WriteAheadLog(std::move(file_path), fd);
}

bool WriteAheadLog::append(std::string_view command_line, std::string& error)
{
    if (!write_all(fd_, command_line, error, file_path_))
    {
        return false;
    }
    if (!write_all(fd_, "\n", error, file_path_))
    {
        return false;
    }
    if (::fsync(fd_) != 0)
    {
        error = "failed syncing wal file '" + file_path_.string() + "': " + std::strerror(errno);
        return false;
    }

    return true;
}

const std::filesystem::path& WriteAheadLog::file_path() const
{
    return file_path_;
}

bool replay_wal_file(const std::filesystem::path& file_path,
    const CommandParser& parser, Store& store,
    std::string& error)
{
    error.clear();
    std::ifstream in(file_path);
    if (!in.is_open())
    {
        error = "failed to open replay wal file '" + file_path.string() + "'";
        return false;
    }

    std::string line;
    std::size_t line_number = 0;
    while (std::getline(in, line))
    {
        ++line_number;
        if (line.empty())
        {
            continue;
        }

        auto parsed = parser.parse(line);
        if (std::holds_alternative<ParseError>(parsed))
        {
            const auto& parse_error = std::get<ParseError>(parsed);
            error = "replay stopped at malformed line " + std::to_string(line_number) + ": " + parse_error.message;
            break;
        }

        const auto& command = std::get<ParsedCommand>(parsed);
        if (command.type == CommandType::Replay)
        {
            error = "replay stopped at malformed line " + std::to_string(line_number) + ": nested REPLAY is not allowed";
            break;
        }

        if (!command.mutating)
        {
            error = "replay stopped at malformed line " + std::to_string(line_number) + ": non-mutating command in WAL";
            break;
        }

        auto replay_result = store.execute(command);
        if (command.pipe_store_key.has_value() && replay_result.has_value())
        {
            store.apply_set(*command.pipe_store_key, *replay_result);
        }
    }

    if (!in.eof() && in.fail())
    {
        error = "failed while reading replay wal file '" + file_path.string() + "'";
        return false;
    }

    return true;
}
