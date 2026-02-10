#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "kv/store.h"
#include "wal/write_ahead_log.h"

#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

std::string quote_string(std::string_view s) {
  std::ostringstream out;
  out << std::quoted(std::string(s));
  return out.str();
}

std::optional<std::string> render_value(const StoreValue &value, bool quote) {
  if (const auto *str_obj = std::get_if<StringObject>(&value)) {
    const auto text = str_obj->to_string();
    return quote ? quote_string(text) : text;
  }
  return std::nullopt;
}

int main() {
  CommandRegistry registry;
  if (!register_builtin_commands(registry)) {
    std::cerr << "Failed to register commands\n";
    return 1;
  }

  std::string wal_error;
  auto wal = WriteAheadLog::create("wal", wal_error);
  if (!wal) {
    std::cerr << "Failed to initialize write-ahead log: " << wal_error << "\n";
    return 1;
  }

  CommandParser parser(registry);
  Store store;

  std::string line;
  while (true) {
    std::cout << "> " << std::flush;
    if (!std::getline(std::cin, line)) {
      break;
    }

    if (line == "QUIT" || line == "EXIT") {
      break;
    }

    if (line.empty()) {
      continue;
    }

    auto result = parser.parse(line);
    if (std::holds_alternative<ParseError>(result)) {
      std::cout << "(error) " << std::get<ParseError>(result).message << "\n";
      continue;
    }

    const auto &cmd = std::get<ParsedCommand>(result);

    if (cmd.mutating) {
      if (!wal->append(line, wal_error)) {
        std::cout << "(error) " << wal_error << "\n";
        continue;
      }
    }

    auto exec_result = store.execute(cmd);

    switch (cmd.type) {
    case CommandType::Set:
    case CommandType::Del:
    case CommandType::Clear:
    case CommandType::Replay:
      std::cout << "OK\n";
      break;
    case CommandType::Get:
    case CommandType::Incr:
    case CommandType::IncrBy: {
      if (!exec_result) {
        std::cout << "(nil)\n";
        break;
      }
      const bool quote = cmd.type == CommandType::Get;
      auto rendered = render_value(*exec_result, quote);
      if (rendered) {
        std::cout << *rendered << "\n";
      } else {
        std::cout << "(unsupported type)\n";
      }
      break;
    }
    case CommandType::Unknown:
      std::cout << "(error) unsupported command\n";
      break;
    }
  }

  return 0;
}
