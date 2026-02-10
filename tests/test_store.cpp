#include <catch2/catch_test_macros.hpp>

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
