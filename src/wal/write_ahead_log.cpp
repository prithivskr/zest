#include "write_ahead_log.h"

#include "commands/command_parser.h"
#include "kv/store.h"

#include <cstddef>
#include <fstream>
#include <ios>
#include <system_error>
#include <utility>
#include <variant>

WriteAheadLog::WriteAheadLog(std::filesystem::path file_path,
                             std::ofstream stream)
    : file_path_(std::move(file_path)), stream_(std::move(stream)) {}

std::optional<WriteAheadLog>
WriteAheadLog::create(std::filesystem::path directory, std::string &error) {
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  if (ec) {
    error = "failed to create wal directory '" + directory.string() +
            "': " + ec.message();
    return std::nullopt;
  }

  auto file_path = std::move(directory) / "commands.wal";
  std::ofstream stream(file_path, std::ios::out | std::ios::app);
  if (!stream.is_open()) {
    error = "failed to open wal file '" + file_path.string() + "'";
    return std::nullopt;
  }

  return WriteAheadLog(std::move(file_path), std::move(stream));
}

bool WriteAheadLog::append(std::string_view command_line, std::string &error) {
  stream_ << command_line << '\n';
  stream_.flush();

  if (!stream_) {
    error = "failed to append to wal file '" + file_path_.string() + "'";
    return false;
  }

  return true;
}

const std::filesystem::path &WriteAheadLog::file_path() const {
  return file_path_;
}

bool replay_wal_file(const std::filesystem::path &file_path,
                     const CommandParser &parser, Store &store,
                     std::string &error) {
  std::ifstream in(file_path);
  if (!in.is_open()) {
    error = "failed to open replay wal file '" + file_path.string() + "'";
    return false;
  }

  std::string line;
  std::size_t line_number = 0;
  while (std::getline(in, line)) {
    ++line_number;
    if (line.empty()) {
      continue;
    }

    auto parsed = parser.parse(line);
    if (std::holds_alternative<ParseError>(parsed)) {
      const auto &parse_error = std::get<ParseError>(parsed);
      error = "replay parse error at line " + std::to_string(line_number) +
              ": " + parse_error.message;
      return false;
    }

    const auto &command = std::get<ParsedCommand>(parsed);
    if (command.type == CommandType::Replay) {
      error = "replay does not allow nested REPLAY commands (line " +
              std::to_string(line_number) + ")";
      return false;
    }

    if (!command.mutating) {
      error = "replay rejected non-mutating command at line " +
              std::to_string(line_number);
      return false;
    }

    store.execute(command);
  }

  if (!in.eof() && in.fail()) {
    error = "failed while reading replay wal file '" + file_path.string() + "'";
    return false;
  }

  return true;
}
