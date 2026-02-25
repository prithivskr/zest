#pragma once

#include "kv/store_value.h"

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

enum class CommandType
{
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
    LTrim,
    ZAdd,
    ZRem,
    ZPopMin,
    ZPopMax,
    ZMPop,
    ZIncrBy,
    ZScore,
    ZMScore,
    ZRank,
    ZRevRank,
    ZRange,
    ZRangeByScore,
    ZRevRangeByScore,
    ZRevRange,
    ZCard,
    ZCount,
    ZRemRangeByScore,
    ZRemRangeByRank,
    ZUnion,
    ZInter,
    ZDiff,
    SAdd,
    SRem,
    SPop,
    SIsMember,
    SMIsMember,
    SMembers,
    SCard,
    SRandMember,
    SMove,
    SUnion,
    SInter,
    SInterCard,
    SDiff,
    HSet,
    HSetNx,
    HGet,
    HMGet,
    HGetAll,
    HDel,
    HExists,
    HLen,
    HKeys,
    HVals,
    HIncrBy,
    HRandField
};

enum class ArgumentType
{
    StringObject,
    Identifier,
    Token
};

struct ArgumentSpec
{
    std::string name;
    ArgumentType type = ArgumentType::StringObject;
    bool optional = false;
    bool variadic = false;
};

struct CommandSpec
{
    std::string name;
    CommandType type = CommandType::Unknown;
    std::vector<ArgumentSpec> arguments;
    bool mutating = false;
};

struct IdentifierObject
{
    std::string value;

    static IdentifierObject from(std::string_view s) { return { std::string(s) }; }

    std::string to_string() const { return value; }
};

struct TokenObject
{
    std::string value;

    static TokenObject from(std::string_view s) { return { std::string(s) }; }

    std::string to_string() const { return value; }
};

struct CommandArgument
{
    using Value = std::variant<StringObject, IdentifierObject, TokenObject>;

    std::string name;
    Value value;
};

struct Command
{
    std::string name;
    CommandType type = CommandType::Unknown;
    std::vector<CommandArgument> arguments;
    bool mutating = false;
    std::optional<std::string> pipe_store_key;
};
