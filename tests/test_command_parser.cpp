#include <catch2/catch_test_macros.hpp>

#include "commands/command_catalog.h"
#include "commands/command_parser.h"

#include <string>
#include <variant>

TEST_CASE("Command registry validates command definitions")
{
  CommandRegistry registry;

  REQUIRE_FALSE(registry.define(CommandSpec { "", CommandType::Unknown, { } }));
  REQUIRE_FALSE(registry.define(CommandSpec {
      "SET", CommandType::Set, { { "", ArgumentType::StringObject } } }));
  REQUIRE_FALSE(registry.define(
      CommandSpec { "BAD",
          CommandType::Unknown,
          { { "a", ArgumentType::StringObject, false, true },
              { "b", ArgumentType::StringObject, false, false } } }));

  REQUIRE(registry.define(CommandSpec { "SET",
      CommandType::Set,
      { { "key", ArgumentType::Identifier },
          { "value", ArgumentType::StringObject } },
      true }));
  REQUIRE_FALSE(registry.define(CommandSpec { "set", CommandType::Set, { } }));
}

TEST_CASE("Parser handles inline commands with StoreValue")
{
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec { "SET",
      CommandType::Set,
      { { "key", ArgumentType::Identifier },
          { "value", ArgumentType::StringObject } },
      true }));
  REQUIRE(registry.define(CommandSpec { "INCRBY",
      CommandType::IncrBy,
      { { "key", ArgumentType::Identifier },
          { "delta", ArgumentType::StringObject } },
      true }));
  REQUIRE(registry.define(CommandSpec { "REPLAY",
      CommandType::Replay,
      { { "path", ArgumentType::StringObject } },
      false }));

  CommandParser parser(registry);

  auto set_result = parser.parse("set mykey \"hello world\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(set_result));
  const auto& set_cmd = std::get<ParsedCommand>(set_result);
  REQUIRE(set_cmd.name == "SET");
  REQUIRE(set_cmd.mutating);
  REQUIRE(set_cmd.arguments.size() == 2);
  REQUIRE(std::get<IdentifierObject>(set_cmd.arguments[0].value).to_string() == "mykey");
  REQUIRE(std::get<StringObject>(set_cmd.arguments[1].value).to_string() == "hello world");

  auto incr_result = parser.parse("INCRBY score \"12\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(incr_result));
  REQUIRE(std::get<ParsedCommand>(incr_result).mutating);
  const auto delta_obj = std::get<StringObject>(
      std::get<ParsedCommand>(incr_result).arguments[1].value);
  REQUIRE(delta_obj.as_int().value() == 12);

  auto replay_result = parser.parse("REPLAY \"wal/commands.wal\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(replay_result));
  const auto& replay_cmd = std::get<ParsedCommand>(replay_result);
  REQUIRE(replay_cmd.type == CommandType::Replay);
  REQUIRE_FALSE(replay_cmd.mutating);
  REQUIRE(std::get<StringObject>(replay_cmd.arguments[0].value).to_string() == "wal/commands.wal");
}

TEST_CASE("Parser handles optional and variadic arguments")
{
  CommandRegistry registry;
  REQUIRE(registry.define(CommandSpec {
      "SADD",
      CommandType::Unknown,
      { { "key", ArgumentType::Identifier },
          { "member", ArgumentType::StringObject, false, true } },
      true,
  }));
  REQUIRE(registry.define(CommandSpec {
      "GETRANGE",
      CommandType::Unknown,
      { { "key", ArgumentType::Identifier },
          { "start", ArgumentType::StringObject },
          { "stop", ArgumentType::StringObject, true, false } },
      false,
  }));

  CommandParser parser(registry);

  auto sadd = parser.parse("SADD myset \"a\" \"b\" \"c\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(sadd));
  const auto& sadd_cmd = std::get<ParsedCommand>(sadd);
  REQUIRE(sadd_cmd.mutating);
  REQUIRE(sadd_cmd.arguments.size() == 4);
  REQUIRE(std::get<IdentifierObject>(sadd_cmd.arguments[0].value).to_string() == "myset");
  REQUIRE(std::get<StringObject>(sadd_cmd.arguments[1].value).to_string() == "a");
  REQUIRE(std::get<StringObject>(sadd_cmd.arguments[2].value).to_string() == "b");
  REQUIRE(std::get<StringObject>(sadd_cmd.arguments[3].value).to_string() == "c");

  auto getrange = parser.parse("GETRANGE key \"0\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(getrange));
  REQUIRE_FALSE(std::get<ParsedCommand>(getrange).mutating);
  REQUIRE(std::get<ParsedCommand>(getrange).arguments.size() == 2);
}

TEST_CASE("Parser handles list command argument shapes")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  auto set_unquoted = parser.parse("SET mykey hello");
  REQUIRE(std::holds_alternative<ParsedCommand>(set_unquoted));
  const auto& set_cmd = std::get<ParsedCommand>(set_unquoted);
  REQUIRE(set_cmd.type == CommandType::Set);
  REQUIRE(std::holds_alternative<TokenObject>(set_cmd.arguments[1].value));
  REQUIRE(std::get<TokenObject>(set_cmd.arguments[1].value).to_string() == "hello");

  auto lpush = parser.parse("LPUSH mylist \"a\" \"b\" \"c\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(lpush));
  const auto& lpush_cmd = std::get<ParsedCommand>(lpush);
  REQUIRE(lpush_cmd.type == CommandType::LPush);
  REQUIRE(lpush_cmd.arguments.size() == 4);
  REQUIRE(std::holds_alternative<TokenObject>(lpush_cmd.arguments[1].value));

  auto llen = parser.parse("LLEN mylist");
  REQUIRE(std::holds_alternative<ParsedCommand>(llen));
  REQUIRE(std::get<ParsedCommand>(llen).type == CommandType::LLen);
  REQUIRE_FALSE(std::get<ParsedCommand>(llen).mutating);

  auto lset = parser.parse("LSET mylist \"1\" \"x\"");
  REQUIRE(std::holds_alternative<ParsedCommand>(lset));
  REQUIRE(std::get<ParsedCommand>(lset).type == CommandType::LSet);
  REQUIRE(std::get<ParsedCommand>(lset).mutating);

  auto replay_unquoted = parser.parse("REPLAY wal/commands.wal");
  REQUIRE(std::holds_alternative<ParsedCommand>(replay_unquoted));
  REQUIRE(std::get<ParsedCommand>(replay_unquoted).type == CommandType::Replay);
  REQUIRE(std::holds_alternative<TokenObject>(
      std::get<ParsedCommand>(replay_unquoted).arguments[0].value));
}

TEST_CASE("Parser handles sorted set command argument shapes")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  auto zadd = parser.parse("ZADD leaderboard NX CH 10 alice 20 bob");
  REQUIRE(std::holds_alternative<ParsedCommand>(zadd));
  const auto& zadd_cmd = std::get<ParsedCommand>(zadd);
  REQUIRE(zadd_cmd.type == CommandType::ZAdd);
  REQUIRE(zadd_cmd.mutating);
  REQUIRE(zadd_cmd.arguments.size() == 7);
  REQUIRE(std::get<TokenObject>(zadd_cmd.arguments[1].value).to_string() == "NX");

  auto zrange = parser.parse("ZRANGE leaderboard 0 -1 WITHSCORES");
  REQUIRE(std::holds_alternative<ParsedCommand>(zrange));
  REQUIRE(std::get<ParsedCommand>(zrange).type == CommandType::ZRange);

  auto zunion_pipe = parser.parse("ZUNION 2 a b WEIGHTS 2 3 |> out");
  REQUIRE(std::holds_alternative<ParsedCommand>(zunion_pipe));
  const auto& zunion_pipe_cmd = std::get<ParsedCommand>(zunion_pipe);
  REQUIRE(zunion_pipe_cmd.type == CommandType::ZUnion);
  REQUIRE(zunion_pipe_cmd.mutating);
  REQUIRE(zunion_pipe_cmd.pipe_store_key.has_value());
  REQUIRE(*zunion_pipe_cmd.pipe_store_key == "out");
}

TEST_CASE("Parser handles regular set command argument shapes")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  auto sadd = parser.parse("SADD users alice bob");
  REQUIRE(std::holds_alternative<ParsedCommand>(sadd));
  const auto& sadd_cmd = std::get<ParsedCommand>(sadd);
  REQUIRE(sadd_cmd.type == CommandType::SAdd);
  REQUIRE(sadd_cmd.mutating);
  REQUIRE(sadd_cmd.arguments.size() == 3);
  REQUIRE(std::holds_alternative<TokenObject>(sadd_cmd.arguments[1].value));

  auto sintercard = parser.parse("SINTERCARD 2 users admins LIMIT 1");
  REQUIRE(std::holds_alternative<ParsedCommand>(sintercard));
  REQUIRE(std::get<ParsedCommand>(sintercard).type == CommandType::SInterCard);

  auto sunion_pipe = parser.parse("SUNION users admins |> out");
  REQUIRE(std::holds_alternative<ParsedCommand>(sunion_pipe));
  const auto& sunion_pipe_cmd = std::get<ParsedCommand>(sunion_pipe);
  REQUIRE(sunion_pipe_cmd.type == CommandType::SUnion);
  REQUIRE(sunion_pipe_cmd.mutating);
  REQUIRE(sunion_pipe_cmd.pipe_store_key.has_value());
  REQUIRE(*sunion_pipe_cmd.pipe_store_key == "out");
}

TEST_CASE("Parser handles hash command argument shapes")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  auto hset = parser.parse("HSET profile name alice age 30");
  REQUIRE(std::holds_alternative<ParsedCommand>(hset));
  const auto& hset_cmd = std::get<ParsedCommand>(hset);
  REQUIRE(hset_cmd.type == CommandType::HSet);
  REQUIRE(hset_cmd.mutating);
  REQUIRE(hset_cmd.arguments.size() == 5);
  REQUIRE(std::holds_alternative<TokenObject>(hset_cmd.arguments[1].value));

  auto hincrby = parser.parse("HINCRBY stats views 5");
  REQUIRE(std::holds_alternative<ParsedCommand>(hincrby));
  REQUIRE(std::get<ParsedCommand>(hincrby).type == CommandType::HIncrBy);
  REQUIRE(std::get<ParsedCommand>(hincrby).mutating);

  auto hrand = parser.parse("HRANDFIELD profile 2 WITHVALUES");
  REQUIRE(std::holds_alternative<ParsedCommand>(hrand));
  const auto& hrand_cmd = std::get<ParsedCommand>(hrand);
  REQUIRE(hrand_cmd.type == CommandType::HRandField);
  REQUIRE_FALSE(hrand_cmd.mutating);
  REQUIRE(hrand_cmd.arguments.size() == 3);
}

TEST_CASE("Parser handles bloom filter command argument shapes")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);

  auto reserve = parser.parse("BFRESERVE seen 0.01 1000");
  REQUIRE(std::holds_alternative<ParsedCommand>(reserve));
  const auto& reserve_cmd = std::get<ParsedCommand>(reserve);
  REQUIRE(reserve_cmd.type == CommandType::BFReserve);
  REQUIRE(reserve_cmd.mutating);
  REQUIRE(reserve_cmd.arguments.size() == 3);

  auto madd = parser.parse("BFMADD seen alice bob charlie");
  REQUIRE(std::holds_alternative<ParsedCommand>(madd));
  const auto& madd_cmd = std::get<ParsedCommand>(madd);
  REQUIRE(madd_cmd.type == CommandType::BFMAdd);
  REQUIRE(madd_cmd.mutating);
  REQUIRE(madd_cmd.arguments.size() == 4);

  auto mexists = parser.parse("BFMEXISTS seen alice bob");
  REQUIRE(std::holds_alternative<ParsedCommand>(mexists));
  const auto& mexists_cmd = std::get<ParsedCommand>(mexists);
  REQUIRE(mexists_cmd.type == CommandType::BFMExists);
  REQUIRE_FALSE(mexists_cmd.mutating);
}

