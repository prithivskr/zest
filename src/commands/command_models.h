#pragma once

#include "kv/store_value.h"

#include <string>
#include <variant>
#include <vector>

enum class CommandType { Unknown, Set, Get, Del, Clear, Incr, IncrBy };

enum class ArgumentType { StringObject };

struct ArgumentSpec {
  std::string name;
  ArgumentType type = ArgumentType::StringObject;
  bool optional = false;
  bool variadic = false;
};

struct CommandSpec {
  std::string name;
  CommandType type = CommandType::Unknown;
  std::vector<ArgumentSpec> arguments;
  bool mutating = false;
};

struct CommandArgument {
  using Value = StoreValue;

  std::string name;
  Value value;
};

struct Command {
  std::string name;
  CommandType type = CommandType::Unknown;
  std::vector<CommandArgument> arguments;
  bool mutating = false;
};
