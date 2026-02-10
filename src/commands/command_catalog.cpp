#include "command_catalog.h"

#include "command_parser.h"

const std::vector<CommandSpec> command_specs = {
    {"SET",
     CommandType::Set,
     {{"key", ArgumentType::Identifier}, {"value", ArgumentType::StringObject}},
     true},
    {"GET", CommandType::Get, {{"key", ArgumentType::Identifier}}, false},
    {"DEL", CommandType::Del, {{"key", ArgumentType::Identifier}}, true},
    {"CLEAR", CommandType::Clear, {}, true},
    {"INCR", CommandType::Incr, {{"key", ArgumentType::Identifier}}, true},
    {"INCRBY",
     CommandType::IncrBy,
     {{"key", ArgumentType::Identifier}, {"delta", ArgumentType::StringObject}},
     true},
    {"LPUSH",
     CommandType::LPush,
     {{"key", ArgumentType::Identifier},
      {"value", ArgumentType::StringObject, false, true}},
     true},
    {"RPUSH",
     CommandType::RPush,
     {{"key", ArgumentType::Identifier},
      {"value", ArgumentType::StringObject, false, true}},
     true},
    {"LPOP", CommandType::LPop, {{"key", ArgumentType::Identifier}}, true},
    {"RPOP", CommandType::RPop, {{"key", ArgumentType::Identifier}}, true},
    {"LLEN", CommandType::LLen, {{"key", ArgumentType::Identifier}}, false},
    {"LINDEX",
     CommandType::LIndex,
     {{"key", ArgumentType::Identifier}, {"index", ArgumentType::StringObject}},
     false},
    {"LRANGE",
     CommandType::LRange,
     {{"key", ArgumentType::Identifier},
      {"start", ArgumentType::StringObject},
      {"stop", ArgumentType::StringObject}},
     false},
    {"LSET",
     CommandType::LSet,
     {{"key", ArgumentType::Identifier},
      {"index", ArgumentType::StringObject},
      {"value", ArgumentType::StringObject}},
     true},
    {"LREM",
     CommandType::LRem,
     {{"key", ArgumentType::Identifier},
      {"count", ArgumentType::StringObject},
      {"value", ArgumentType::StringObject}},
     true},
    {"LTRIM",
     CommandType::LTrim,
     {{"key", ArgumentType::Identifier},
      {"start", ArgumentType::StringObject},
      {"stop", ArgumentType::StringObject}},
     true},
    {"REPLAY",
     CommandType::Replay,
     {{"path", ArgumentType::StringObject}},
     false},
};

const std::vector<CommandSpec> &builtin_command_specs() {
  return command_specs;
}

bool register_builtin_commands(CommandRegistry &registry) {
  for (const auto &spec : command_specs) {
    if (!registry.define(spec)) {
      return false;
    }
  }

  return true;
}
