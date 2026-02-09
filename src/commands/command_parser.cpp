#include "command_parser.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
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

std::optional<ParsedArgument::Value> parse_value(std::string_view token,
                                                 const ArgumentSpec &spec,
                                                 std::string &error) {
  if (spec.type == ArgumentType::String) {
    return std::string(token);
  }

  if (spec.type == ArgumentType::Integer) {
    int value = 0;
    auto [ptr, ec] =
        std::from_chars(token.data(), token.data() + token.size(), value);
    if (ec != std::errc() || ptr != token.data() + token.size()) {
      error = "argument '" + spec.name + "' must be an integer";
      return std::nullopt;
    }
    return value;
  }

  std::string numeric(token);
  char *end = nullptr;
  errno = 0;
  const double parsed = std::strtod(numeric.c_str(), &end);
  if (errno != 0 || end != numeric.c_str() + numeric.size()) {
    error = "argument '" + spec.name + "' must be a double";
    return std::nullopt;
  }
  return parsed;
}

std::optional<ParsedCommand>
build_parsed_command(const CommandSpec &spec,
                     const std::vector<std::string> &tokens,
                     std::string &error) {
  ParsedCommand command;
  command.name = spec.name;
  command.mutating = spec.mutating;

  std::size_t token_index = 1;
  std::size_t arg_spec_index = 0;
  bool variadic_consumed = false;

  while (arg_spec_index < spec.arguments.size()) {
    const auto &arg = spec.arguments[arg_spec_index];

    if (arg.variadic) {
      variadic_consumed = true;
      if (token_index >= tokens.size()) {
        if (arg.optional) {
          break;
        }

        error = "missing required variadic argument '" + arg.name + "'";
        return std::nullopt;
      }

      while (token_index < tokens.size()) {
        auto parsed = parse_value(tokens[token_index], arg, error);
        if (!parsed) {
          return std::nullopt;
        }
        command.arguments.push_back({arg.name, std::move(*parsed)});
        ++token_index;
      }
      break;
    }

    if (token_index >= tokens.size()) {
      if (!arg.optional) {
        error = "missing required argument '" + arg.name + "'";
        return std::nullopt;
      }
      ++arg_spec_index;
      continue;
    }

    auto parsed = parse_value(tokens[token_index], arg, error);
    if (!parsed) {
      return std::nullopt;
    }
    command.arguments.push_back({arg.name, std::move(*parsed)});

    ++token_index;
    ++arg_spec_index;
  }

  if (token_index < tokens.size()) {
    error = variadic_consumed
                ? "unexpected parser state"
                : "too many arguments for command '" + spec.name + "'";
    return std::nullopt;
  }

  return command;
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

ParseResult CommandParser::parse(std::string_view input) const {
  std::string error;
  auto tokens = tokenize_inline(input, error);

  if (!tokens) {
    return ParseError{error};
  }

  if (tokens->empty()) {
    return ParseError{"empty command"};
  }

  const std::string command_name = to_upper((*tokens)[0]);
  const CommandSpec *spec = registry_.query_spec(command_name);
  if (!spec) {
    return ParseError{"unknown command '" + command_name + "'"};
  }

  auto command = build_parsed_command(*spec, *tokens, error);
  if (!command) {
    return ParseError{error};
  }

  return *command;
}
