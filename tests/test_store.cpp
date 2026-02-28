#include <catch2/catch_test_macros.hpp>

#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "store.h"

#include <string_view>
#include <variant>

TEST_CASE("Store apply_set and queries with StoreValue")
{
  Store store;

  REQUIRE(store.query_size() == 0);
  REQUIRE(store.apply_set("name", StoreValue { StringObject::from("zest") }));
  REQUIRE(store.apply_set("count", StoreValue { StringObject::from(7) }));
  REQUIRE(store.query_size() == 2);

  auto name = store.query_get("name");
  REQUIRE(name.has_value());
  REQUIRE(std::get<StringObject>(*name).to_string() == "zest");

  auto count = store.query_get("count");
  REQUIRE(count.has_value());
  REQUIRE(std::get<StringObject>(*count).as_int().value() == 7);

  REQUIRE(store.query_exists("name"));
  REQUIRE_FALSE(store.query_exists("missing"));
}

TEST_CASE("StringObject preserves exact quoted input")
{
  const auto with_leading_zeroes = StringObject::from("001");
  REQUIRE(with_leading_zeroes.encoding == StringObject::Encoding::Int);
  REQUIRE(with_leading_zeroes.as_int().value() == 1);
  REQUIRE(with_leading_zeroes.to_string() == "001");
}

TEST_CASE("Store query_get returns variant value")
{
  Store store;
  REQUIRE(store.apply_set("k", StoreValue { StringObject::from(13) }));

  auto value = store.query_get("k");
  REQUIRE(value.has_value());
  REQUIRE(std::holds_alternative<StringObject>(*value));
  REQUIRE(std::get<StringObject>(*value).as_int().value() == 13);

  REQUIRE_FALSE(store.query_get("missing").has_value());
}

TEST_CASE("Store apply_set returns false when value does not change")
{
  Store store;

  REQUIRE(store.apply_set("k", StoreValue { StringObject::from(5) }));
  REQUIRE_FALSE(store.apply_set("k", StoreValue { StringObject::from(5) }));
  REQUIRE(store.apply_set("k", StoreValue { StringObject::from(6) }));
  REQUIRE(store.query_get("k").value().index() == 0);
  REQUIRE(std::get<StringObject>(*store.query_get("k")).as_int().value() == 6);
}

TEST_CASE("Store apply_set detects exact input changes for numeric strings")
{
  Store store;

  REQUIRE(store.apply_set("k", StoreValue { StringObject::from("001") }));
  REQUIRE(store.apply_set("k", StoreValue { StringObject::from("1") }));
  REQUIRE(std::get<StringObject>(*store.query_get("k")).to_string() == "1");
}

TEST_CASE("Store apply_incrby mutates integer values")
{
  Store store;

  auto created = store.apply_incrby("score", 10);
  REQUIRE(created.has_value());
  REQUIRE(created.value() == 10);
  REQUIRE(std::get<StringObject>(*store.query_get("score")).as_int().value() == 10);

  auto updated = store.apply_incrby("score", -3);
  REQUIRE(updated.has_value());
  REQUIRE(updated.value() == 7);
  REQUIRE(std::get<StringObject>(*store.query_get("score")).as_int().value() == 7);

  REQUIRE(store.apply_set("name", StoreValue { StringObject::from("text") }));
  auto invalid = store.apply_incrby("name", 1);
  REQUIRE_FALSE(invalid.has_value());
}

TEST_CASE("Store delete and clear mutate keyspace")
{
  Store store;
  REQUIRE(store.apply_set("a", StoreValue { StringObject::from(1) }));
  REQUIRE(store.apply_set("b", StoreValue { StringObject::from("two") }));

  REQUIRE(store.query_size() == 2);

  REQUIRE(store.apply_delete("a"));
  REQUIRE_FALSE(store.apply_delete("a"));
  REQUIRE_FALSE(store.query_exists("a"));
  REQUIRE(store.query_size() == 1);

  store.apply_clear();
  REQUIRE(store.query_size() == 0);
  REQUIRE_FALSE(store.query_exists("b"));
}

