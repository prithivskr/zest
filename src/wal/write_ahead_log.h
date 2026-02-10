#pragma once

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

class CommandParser;
class Store;

class WriteAheadLog {
public:
  static std::optional<WriteAheadLog> create(std::filesystem::path directory,
                                             std::string &error);

  bool append(std::string_view command_line, std::string &error);

  const std::filesystem::path &file_path() const;

private:
  WriteAheadLog(std::filesystem::path file_path, std::ofstream stream);

  std::filesystem::path file_path_;
  std::ofstream stream_;
};

bool replay_wal_file(const std::filesystem::path &file_path,
                     const CommandParser &parser, Store &store,
                     std::string &error);
