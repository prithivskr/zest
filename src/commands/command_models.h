#pragma once

#include <string>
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

struct CommandArgument {
  using Value = std::variant<std::string, int, double>;

  std::string name;
  Value value;
};

struct Command {
  std::string name;
  std::vector<CommandArgument> arguments;
  bool mutating = false;
};
