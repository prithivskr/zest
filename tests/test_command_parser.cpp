#include <catch2/catch_test_macros.hpp>

#include "commands/command_parser.h"

#include <string>
#include <variant>

TEST_CASE("Command registry validates command definitions") {
  CommandRegistry registry;

  REQUIRE_FALSE(registry.define(CommandSpec{"", {}}));
  REQUIRE_FALSE(
      registry.define(CommandSpec{"SET", {{"", ArgumentType::String}}}));
  REQUIRE_FALSE(registry.define(
      CommandSpec{"BAD",
                  {{"a", ArgumentType::String, false, true},
                   {"b", ArgumentType::String, false, false}}}));

  REQUIRE(registry.define(CommandSpec{
      "SET",
      {{"key", ArgumentType::String}, {"value", ArgumentType::String}},
      true}));
  REQUIRE_FALSE(registry.define(CommandSpec{"set", {}}));
}

TEST_CASE("Parser handles inline string and numeric commands") {
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec{
      "SET",
      {{"key", ArgumentType::String}, {"value", ArgumentType::String}},
      true}));
  REQUIRE(registry.define(CommandSpec{
      "INCRBY",
      {{"key", ArgumentType::String}, {"delta", ArgumentType::Integer}},
      true}));
  REQUIRE(registry.define(CommandSpec{
      "INCRBYFLOAT",
      {{"key", ArgumentType::String}, {"delta", ArgumentType::Double}},
      true}));

  CommandParser parser(registry);

  auto set_result = parser.parse("set mykey \"hello world\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(set_result));
  const auto &set_cmd = std::get<ParsedCommand>(set_result);
  REQUIRE(set_cmd.name == "SET");
  REQUIRE(set_cmd.mutating);
  REQUIRE(set_cmd.arguments.size() == 2);
  REQUIRE(std::get<std::string>(set_cmd.arguments[0].value) == "mykey");
  REQUIRE(std::get<std::string>(set_cmd.arguments[1].value) == "hello world");

  auto incr_result = parser.parse("INCRBY score 12");
  REQUIRE(std::holds_alternative<ParsedCommand>(incr_result));
  REQUIRE(std::get<ParsedCommand>(incr_result).mutating);
  REQUIRE(std::get<int>(
              std::get<ParsedCommand>(incr_result).arguments[1].value) == 12);

  auto float_result = parser.parse("INCRBYFLOAT ratio -1.5");
  REQUIRE(std::holds_alternative<ParsedCommand>(float_result));
  REQUIRE(std::get<ParsedCommand>(float_result).mutating);
  REQUIRE(std::get<double>(
              std::get<ParsedCommand>(float_result).arguments[1].value) ==
          -1.5);
}

TEST_CASE("Parser handles optional and variadic arguments") {
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec{
      "SADD",
      {{"key", ArgumentType::String},
       {"member", ArgumentType::String, false, true}},
      true,
  }));
  REQUIRE(registry.define(CommandSpec{
      "GETRANGE",
      {{"key", ArgumentType::String},
       {"start", ArgumentType::Integer},
       {"stop", ArgumentType::Integer, true, false}},
      false,
  }));

  CommandParser parser(registry);

  auto sadd = parser.parse("SADD myset a b c");
  REQUIRE(std::holds_alternative<ParsedCommand>(sadd));
  const auto &sadd_cmd = std::get<ParsedCommand>(sadd);
  REQUIRE(sadd_cmd.mutating);
  REQUIRE(sadd_cmd.arguments.size() == 4);
  REQUIRE(std::get<std::string>(sadd_cmd.arguments[0].value) == "myset");
  REQUIRE(std::get<std::string>(sadd_cmd.arguments[1].value) == "a");
  REQUIRE(std::get<std::string>(sadd_cmd.arguments[2].value) == "b");
  REQUIRE(std::get<std::string>(sadd_cmd.arguments[3].value) == "c");

  auto getrange = parser.parse("GETRANGE key 0");
  REQUIRE(std::holds_alternative<ParsedCommand>(getrange));
  REQUIRE_FALSE(std::get<ParsedCommand>(getrange).mutating);
  REQUIRE(std::get<ParsedCommand>(getrange).arguments.size() == 2);
}

TEST_CASE("Parser returns meaningful errors") {
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec{
      "INCRBY",
      {{"key", ArgumentType::String}, {"delta", ArgumentType::Integer}}}));
  REQUIRE(registry.define(CommandSpec{
      "SET",
      {{"key", ArgumentType::String}, {"value", ArgumentType::String}}}));

  CommandParser parser(registry);

  auto unknown = parser.parse("DOESNOTEXIST x");
  REQUIRE(std::holds_alternative<ParseError>(unknown));

  auto missing_arg = parser.parse("INCRBY only_key");
  REQUIRE(std::holds_alternative<ParseError>(missing_arg));
  REQUIRE(std::get<ParseError>(missing_arg)
              .message.find("missing required argument") != std::string::npos);

  auto bad_type = parser.parse("INCRBY score abc");
  REQUIRE(std::holds_alternative<ParseError>(bad_type));
  REQUIRE(std::get<ParseError>(bad_type).message.find("must be an integer") !=
          std::string::npos);

  auto bad_quote = parser.parse("SET key \"unterminated");
  REQUIRE(std::holds_alternative<ParseError>(bad_quote));
  REQUIRE(std::get<ParseError>(bad_quote).message.find("unterminated") !=
          std::string::npos);
}
