#include "command_parser.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

std::string to_upper(std::string_view input)
{
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return out;
}

struct ParsedToken
{
    std::string value;
    bool quoted = false;
};

std::optional<std::vector<ParsedToken>> tokenize_inline(std::string_view input,
    std::string& error)
{
    std::vector<ParsedToken> tokens;
    std::size_t i = 0;

    while (i < input.size())
    {
        while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i])))
        {
            ++i;
        }

        if (i >= input.size())
        {
            break;
        }

        const char c = input[i];
        if (c == '"' || c == '\'')
        {
            const char quote_char = c;
            ++i;

            std::string current;
            bool closed = false;
            while (i < input.size())
            {
                if (input[i] == '\\')
                {
                    if (i + 1 >= input.size())
                    {
                        error = "dangling escape in quoted string";
                        return std::nullopt;
                    }
                    current.push_back(input[i + 1]);
                    i += 2;
                    continue;
                }

                if (input[i] == quote_char)
                {
                    ++i;
                    closed = true;
                    break;
                }

                current.push_back(input[i]);
                ++i;
            }

            if (!closed)
            {
                error = "unterminated quoted string";
                return std::nullopt;
            }

            if (i < input.size() && !std::isspace(static_cast<unsigned char>(input[i])))
            {
                error = "expected whitespace after quoted string";
                return std::nullopt;
            }

            tokens.push_back({ std::move(current), true });
            continue;
        }

        std::string current;
        while (i < input.size() && !std::isspace(static_cast<unsigned char>(input[i])))
        {
            if (input[i] == '"' || input[i] == '\'')
            {
                error = "unexpected quote in unquoted token";
                return std::nullopt;
            }

            if (input[i] == '\\')
            {
                if (i + 1 >= input.size())
                {
                    error = "dangling escape";
                    return std::nullopt;
                }
                current.push_back(input[i + 1]);
                i += 2;
                continue;
            }

            current.push_back(input[i]);
            ++i;
        }

        tokens.push_back({ std::move(current), false });
    }

    return tokens;
}

std::optional<std::string> validate_identifier(std::string_view token)
{
    if (token.empty())
    {
        return "identifier cannot be empty";
    }

    if (std::isdigit(static_cast<unsigned char>(token.front())))
    {
        return "identifier must not start with a number";
    }

    if (!std::isalpha(static_cast<unsigned char>(token.front())))
    {
        return "identifier must start with a letter";
    }

    for (char c : token)
    {
        if (!std::isalnum(static_cast<unsigned char>(c)))
        {
            return "identifier must contain only letters and numbers";
        }
    }

    return std::nullopt;
}

std::optional<ParsedArgument::Value> parse_value(const ParsedToken& token,
    const ArgumentSpec& spec,
    std::string& error)
{
    if (spec.type == ArgumentType::StringObject)
    {
        if (!token.quoted)
        {
            error = "argument '" + spec.name + "' must be a quoted string object";
            return std::nullopt;
        }

        return ParsedArgument::Value { StringObject::from(token.value) };
    }

    if (spec.type == ArgumentType::Identifier)
    {
        if (token.quoted)
        {
            error = "argument '" + spec.name + "' must be an unquoted identifier";
            return std::nullopt;
        }

        auto identifier_error = validate_identifier(token.value);
        if (identifier_error)
        {
            error = "invalid identifier '" + token.value + "': " + *identifier_error;
            return std::nullopt;
        }

        return ParsedArgument::Value { IdentifierObject::from(token.value) };
    }

    if (spec.type == ArgumentType::Token)
    {
        return ParsedArgument::Value { TokenObject::from(token.value) };
    }

    error = "unsupported argument type";
    return std::nullopt;
}