TEST_CASE("Store executes Redis-like list commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto len1 = run("RPUSH fruits apple");
  REQUIRE(len1.has_value());
  REQUIRE(std::get<StringObject>(*len1).as_int().value() == 1);

  auto len2 = run("RPUSH fruits banana");
  REQUIRE(len2.has_value());
  REQUIRE(std::get<StringObject>(*len2).as_int().value() == 2);

  auto len3 = run("LPUSH fruits mango");
  REQUIRE(len3.has_value());
  REQUIRE(std::get<StringObject>(*len3).as_int().value() == 3);

  auto all = run("LRANGE fruits 0 -1");
  REQUIRE(all.has_value());
  const auto& values = std::get<ListObject>(*all).values;
  REQUIRE(values.size() == 3);
  REQUIRE(values[0].to_string() == "mango");
  REQUIRE(values[1].to_string() == "apple");
  REQUIRE(values[2].to_string() == "banana");

  auto popped = run("LPOP fruits");
  REQUIRE(popped.has_value());
  REQUIRE(std::get<StringObject>(*popped).to_string() == "mango");

  auto removed = run("LREM fruits 0 apple");
  REQUIRE(removed.has_value());
  REQUIRE(std::get<StringObject>(*removed).as_int().value() == 1);

  auto last = run("LRANGE fruits 0 -1");
  REQUIRE(last.has_value());
  const auto& remaining = std::get<ListObject>(*last).values;
  REQUIRE(remaining.size() == 1);
  REQUIRE(remaining[0].to_string() == "banana");
}

TEST_CASE(
    "List commands support index math, trimming, and empty-key behavior")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto missing_len = run("LLEN absent");
  REQUIRE(missing_len.has_value());
  REQUIRE(std::get<StringObject>(*missing_len).as_int().value() == 0);

  auto missing_pop = run("RPOP absent");
  REQUIRE_FALSE(missing_pop.has_value());

  auto missing_range = run("LRANGE absent 0 -1");
  REQUIRE(missing_range.has_value());
  REQUIRE(std::get<ListObject>(*missing_range).values.empty());

  auto pushed = run("RPUSH nums a b c");
  REQUIRE(pushed.has_value());
  REQUIRE(std::get<StringObject>(*pushed).as_int().value() == 3);

  auto tail = run("LINDEX nums -1");
  REQUIRE(tail.has_value());
  REQUIRE(std::get<StringObject>(*tail).to_string() == "c");

  auto set_ok = run("LSET nums 1 x");
  REQUIRE(set_ok.has_value());
  REQUIRE(std::get<StringObject>(*set_ok).to_string() == "x");

  auto set_bad = run("LSET nums 99 oops");
  REQUIRE_FALSE(set_bad.has_value());

  auto trim = run("LTRIM nums 1 -1");
  REQUIRE_FALSE(trim.has_value());

  auto ranged = run("LRANGE nums 0 -1");
  REQUIRE(ranged.has_value());
  const auto& trimmed = std::get<ListObject>(*ranged).values;
  REQUIRE(trimmed.size() == 2);
  REQUIRE(trimmed[0].to_string() == "x");
  REQUIRE(trimmed[1].to_string() == "c");

  auto out_of_range = run("LINDEX nums 5");
  REQUIRE_FALSE(out_of_range.has_value());
}

TEST_CASE("Store executes sorted set core commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto added = run("ZADD board 1 alice 2 bob");
  REQUIRE(added.has_value());
  REQUIRE(std::get<StringObject>(*added).as_int().value() == 2);

  auto score = run("ZSCORE board alice");
  REQUIRE(score.has_value());
  REQUIRE(std::get<StringObject>(*score).to_string() == "1");

  auto incr = run("ZINCRBY board 3 alice");
  REQUIRE(incr.has_value());
  REQUIRE(std::get<StringObject>(*incr).to_string() == "4");

  auto rank = run("ZRANK board alice");
  REQUIRE(rank.has_value());
  REQUIRE(std::get<StringObject>(*rank).as_int().value() == 1);

  auto revrank_withscore = run("ZREVRANK board alice WITHSCORE");
  REQUIRE(revrank_withscore.has_value());
  const auto& rr = std::get<ListObject>(*revrank_withscore).values;
  REQUIRE(rr.size() == 2);
  REQUIRE(rr[0].as_int().value() == 0);
  REQUIRE(rr[1].to_string() == "4");

  auto removed = run("ZREM board bob nobody");
  REQUIRE(removed.has_value());
  REQUIRE(std::get<StringObject>(*removed).as_int().value() == 1);

  auto card = run("ZCARD board");
  REQUIRE(card.has_value());
  REQUIRE(std::get<StringObject>(*card).as_int().value() == 1);
}