TEST_CASE("Parser returns meaningful errors")
{
  CommandRegistry registry;
  REQUIRE(
      registry.define(CommandSpec { "INCRBY",
          CommandType::IncrBy,
          { { "key", ArgumentType::Identifier },
              { "delta", ArgumentType::StringObject } } }));
  REQUIRE(
      registry.define(CommandSpec { "SET",
          CommandType::Set,
          { { "key", ArgumentType::Identifier },
              { "value", ArgumentType::StringObject } } }));

  CommandParser parser(registry);

  auto unknown = parser.parse("DOESNOTEXIST x");
  REQUIRE(std::holds_alternative<ParseError>(unknown));

  auto missing_arg = parser.parse("INCRBY onlykey");
  REQUIRE(std::holds_alternative<ParseError>(missing_arg));
  REQUIRE(std::get<ParseError>(missing_arg)
              .message.find("missing required argument")
      != std::string::npos);

  auto bad_quote = parser.parse("SET key \"unterminated");
  REQUIRE(std::holds_alternative<ParseError>(bad_quote));
  REQUIRE(std::get<ParseError>(bad_quote).message.find("unterminated") != std::string::npos);

  auto unquoted_string = parser.parse("SET key value");
  REQUIRE(std::holds_alternative<ParseError>(unquoted_string));
  REQUIRE(std::get<ParseError>(unquoted_string)
              .message.find("quoted string object")
      != std::string::npos);

  auto bad_identifier = parser.parse("SET 1key \"ok\"");
  REQUIRE(std::holds_alternative<ParseError>(bad_identifier));
  REQUIRE(std::get<ParseError>(bad_identifier)
              .message.find("identifier must not start with a number")
      != std::string::npos);

  auto special_char_identifier = parser.parse("SET key! \"ok\"");
  REQUIRE(std::holds_alternative<ParseError>(special_char_identifier));
  REQUIRE(std::get<ParseError>(special_char_identifier)
              .message.find("only letters and numbers")
      != std::string::npos);

  auto bad_pipe_shape = parser.parse("GET key |>");
  REQUIRE(std::holds_alternative<ParseError>(bad_pipe_shape));
  REQUIRE(std::get<ParseError>(bad_pipe_shape).message.find("pipe suffix") != std::string::npos);

  auto bad_pipe_destination = parser.parse("GET key |> \"out\"");
  REQUIRE(std::holds_alternative<ParseError>(bad_pipe_destination));
  REQUIRE(std::get<ParseError>(bad_pipe_destination)
              .message.find("unquoted identifier")
      != std::string::npos);
}
