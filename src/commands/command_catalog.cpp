#include "command_catalog.h"

#include "command_parser.h"

const std::vector<CommandSpec> command_specs = {};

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