TEST_CASE("Store executes sorted set range and removal commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  REQUIRE(run("ZADD zs 1 a 2 b 3 c 4 d").has_value());

  auto by_rank = run("ZRANGE zs 1 2 WITHSCORES");
  REQUIRE(by_rank.has_value());
  const auto& rank_values = std::get<ListObject>(*by_rank).values;
  REQUIRE(rank_values.size() == 4);
  REQUIRE(rank_values[0].to_string() == "b");
  REQUIRE(rank_values[1].to_string() == "2");
  REQUIRE(rank_values[2].to_string() == "c");
  REQUIRE(rank_values[3].to_string() == "3");

  auto by_score = run("ZRANGEBYSCORE zs (1 +inf LIMIT 1 2");
  REQUIRE(by_score.has_value());
  const auto& score_values = std::get<ListObject>(*by_score).values;
  REQUIRE(score_values.size() == 2);
  REQUIRE(score_values[0].to_string() == "c");
  REQUIRE(score_values[1].to_string() == "d");

  auto count = run("ZCOUNT zs 2 3");
  REQUIRE(count.has_value());
  REQUIRE(std::get<StringObject>(*count).as_int().value() == 2);

  auto rem_score = run("ZREMRANGEBYSCORE zs 3 +inf");
  REQUIRE(rem_score.has_value());
  REQUIRE(std::get<StringObject>(*rem_score).as_int().value() == 2);

  auto rem_rank = run("ZREMRANGEBYRANK zs 0 0");
  REQUIRE(rem_rank.has_value());
  REQUIRE(std::get<StringObject>(*rem_rank).as_int().value() == 1);

  auto popmax = run("ZPOPMAX zs");
  REQUIRE(popmax.has_value());
  const auto& popped = std::get<ListObject>(*popmax).values;
  REQUIRE(popped.size() == 2);
  REQUIRE(popped[0].to_string() == "b");
  REQUIRE(popped[1].to_string() == "2");
}

TEST_CASE("Store executes sorted set set-ops and pipe storage")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    const auto& cmd = std::get<ParsedCommand>(parsed);
    auto result = store.execute(cmd);
    if (cmd.pipe_store_key.has_value() && result.has_value())
    {
      store.apply_set(*cmd.pipe_store_key, *result);
    }
    return result;
  };

  REQUIRE(run("ZADD z1 1 a 2 b").has_value());
  REQUIRE(run("ZADD z2 10 b 20 c").has_value());

  auto union_out = run("ZUNION 2 z1 z2 WITHSCORES");
  REQUIRE(union_out.has_value());
  REQUIRE(std::get<ListObject>(*union_out).values.size() == 6);

  auto inter_out = run("ZINTER 2 z1 z2 WITHSCORES");
  REQUIRE(inter_out.has_value());
  const auto& inter_values = std::get<ListObject>(*inter_out).values;
  REQUIRE(inter_values.size() == 2);
  REQUIRE(inter_values[0].to_string() == "b");

  auto diff_out = run("ZDIFF 2 z1 z2");
  REQUIRE(diff_out.has_value());
  const auto& diff_values = std::get<ListObject>(*diff_out).values;
  REQUIRE(diff_values.size() == 1);
  REQUIRE(diff_values[0].to_string() == "a");

  auto stored = run("ZUNION 2 z1 z2 |> out");
  REQUIRE(stored.has_value());
  REQUIRE(std::get<ListObject>(*stored).values.size() == 3);

  auto out_len = run("LLEN out");
  REQUIRE(out_len.has_value());
  REQUIRE(std::get<StringObject>(*out_len).as_int().value() == 3);
}

TEST_CASE("Store executes regular set core commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto added = run("SADD team alice bob alice");
  REQUIRE(added.has_value());
  REQUIRE(std::get<StringObject>(*added).as_int().value() == 2);

  auto is_member = run("SISMEMBER team alice");
  REQUIRE(is_member.has_value());
  REQUIRE(std::get<StringObject>(*is_member).as_int().value() == 1);

  auto multi = run("SMISMEMBER team alice carol bob");
  REQUIRE(multi.has_value());
  const auto& multi_values = std::get<ListObject>(*multi).values;
  REQUIRE(multi_values.size() == 3);
  REQUIRE(multi_values[0].as_int().value() == 1);
  REQUIRE(multi_values[1].as_int().value() == 0);
  REQUIRE(multi_values[2].as_int().value() == 1);

  auto card = run("SCARD team");
  REQUIRE(card.has_value());
  REQUIRE(std::get<StringObject>(*card).as_int().value() == 2);

  auto removed = run("SREM team bob nobody");
  REQUIRE(removed.has_value());
  REQUIRE(std::get<StringObject>(*removed).as_int().value() == 1);

  auto members = run("SMEMBERS team");
  REQUIRE(members.has_value());
  const auto& member_values = std::get<ListObject>(*members).values;
  REQUIRE(member_values.size() == 1);
  REQUIRE(member_values[0].to_string() == "alice");

  auto pop_one = run("SPOP team");
  REQUIRE(pop_one.has_value());
  REQUIRE(std::get<StringObject>(*pop_one).to_string() == "alice");

  auto pop_empty = run("SPOP team");
  REQUIRE_FALSE(pop_empty.has_value());
}

