#pragma once

#include "kv/store_value.h"

#include <string>
#include <string_view>
#include <variant>
#include <vector>

enum class CommandType {
  Unknown,
  Set,
  Get,
  Del,
  Clear,
  Incr,
  IncrBy,
  Replay,
  LPush,
  RPush,
  LPop,
  RPop,
  LLen,
  LIndex,
  LRange,
  LSet,
  LRem,
  LTrim
};

enum class ArgumentType { StringObject, Identifier };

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

struct IdentifierObject {
  std::string value;

  static IdentifierObject from(std::string_view s) { return {std::string(s)}; }

  std::string to_string() const { return value; }
};

struct CommandArgument {
  using Value = std::variant<StringObject, IdentifierObject>;

  std::string name;
  Value value;
};

struct Command {
  std::string name;
  CommandType type = CommandType::Unknown;
  std::vector<CommandArgument> arguments;
  bool mutating = false;
};
