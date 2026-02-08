#include "command_parser.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

std::string to_upper(std::string_view input) {
  std::string out(input);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::toupper(c));
  });
  return out;
}

std::optional<std::vector<std::string>> tokenize_inline(std::string_view input,
                                                        std::string &error) {
  std::vector<std::string> tokens;
  std::string current;
  bool in_quotes = false;
  char quote_char = '\0';

  auto flush = [&]() {
    if (!current.empty()) {
      tokens.push_back(current);
      current.clear();
    }
  };

  for (std::size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];

    if (in_quotes) {
      if (c == '\\') {
        if (i + 1 >= input.size()) {
          error = "dangling escape in quoted string";
          return std::nullopt;
        }
        current.push_back(input[++i]);
        continue;
      }

      if (c == quote_char) {
        in_quotes = false;
        quote_char = '\0';
        continue;
      }

      current.push_back(c);
      continue;
    }

    if (std::isspace(static_cast<unsigned char>(c))) {
      flush();
      continue;
    }

    if (c == '"' || c == '\'') {
      in_quotes = true;
      quote_char = c;
      continue;
    }

    if (c == '\\') {
      if (i + 1 >= input.size()) {
        error = "dangling escape";
        return std::nullopt;
      }
      current.push_back(input[++i]);
      continue;
    }

    current.push_back(c);
  }

  if (in_quotes) {
    error = "unterminated quoted string";
    return std::nullopt;
  }

  flush();
  return tokens;
}

bool CommandRegistry::define(CommandSpec spec) {
  if (spec.name.empty()) {
    return false;
  }

  bool saw_variadic = false;
  for (std::size_t i = 0; i < spec.arguments.size(); ++i) {
    const auto &arg = spec.arguments[i];
    if (arg.name.empty()) {
      return false;
    }

    if (arg.variadic) {
      if (saw_variadic || i + 1 != spec.arguments.size()) {
        return false;
      }
      saw_variadic = true;
    }
  }

  const std::string normalized_name = to_upper(spec.name);
  spec.name = normalized_name;

  auto [_, inserted] = commands_.emplace(normalized_name, std::move(spec));
  return inserted;
}

const CommandSpec *
CommandRegistry::query_spec(std::string_view command_name) const {
  const auto it = commands_.find(to_upper(command_name));
  if (it == commands_.end()) {
    return nullptr;
  }

  return &it->second;
}
