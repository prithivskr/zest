#pragma once

#include "commands/command_models.h"
#include "common/transparent_string.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

std::string to_upper(std::string_view input);

class CommandRegistry
{
public:
    bool define(CommandSpec spec);
    const CommandSpec* query_spec(std::string_view command_name) const;

private:
    std::unordered_map<std::string, CommandSpec, zest::TransparentStringHash,
        zest::TransparentStringEqual>
        commands_;
};

using ParsedArgument = CommandArgument;
using ParsedCommand = Command;

struct ParseError
{
    std::string message;
};

using ParseResult = std::variant<ParsedCommand, ParseError>;

class CommandParser
{
public:
    explicit CommandParser(const CommandRegistry& registry)
        : registry_(registry)
    { }

    ParseResult parse(std::string_view input) const;

private:
    const CommandRegistry& registry_;
};
