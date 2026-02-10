#include "write_ahead_log.h"

#include <fstream>
#include <ios>
#include <system_error>
#include <utility>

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
