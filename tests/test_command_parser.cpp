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
      {{"key", ArgumentType::String}, {"value", ArgumentType::String}}}));
  REQUIRE_FALSE(registry.define(CommandSpec{"set", {}}));
}

TEST_CASE("Parser handles inline string and numeric commands") {
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec{
      "SET",
      {{"key", ArgumentType::String}, {"value", ArgumentType::String}}}));
  REQUIRE(registry.define(CommandSpec{
      "INCRBY",
      {{"key", ArgumentType::String}, {"delta", ArgumentType::Integer}}}));
  REQUIRE(registry.define(CommandSpec{
      "INCRBYFLOAT",
      {{"key", ArgumentType::String}, {"delta", ArgumentType::Double}}}));

  CommandParser parser(registry);

  auto set_result = parser.parse("set mykey \"hello world\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(set_result));
  const auto &set_cmd = std::get<ParsedCommand>(set_result);
  REQUIRE(set_cmd.name == "SET");
  REQUIRE(set_cmd.arguments.size() == 2);
  REQUIRE(std::get<std::string>(set_cmd.arguments[0].value) == "mykey");
  REQUIRE(std::get<std::string>(set_cmd.arguments[1].value) == "hello world");

  auto incr_result = parser.parse("INCRBY score 12");
  REQUIRE(std::holds_alternative<ParsedCommand>(incr_result));
  REQUIRE(std::get<int>(
              std::get<ParsedCommand>(incr_result).arguments[1].value) == 12);

  auto float_result = parser.parse("INCRBYFLOAT ratio -1.5");
  REQUIRE(std::holds_alternative<ParsedCommand>(float_result));
  REQUIRE(std::get<double>(
              std::get<ParsedCommand>(float_result).arguments[1].value) ==
          -1.5);
}