std::optional<ParsedCommand>
build_parsed_command(const CommandSpec& spec,
    const std::vector<ParsedToken>& tokens,
    std::string& error)
{
    ParsedCommand command;
    command.name = spec.name;
    command.type = spec.type;
    command.mutating = spec.mutating;

    std::size_t token_index = 1;
    std::size_t arg_spec_index = 0;
    bool variadic_consumed = false;

    while (arg_spec_index < spec.arguments.size())
    {
        const auto& arg = spec.arguments[arg_spec_index];

        if (arg.variadic)
        {
            variadic_consumed = true;
            if (token_index >= tokens.size())
            {
                if (arg.optional)
                {
                    break;
                }

                error = "missing required variadic argument '" + arg.name + "'";
                return std::nullopt;
            }

            while (token_index < tokens.size())
            {
                auto parsed = parse_value(tokens[token_index], arg, error);
                if (!parsed)
                {
                    return std::nullopt;
                }
                command.arguments.push_back({ arg.name, std::move(*parsed) });
                ++token_index;
            }
            break;
        }

        if (token_index >= tokens.size())
        {
            if (!arg.optional)
            {
                error = "missing required argument '" + arg.name + "'";
                return std::nullopt;
            }
            ++arg_spec_index;
            continue;
        }

        auto parsed = parse_value(tokens[token_index], arg, error);
        if (!parsed)
        {
            return std::nullopt;
        }
        command.arguments.push_back({ arg.name, std::move(*parsed) });

        ++token_index;
        ++arg_spec_index;
    }

    if (token_index < tokens.size())
    {
        error = variadic_consumed
            ? "unexpected parser state"
            : "too many arguments for command '" + spec.name + "'";
        return std::nullopt;
    }

    return command;
}

bool CommandRegistry::define(CommandSpec spec)
{
    if (spec.name.empty())
    {
        return false;
    }

    bool saw_variadic = false;
    for (std::size_t i = 0; i < spec.arguments.size(); ++i)
    {
        const auto& arg = spec.arguments[i];
        if (arg.name.empty())
        {
            return false;
        }

        if (arg.variadic)
        {
            if (saw_variadic || i + 1 != spec.arguments.size())
            {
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

const CommandSpec*
CommandRegistry::query_spec(std::string_view command_name) const
{
    const auto it = commands_.find(to_upper(command_name));
    if (it == commands_.end())
    {
        return nullptr;
    }

    return &it->second;
}

ParseResult CommandParser::parse(std::string_view input) const
{
    std::string error;
    auto tokens = tokenize_inline(input, error);

    if (!tokens)
    {
        return ParseError { error };
    }

    if (tokens->empty())
    {
        return ParseError { "empty command" };
    }

    std::optional<std::size_t> pipe_index;
    for (std::size_t i = 0; i < tokens->size(); ++i)
    {
        if (!(*tokens)[i].quoted && (*tokens)[i].value == "|>")
        {
            if (pipe_index.has_value())
            {
                return ParseError { "multiple '|>' suffixes are not supported" };
            }
            pipe_index = i;
        }
    }

    std::optional<std::string> pipe_store_key;
    if (pipe_index.has_value())
    {
        const std::size_t idx = *pipe_index;
        if (idx == 0 || idx + 2 != tokens->size())
        {
            return ParseError { "pipe suffix must be exactly '|> <destination>'" };
        }

        const auto& destination = (*tokens)[idx + 1];
        if (destination.quoted)
        {
            return ParseError { "pipe destination must be an unquoted identifier" };
        }

        auto identifier_error = validate_identifier(destination.value);
        if (identifier_error)
        {
            return ParseError { "invalid pipe destination '" + destination.value + "': " + *identifier_error };
        }

        pipe_store_key = destination.value;
        tokens->erase(tokens->begin() + idx, tokens->end());
    }

    const std::string command_name = to_upper((*tokens)[0].value);
    const CommandSpec* spec = registry_.query_spec(command_name);
    if (!spec)
    {
        return ParseError { "unknown command '" + command_name + "'" };
    }

    auto command = build_parsed_command(*spec, *tokens, error);
    if (!command)
    {
        return ParseError { error };
    }

    if (pipe_store_key.has_value())
    {
        command->pipe_store_key = std::move(*pipe_store_key);
        command->mutating = true;
    }

    return *command;
}