TEST_CASE("Store executes regular set random and move commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  REQUIRE(run("SADD bag a b").has_value());

  auto rand_distinct = run("SRANDMEMBER bag 5");
  REQUIRE(rand_distinct.has_value());
  const auto& distinct_values = std::get<ListObject>(*rand_distinct).values;
  REQUIRE(distinct_values.size() == 2);

  auto rand_repeat = run("SRANDMEMBER bag -5");
  REQUIRE(rand_repeat.has_value());
  const auto& repeat_values = std::get<ListObject>(*rand_repeat).values;
  REQUIRE(repeat_values.size() == 5);
  for (const auto& v : repeat_values)
  {
    REQUIRE((v.to_string() == "a" || v.to_string() == "b"));
  }

  auto moved = run("SMOVE bag out a");
  REQUIRE(moved.has_value());
  REQUIRE(std::get<StringObject>(*moved).as_int().value() == 1);

  auto moved_missing = run("SMOVE bag out a");
  REQUIRE(moved_missing.has_value());
  REQUIRE(std::get<StringObject>(*moved_missing).as_int().value() == 0);
}

TEST_CASE("Store executes regular set set-ops")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    const auto& cmd = std::get<ParsedCommand>(parsed);
    auto result = store.execute(cmd);
    if (cmd.pipe_store_key.has_value() && result.has_value())
    {
      store.apply_set(*cmd.pipe_store_key, *result);
    }
    return result;
  };

  REQUIRE(run("SADD s1 a b c").has_value());
  REQUIRE(run("SADD s2 b c d").has_value());

  auto union_out = run("SUNION s1 s2");
  REQUIRE(union_out.has_value());
  REQUIRE(std::get<ListObject>(*union_out).values.size() == 4);

  auto inter_out = run("SINTER s1 s2");
  REQUIRE(inter_out.has_value());
  const auto& inter_values = std::get<ListObject>(*inter_out).values;
  REQUIRE(inter_values.size() == 2);
  REQUIRE(inter_values[0].to_string() == "b");
  REQUIRE(inter_values[1].to_string() == "c");

  auto diff_out = run("SDIFF s2 s1");
  REQUIRE(diff_out.has_value());
  const auto& diff_values = std::get<ListObject>(*diff_out).values;
  REQUIRE(diff_values.size() == 1);
  REQUIRE(diff_values[0].to_string() == "d");

  auto inter_card = run("SINTERCARD 2 s1 s2");
  REQUIRE(inter_card.has_value());
  REQUIRE(std::get<StringObject>(*inter_card).as_int().value() == 2);

  auto inter_card_limited = run("SINTERCARD 2 s1 s2 LIMIT 1");
  REQUIRE(inter_card_limited.has_value());
  REQUIRE(std::get<StringObject>(*inter_card_limited).as_int().value() == 1);

  auto stored_union = run("SUNION s1 s2 |> su");
  REQUIRE(stored_union.has_value());
  REQUIRE(std::get<ListObject>(*stored_union).values.size() == 4);

  auto stored_inter = run("SINTER s1 s2 |> si");
  REQUIRE(stored_inter.has_value());
  REQUIRE(std::get<ListObject>(*stored_inter).values.size() == 2);

  auto stored_diff = run("SDIFF s1 s2 |> sd");
  REQUIRE(stored_diff.has_value());
  REQUIRE(std::get<ListObject>(*stored_diff).values.size() == 1);

  auto stored_union_len = run("LLEN su");
  REQUIRE(stored_union_len.has_value());
  REQUIRE(std::get<StringObject>(*stored_union_len).as_int().value() == 4);

  auto stored_inter_len = run("LLEN si");
  REQUIRE(stored_inter_len.has_value());
  REQUIRE(std::get<StringObject>(*stored_inter_len).as_int().value() == 2);

  auto stored_diff_len = run("LLEN sd");
  REQUIRE(stored_diff_len.has_value());
  REQUIRE(std::get<StringObject>(*stored_diff_len).as_int().value() == 1);
}

