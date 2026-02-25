#pragma once

#include "commands/command_models.h"

#include <vector>

class CommandRegistry;

const std::vector<CommandSpec>& builtin_command_specs();
bool register_builtin_commands(CommandRegistry& registry);
