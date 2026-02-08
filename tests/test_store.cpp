#include <catch2/catch_test_macros.hpp>

#include "store.h"

#include <string_view>
#include <variant>

TEST_CASE("Store apply_set and scalar queries") {
  Store store;

  REQUIRE(store.query_size() == 0);
  REQUIRE(store.apply_set("name", "zest"));
  REQUIRE(store.apply_set("count", 7));
  REQUIRE(store.apply_set("ratio", 1.25));
  REQUIRE(store.query_size() == 3);

  REQUIRE(store.query_get_string("name").value() == "zest");
  REQUIRE(store.query_get_int("count").value() == 7);
  REQUIRE(store.query_get_double("ratio").value() == 1.25);

  REQUIRE(store.query_exists("name"));
  REQUIRE_FALSE(store.query_exists("missing"));
}

TEST_CASE("Store templated apply_set and query_get") {
  Store store;

  REQUIRE(store.apply_set<std::string>("s", "hello"));
  REQUIRE(store.apply_set<int>("i", 42));
  REQUIRE(store.apply_set<double>("d", 3.5));

  REQUIRE(store.query_get<std::string>("s").value() == "hello");
  REQUIRE(store.query_get<int>("i").value() == 42);
  REQUIRE(store.query_get<double>("d").value() == 3.5);

  std::string_view k = "i";
  REQUIRE(store.query_get<int>(k).value() == 42);
}

TEST_CASE("Store query_get returns variant value") {
  Store store;
  REQUIRE(store.apply_set("k", 13));

  auto value = store.query_get("k");
  REQUIRE(value.has_value());
  REQUIRE(std::holds_alternative<int>(*value));
  REQUIRE(std::get<int>(*value) == 13);

  REQUIRE_FALSE(store.query_get("missing").has_value());
}

TEST_CASE("Store type mismatches return nullopt for typed queries") {
  Store store;
  REQUIRE(store.apply_set("key", "text"));

  REQUIRE_FALSE(store.query_get_int("key").has_value());
  REQUIRE_FALSE(store.query_get_double("key").has_value());
  REQUIRE_FALSE(store.query_get<int>("key").has_value());
  REQUIRE_FALSE(store.query_get<double>("key").has_value());
}

TEST_CASE("Store apply_set returns false when value does not change") {
  Store store;

  REQUIRE(store.apply_set("k", 5));
  REQUIRE_FALSE(store.apply_set("k", 5));
  REQUIRE(store.apply_set("k", 6));
  REQUIRE(store.query_get_int("k").value() == 6);
}

TEST_CASE("Store delete and clear mutate keyspace") {
  Store store;
  REQUIRE(store.apply_set("a", 1));
  REQUIRE(store.apply_set("b", "two"));

  REQUIRE(store.query_size() == 2);

  REQUIRE(store.apply_delete("a"));
  REQUIRE_FALSE(store.apply_delete("a"));
  REQUIRE_FALSE(store.query_exists("a"));
  REQUIRE(store.query_size() == 1);

  store.apply_clear();
  REQUIRE(store.query_size() == 0);
  REQUIRE_FALSE(store.query_exists("b"));
}