TEST_CASE("Store executes hash core and inspection commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto created = run("HSET profile name alice age 30");
  REQUIRE(created.has_value());
  REQUIRE(std::get<StringObject>(*created).as_int().value() == 2);

  auto updated = run("HSET profile name bob");
  REQUIRE(updated.has_value());
  REQUIRE(std::get<StringObject>(*updated).as_int().value() == 0);

  auto hget = run("HGET profile name");
  REQUIRE(hget.has_value());
  REQUIRE(std::get<StringObject>(*hget).to_string() == "bob");

  auto hmget = run("HMGET profile name age missing");
  REQUIRE(hmget.has_value());
  const auto& hmget_values = std::get<ListObject>(*hmget).values;
  REQUIRE(hmget_values.size() == 3);
  REQUIRE(hmget_values[0].to_string() == "bob");
  REQUIRE(hmget_values[1].to_string() == "30");
  REQUIRE(hmget_values[2].to_string() == "nil");

  auto hmget_missing = run("HMGET absent one two");
  REQUIRE(hmget_missing.has_value());
  const auto& hmget_missing_values = std::get<ListObject>(*hmget_missing).values;
  REQUIRE(hmget_missing_values.size() == 2);
  REQUIRE(hmget_missing_values[0].to_string() == "nil");
  REQUIRE(hmget_missing_values[1].to_string() == "nil");

  auto hexists = run("HEXISTS profile age");
  REQUIRE(hexists.has_value());
  REQUIRE(std::get<StringObject>(*hexists).as_int().value() == 1);

  auto hlen = run("HLEN profile");
  REQUIRE(hlen.has_value());
  REQUIRE(std::get<StringObject>(*hlen).as_int().value() == 2);

  auto hkeys = run("HKEYS profile");
  REQUIRE(hkeys.has_value());
  const auto& hkeys_values = std::get<ListObject>(*hkeys).values;
  REQUIRE(hkeys_values.size() == 2);
  REQUIRE(hkeys_values[0].to_string() == "age");
  REQUIRE(hkeys_values[1].to_string() == "name");

  auto hvals = run("HVALS profile");
  REQUIRE(hvals.has_value());
  const auto& hvals_values = std::get<ListObject>(*hvals).values;
  REQUIRE(hvals_values.size() == 2);
  REQUIRE(hvals_values[0].to_string() == "30");
  REQUIRE(hvals_values[1].to_string() == "bob");

  auto hgetall = run("HGETALL profile");
  REQUIRE(hgetall.has_value());
  const auto& all_values = std::get<ListObject>(*hgetall).values;
  REQUIRE(all_values.size() == 4);
  REQUIRE(all_values[0].to_string() == "age");
  REQUIRE(all_values[1].to_string() == "30");
  REQUIRE(all_values[2].to_string() == "name");
  REQUIRE(all_values[3].to_string() == "bob");

  auto hsetnx_existing = run("HSETNX profile age 99");
  REQUIRE(hsetnx_existing.has_value());
  REQUIRE(std::get<StringObject>(*hsetnx_existing).as_int().value() == 0);
  REQUIRE(std::get<StringObject>(*run("HGET profile age")).to_string() == "30");

  auto hsetnx_new = run("HSETNX profile city nyc");
  REQUIRE(hsetnx_new.has_value());
  REQUIRE(std::get<StringObject>(*hsetnx_new).as_int().value() == 1);
  REQUIRE(std::get<StringObject>(*run("HGET profile city")).to_string() == "nyc");
}

