#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "kv/store.h"

#include <iostream>
#include <optional>
#include <string>

std::optional<std::string> render_value(const StoreValue &value) {
  if (const auto *str_obj = std::get_if<StringObject>(&value)) {
    return str_obj->to_string();
  }
  return std::nullopt;
}

int main() {
  CommandRegistry registry;
  if (!register_builtin_commands(registry)) {
    std::cerr << "Failed to register commands\n";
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
    auto exec_result = store.execute(cmd);

    switch (cmd.type) {
    case CommandType::Set:
    case CommandType::Del:
    case CommandType::Clear:
      std::cout << "OK\n";
      break;
    case CommandType::Get:
    case CommandType::Incr:
    case CommandType::IncrBy: {
      if (!exec_result) {
        std::cout << "(nil)\n";
        break;
      }
      auto rendered = render_value(*exec_result);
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
