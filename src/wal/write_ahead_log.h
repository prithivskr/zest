#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

class CommandParser;
class Store;

class WriteAheadLog {
public:
  static std::optional<WriteAheadLog> create(std::filesystem::path directory,
                                             std::string &error);

  WriteAheadLog(const WriteAheadLog &) = delete;
  WriteAheadLog &operator=(const WriteAheadLog &) = delete;
  WriteAheadLog(WriteAheadLog &&other) noexcept;
  WriteAheadLog &operator=(WriteAheadLog &&other) noexcept;
  ~WriteAheadLog();

  bool append(std::string_view command_line, std::string &error);

  const std::filesystem::path &file_path() const;

private:
  WriteAheadLog(std::filesystem::path file_path, int fd);

  std::filesystem::path file_path_;
  int fd_ = -1;
};

bool replay_wal_file(const std::filesystem::path &file_path,
                     const CommandParser &parser, Store &store,
                     std::string &error);