TEST_CASE("Store executes hash numeric, deletion, and random commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto inc1 = run("HINCRBY counters hits 5");
  REQUIRE(inc1.has_value());
  REQUIRE(std::get<StringObject>(*inc1).as_int().value() == 5);

  auto inc2 = run("HINCRBY counters hits -2");
  REQUIRE(inc2.has_value());
  REQUIRE(std::get<StringObject>(*inc2).as_int().value() == 3);

  REQUIRE(run("HSET counters label text").has_value());
  auto bad_inc = run("HINCRBY counters label 1");
  REQUIRE_FALSE(bad_inc.has_value());

  REQUIRE(run("HSET bag a 1 b 2 c 3").has_value());
  auto removed = run("HDEL bag b missing");
  REQUIRE(removed.has_value());
  REQUIRE(std::get<StringObject>(*removed).as_int().value() == 1);

  auto single = run("HRANDFIELD bag");
  REQUIRE(single.has_value());
  const auto single_field = std::get<StringObject>(*single).to_string();
  REQUIRE((single_field == "a" || single_field == "c"));

  auto missing_single = run("HRANDFIELD none");
  REQUIRE_FALSE(missing_single.has_value());

  auto missing_multi = run("HRANDFIELD none 2");
  REQUIRE(missing_multi.has_value());
  REQUIRE(std::get<ListObject>(*missing_multi).values.empty());

  auto distinct = run("HRANDFIELD bag 5");
  REQUIRE(distinct.has_value());
  const auto& distinct_values = std::get<ListObject>(*distinct).values;
  REQUIRE(distinct_values.size() == 2);

  auto repeat = run("HRANDFIELD bag -5");
  REQUIRE(repeat.has_value());
  const auto& repeat_values = std::get<ListObject>(*repeat).values;
  REQUIRE(repeat_values.size() == 5);
  for (const auto& v : repeat_values)
  {
    REQUIRE((v.to_string() == "a" || v.to_string() == "c"));
  }

  auto with_values = run("HRANDFIELD bag 5 WITHVALUES");
  REQUIRE(with_values.has_value());
  const auto& pairs = std::get<ListObject>(*with_values).values;
  REQUIRE(pairs.size() == 4);
  for (std::size_t i = 0; i < pairs.size(); i += 2)
  {
    const auto field = pairs[i].to_string();
    const auto value = pairs[i + 1].to_string();
    REQUIRE((field == "a" || field == "c"));
    REQUIRE((value == "1" || value == "3"));
  }
}

TEST_CASE("Store executes bloom filter reserve/add/exists commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto reserve = run("BFRESERVE seen 0.01 1000");
  REQUIRE(reserve.has_value());
  REQUIRE(std::get<StringObject>(*reserve).to_string() == "OK");

  auto add_first = run("BFADD seen alice");
  REQUIRE(add_first.has_value());
  REQUIRE(std::get<StringObject>(*add_first).as_int().value() == 1);

  auto add_again = run("BFADD seen alice");
  REQUIRE(add_again.has_value());
  REQUIRE(std::get<StringObject>(*add_again).as_int().value() == 0);

  auto exists = run("BFEXISTS seen alice");
  REQUIRE(exists.has_value());
  REQUIRE(std::get<StringObject>(*exists).as_int().value() == 1);

  auto missing = run("BFEXISTS seen nobody");
  REQUIRE(missing.has_value());
  REQUIRE(std::get<StringObject>(*missing).as_int().value() == 0);
}

TEST_CASE("Store executes bloom filter multi and info commands")
{
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto madd = run("BFMADD seen a b a");
  REQUIRE(madd.has_value());
  const auto& madd_values = std::get<ListObject>(*madd).values;
  REQUIRE(madd_values.size() == 3);
  REQUIRE(madd_values[0].as_int().value() == 1);
  REQUIRE(madd_values[1].as_int().value() == 1);
  REQUIRE(madd_values[2].as_int().value() == 0);

  auto mexists = run("BFMEXISTS seen a b c");
  REQUIRE(mexists.has_value());
  const auto& mexists_values = std::get<ListObject>(*mexists).values;
  REQUIRE(mexists_values.size() == 3);
  REQUIRE(mexists_values[0].as_int().value() == 1);
  REQUIRE(mexists_values[1].as_int().value() == 1);
  REQUIRE((mexists_values[2].as_int().value() == 0
      || mexists_values[2].as_int().value() == 1));

  auto info = run("BFINFO seen");
  REQUIRE(info.has_value());
  const auto& info_values = std::get<ListObject>(*info).values;
  REQUIRE(info_values.size() == 14);
  REQUIRE(info_values[0].to_string() == "capacity");
  REQUIRE(info_values[2].to_string() == "size_bits");
  REQUIRE(info_values[4].to_string() == "size_bytes");
  REQUIRE(info_values[6].to_string() == "hashes");
  REQUIRE(info_values[8].to_string() == "insertions");
  REQUIRE(info_values[10].to_string() == "target_false_positive_rate");
  REQUIRE(info_values[12].to_string() == "estimated_false_positive_rate");
}
