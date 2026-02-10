#include <catch2/catch_test_macros.hpp>

#include "commands/command_catalog.h"
#include "commands/command_parser.h"
#include "store.h"

#include <string_view>
#include <variant>

TEST_CASE("Store apply_set and queries with StoreValue") {
  Store store;

  REQUIRE(store.query_size() == 0);
  REQUIRE(store.apply_set("name", StoreValue{StringObject::from("zest")}));
  REQUIRE(store.apply_set("count", StoreValue{StringObject::from(7)}));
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

TEST_CASE("StringObject preserves exact quoted input") {
  const auto with_leading_zeroes = StringObject::from("001");
  REQUIRE(with_leading_zeroes.encoding == StringObject::Encoding::Int);
  REQUIRE(with_leading_zeroes.as_int().value() == 1);
  REQUIRE(with_leading_zeroes.to_string() == "001");
}

TEST_CASE("Store query_get returns variant value") {
  Store store;
  REQUIRE(store.apply_set("k", StoreValue{StringObject::from(13)}));

  auto value = store.query_get("k");
  REQUIRE(value.has_value());
  REQUIRE(std::holds_alternative<StringObject>(*value));
  REQUIRE(std::get<StringObject>(*value).as_int().value() == 13);

  REQUIRE_FALSE(store.query_get("missing").has_value());
}

TEST_CASE("Store apply_set returns false when value does not change") {
  Store store;

  REQUIRE(store.apply_set("k", StoreValue{StringObject::from(5)}));
  REQUIRE_FALSE(store.apply_set("k", StoreValue{StringObject::from(5)}));
  REQUIRE(store.apply_set("k", StoreValue{StringObject::from(6)}));
  REQUIRE(store.query_get("k").value().index() == 0);
  REQUIRE(std::get<StringObject>(*store.query_get("k")).as_int().value() == 6);
}

TEST_CASE("Store apply_set detects exact input changes for numeric strings") {
  Store store;

  REQUIRE(store.apply_set("k", StoreValue{StringObject::from("001")}));
  REQUIRE(store.apply_set("k", StoreValue{StringObject::from("1")}));
  REQUIRE(std::get<StringObject>(*store.query_get("k")).to_string() == "1");
}

TEST_CASE("Store apply_incrby mutates integer values") {
  Store store;

  auto created = store.apply_incrby("score", 10);
  REQUIRE(created.has_value());
  REQUIRE(created.value() == 10);
  REQUIRE(std::get<StringObject>(*store.query_get("score")).as_int().value() ==
          10);

  auto updated = store.apply_incrby("score", -3);
  REQUIRE(updated.has_value());
  REQUIRE(updated.value() == 7);
  REQUIRE(std::get<StringObject>(*store.query_get("score")).as_int().value() ==
          7);

  REQUIRE(store.apply_set("name", StoreValue{StringObject::from("text")}));
  auto invalid = store.apply_incrby("name", 1);
  REQUIRE_FALSE(invalid.has_value());
}

TEST_CASE("Store delete and clear mutate keyspace") {
  Store store;
  REQUIRE(store.apply_set("a", StoreValue{StringObject::from(1)}));
  REQUIRE(store.apply_set("b", StoreValue{StringObject::from("two")}));

  REQUIRE(store.query_size() == 2);

  REQUIRE(store.apply_delete("a"));
  REQUIRE_FALSE(store.apply_delete("a"));
  REQUIRE_FALSE(store.query_exists("a"));
  REQUIRE(store.query_size() == 1);

  store.apply_clear();
  REQUIRE(store.query_size() == 0);
  REQUIRE_FALSE(store.query_exists("b"));
}

TEST_CASE("Store executes Redis-like list commands") {
  CommandRegistry registry;
  REQUIRE(register_builtin_commands(registry));
  CommandParser parser(registry);
  Store store;

  auto run = [&](std::string_view line) -> std::optional<StoreValue> {
    auto parsed = parser.parse(line);
    REQUIRE(std::holds_alternative<ParsedCommand>(parsed));
    return store.execute(std::get<ParsedCommand>(parsed));
  };

  auto len1 = run("RPUSH fruits \"apple\"");
  REQUIRE(len1.has_value());
  REQUIRE(std::get<StringObject>(*len1).as_int().value() == 1);

  auto len2 = run("RPUSH fruits \"banana\"");
  REQUIRE(len2.has_value());
  REQUIRE(std::get<StringObject>(*len2).as_int().value() == 2);

  auto len3 = run("LPUSH fruits \"mango\"");
  REQUIRE(len3.has_value());
  REQUIRE(std::get<StringObject>(*len3).as_int().value() == 3);

  auto all = run("LRANGE fruits \"0\" \"-1\"");
  REQUIRE(all.has_value());
  const auto &values = std::get<ListObject>(*all).values;
  REQUIRE(values.size() == 3);
  REQUIRE(values[0].to_string() == "mango");
  REQUIRE(values[1].to_string() == "apple");
  REQUIRE(values[2].to_string() == "banana");

  auto popped = run("LPOP fruits");
  REQUIRE(popped.has_value());
  REQUIRE(std::get<StringObject>(*popped).to_string() == "mango");

  auto last = run("LRANGE fruits \"0\" \"-1\"");
  REQUIRE(last.has_value());
  const auto &remaining = std::get<ListObject>(*last).values;
  REQUIRE(remaining.size() == 2);
  REQUIRE(remaining[0].to_string() == "apple");
  REQUIRE(remaining[1].to_string() == "banana");
}
