#include "command_catalog.h"

#include "command_parser.h"

const std::vector<CommandSpec> command_specs = {
    {"SET",
     CommandType::Set,
     {{"key", ArgumentType::StringObject},
      {"value", ArgumentType::StringObject}},
     true},
    {"GET",
     CommandType::Get,
     {{"key", ArgumentType::StringObject}},
     false},
    {"DEL",
     CommandType::Del,
     {{"key", ArgumentType::StringObject}},
     true},
    {"CLEAR",
     CommandType::Clear,
     {},
     true},
    {"INCR",
     CommandType::Incr,
     {{"key", ArgumentType::StringObject}},
     true},
    {"INCRBY",
     CommandType::IncrBy,
     {{"key", ArgumentType::StringObject},
      {"delta", ArgumentType::StringObject}},
     true},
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
