#pragma once

#include "common/transparent_string.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

enum class ArgumentType { String, Integer, Double };

struct ArgumentSpec {
  std::string name;
  ArgumentType type = ArgumentType::String;
  bool optional = false;
  bool variadic = false;
};

struct CommandSpec {
  std::string name;
  std::vector<ArgumentSpec> arguments;
  bool mutating = false;
};

class CommandRegistry {
public:
  bool define(CommandSpec spec);
  const CommandSpec *query_spec(std::string_view command_name) const;

private:
  std::unordered_map<std::string, CommandSpec, zest::TransparentStringHash,
                     zest::TransparentStringEqual>
      commands_;
};

struct ParsedArgument {
  using Value = std::variant<std::string, int, double>;

  std::string name;
  Value value;
};

struct ParsedCommand {
  std::string name;
  std::vector<ParsedArgument> arguments;
  bool mutating = false;
};

struct ParseError {
  std::string message;
};

using ParseResult = std::variant<ParsedCommand, ParseError>;

class CommandParser {
public:
  explicit CommandParser(const CommandRegistry &registry)
      : registry_(registry) {}

  ParseResult parse(std::string_view input) const;

private:
  const CommandRegistry &registry_;
};
