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
  if (const auto *list_obj = std::get_if<ListObject>(&value)) {
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < list_obj->values.size(); ++i) {
      if (i > 0) {
        out << ", ";
      }
      out << quote_string(list_obj->values[i].to_string());
    }
    out << "]";
    return out.str();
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
  std::string replay_warning;
  if (!replay_wal_file(wal->file_path(), parser, store, replay_warning)) {
    std::cerr << "Failed to recover from write-ahead log: " << replay_warning
              << "\n";
    return 1;
  }
  if (!replay_warning.empty()) {
    std::cerr << "WAL recovery warning: " << replay_warning << "\n";
  }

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

    if (cmd.type == CommandType::Replay) {
      const auto *path_obj = std::get_if<StringObject>(&cmd.arguments[0].value);
      if (!path_obj) {
        std::cout << "(error) invalid replay path\n";
        continue;
      }

      std::string replay_error;
      if (!replay_wal_file(path_obj->to_string(), parser, store,
                           replay_error)) {
        std::cout << "(error) " << replay_error << "\n";
        continue;
      }
      if (!replay_error.empty()) {
        std::cout << "(warning) " << replay_error << "\n";
      }

      std::cout << "OK\n";
      continue;
    }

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
    case CommandType::LTrim:
    case CommandType::Replay:
      std::cout << "OK\n";
      break;
    case CommandType::LSet:
      if (exec_result) {
        std::cout << "OK\n";
      } else {
        std::cout << "(error) index out of range\n";
      }
      break;
    case CommandType::Get:
    case CommandType::Incr:
    case CommandType::IncrBy:
    case CommandType::LPush:
    case CommandType::RPush:
    case CommandType::LPop:
    case CommandType::RPop:
    case CommandType::LLen:
    case CommandType::LIndex:
    case CommandType::LRange:
    case CommandType::LRem: {
      if (!exec_result) {
        std::cout << "(nil)\n";
        break;
      }
      const bool quote =
          cmd.type == CommandType::Get || cmd.type == CommandType::LPop ||
          cmd.type == CommandType::RPop || cmd.type == CommandType::LIndex;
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
