#include <catch2/catch_test_macros.hpp>

#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "wal/write_ahead_log.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

namespace {
std::filesystem::path unique_temp_path() {
  const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("zest_wal_test_" + std::to_string(ts));
}

std::vector<std::string> read_lines(const std::filesystem::path &path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }
  return lines;
}
} // namespace

TEST_CASE("WriteAheadLog creates a dedicated directory and appends commands") {
  const auto wal_dir = unique_temp_path();
  std::string error;

  auto wal = WriteAheadLog::create(wal_dir, error);
  REQUIRE(wal.has_value());
  REQUIRE(std::filesystem::is_directory(wal_dir));
  REQUIRE(wal->append("SET k \"1\"", error));
  REQUIRE(wal->append("DEL k", error));

  const auto lines = read_lines(wal->file_path());
  REQUIRE(lines == std::vector<std::string>{"SET k \"1\"", "DEL k"});

  std::error_code ec;
  std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("WAL can record only mutating commands") {
  const auto wal_dir = unique_temp_path();
  std::string error;
  auto wal = WriteAheadLog::create(wal_dir, error);
  REQUIRE(wal.has_value());

  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  const std::vector<std::string> inputs = {"SET z \"001\"", "GET z", "INCR z",
                                           "DEL z", "CLEAR"};
  for (const auto &line : inputs) {
    auto parse_result = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parse_result));
    const auto &cmd = std::get<ParsedCommand>(parse_result);
    if (cmd.mutating) {
      REQUIRE(wal->append(line, error));
    }
  }

  const auto lines = read_lines(wal->file_path());
  REQUIRE(lines == std::vector<std::string>{"SET z \"001\"", "INCR z", "DEL z",
                                             "CLEAR"});

  std::error_code ec;
  std::filesystem::remove_all(wal_dir, ec);
}
