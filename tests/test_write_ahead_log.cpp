#include <catch2/catch_test_macros.hpp>

#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "kv/store.h"
#include "wal/write_ahead_log.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

namespace
{
std::filesystem::path unique_temp_path()
{
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() / ("zest_wal_test_" + std::to_string(ts));
}

std::vector<std::string> read_lines(const std::filesystem::path& path)
{
    std::vector<std::string> lines;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line))
    {
        lines.push_back(line);
    }
    return lines;
}

void write_lines(const std::filesystem::path& path,
    const std::vector<std::string>& lines)
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    for (const auto& line : lines)
    {
        out << line << '\n';
    }
}
} // namespace

TEST_CASE("WriteAheadLog creates a dedicated directory and appends commands")
{
    const auto wal_dir = unique_temp_path();
    std::string error;

    auto wal = WriteAheadLog::create(wal_dir, error);
    REQUIRE(wal.has_value());
    REQUIRE(std::filesystem::is_directory(wal_dir));
    REQUIRE(wal->append("SET k \"1\"", error));
    REQUIRE(wal->append("DEL k", error));

    const auto lines = read_lines(wal->file_path());
    REQUIRE(lines == std::vector<std::string> { "SET k \"1\"", "DEL k" });

    std::error_code ec;
    std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("WAL can record only mutating commands")
{
    const auto wal_dir = unique_temp_path();
    std::string error;
    auto wal = WriteAheadLog::create(wal_dir, error);
    REQUIRE(wal.has_value());

    CommandRegistry registry;
    REQUIRE(register_builtin_commands(registry));
    CommandParser parser(registry);

    const std::vector<std::string> inputs = {
        "SET z \"001\"", "GET z", "GET z |> zcopy", "INCR z", "DEL z", "CLEAR"
    };
    for (const auto& line : inputs)
    {
        auto parse_result = parser.parse(line);
        REQUIRE(std::holds_alternative<ParsedCommand>(parse_result));
        const auto& cmd = std::get<ParsedCommand>(parse_result);
        if (cmd.mutating)
        {
            REQUIRE(wal->append(line, error));
        }
    }

    const auto lines = read_lines(wal->file_path());
    REQUIRE(lines == std::vector<std::string> { "SET z \"001\"", "GET z |> zcopy", "INCR z", "DEL z", "CLEAR" });

    std::error_code ec;
    std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("REPLAY loads mutating commands from a wal file")
{
    const auto wal_dir = unique_temp_path();
    std::error_code ec;
    std::filesystem::create_directories(wal_dir, ec);
    REQUIRE_FALSE(ec);

    const auto wal_file = wal_dir / "replay.wal";
    write_lines(wal_file, { "SET z \"001\"", "INCR z", "SET a \"hello\"" });

    CommandRegistry registry;
    REQUIRE(register_builtin_commands(registry));
    CommandParser parser(registry);
    Store store;
    std::string error;

    REQUIRE(replay_wal_file(wal_file, parser, store, error));
    REQUIRE(std::get<StringObject>(*store.query_get("z")).to_string() == "2");
    REQUIRE(std::get<StringObject>(*store.query_get("a")).to_string() == "hello");

    std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("REPLAY applies pipe storage commands from wal")
{
    const auto wal_dir = unique_temp_path();
    std::error_code ec;
    std::filesystem::create_directories(wal_dir, ec);
    REQUIRE_FALSE(ec);

    const auto wal_file = wal_dir / "pipe_replay.wal";
    write_lines(wal_file, { "SET z \"001\"", "GET z |> snapshot" });

    CommandRegistry registry;
    REQUIRE(register_builtin_commands(registry));
    CommandParser parser(registry);
    Store store;
    std::string error;

    REQUIRE(replay_wal_file(wal_file, parser, store, error));
    REQUIRE(std::get<StringObject>(*store.query_get("snapshot")).to_string() == "001");

    std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("REPLAY stops at non-mutating commands in wal file")
{
    const auto wal_dir = unique_temp_path();
    std::error_code ec;
    std::filesystem::create_directories(wal_dir, ec);
    REQUIRE_FALSE(ec);

    const auto wal_file = wal_dir / "invalid.wal";
    write_lines(wal_file, { "SET z \"1\"", "GET z", "SET z \"2\"" });

    CommandRegistry registry;
    REQUIRE(register_builtin_commands(registry));
    CommandParser parser(registry);
    Store store;
    std::string error;

    REQUIRE(replay_wal_file(wal_file, parser, store, error));
    REQUIRE(error.find("non-mutating command") != std::string::npos);
    REQUIRE(std::get<StringObject>(*store.query_get("z")).to_string() == "1");

    std::filesystem::remove_all(wal_dir, ec);
}

TEST_CASE("REPLAY stops at malformed lines and keeps prefix")
{
    const auto wal_dir = unique_temp_path();
    std::error_code ec;
    std::filesystem::create_directories(wal_dir, ec);
    REQUIRE_FALSE(ec);

    const auto wal_file = wal_dir / "malformed.wal";
    write_lines(wal_file, { "SET a \"1\"", "SET b \"unterminated", "SET c \"1\"" });

    CommandRegistry registry;
    REQUIRE(register_builtin_commands(registry));
    CommandParser parser(registry);
    Store store;
    std::string error;

    REQUIRE(replay_wal_file(wal_file, parser, store, error));
    REQUIRE(error.find("malformed line 2") != std::string::npos);
    REQUIRE(store.query_get("a").has_value());
    REQUIRE_FALSE(store.query_get("b").has_value());
    REQUIRE_FALSE(store.query_get("c").has_value());

    std::filesystem::remove_all(wal_dir, ec);
}
