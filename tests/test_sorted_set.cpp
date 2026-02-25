#include <catch2/catch_test_macros.hpp>

#include "sorted_set.h"

static std::vector<std::string>
items_only(const std::vector<SortedSet::Item>& items)
{
    std::vector<std::string> out;
    out.reserve(items.size());

    for (const auto& it : items)
    {
        out.push_back(it.item);
    }

    return out;
}

TEST_CASE("SortedSet add/score/cardinality semantics")
{
    SortedSet z;
    REQUIRE(z.cardinality() == 0);

    REQUIRE(z.add("a", 1.0));
    REQUIRE(z.cardinality() == 1);
    REQUIRE(z.score("a").value() == 1.0);

    REQUIRE_FALSE(z.add("a", 1.0));
    REQUIRE(z.cardinality() == 1);
    REQUIRE(z.score("a").value() == 1.0);

    REQUIRE_FALSE(z.add("a", 2.0));
    REQUIRE(z.cardinality() == 1);
    REQUIRE(z.score("a").value() == 2.0);
}

TEST_CASE("SortedSet rank ordering uses score then member for ties")
{
    SortedSet z;
    z.add("b", 1.0);
    z.add("a", 1.0);
    z.add("c", 0.5);
    z.add("d", 2.0);

    REQUIRE(z.rank("c").value() == 0);
    REQUIRE(z.rank("a").value() == 1);
    REQUIRE(z.rank("b").value() == 2);
    REQUIRE(z.rank("d").value() == 3);
}

TEST_CASE("SortedSet range_by_rank supports negative indices, offset/count, "
          "reverse")
{
    SortedSet z;
    z.add("b", 1.0);
    z.add("a", 1.0);
    z.add("c", 0.5);
    z.add("d", 2.0);

    REQUIRE(items_only(z.range_by_rank(0, -1)) == std::vector<std::string> { "c", "a", "b", "d" });
    REQUIRE(items_only(z.range_by_rank(0, 1)) == std::vector<std::string> { "c", "a" });
    REQUIRE(items_only(z.range_by_rank(-2, -1)) == std::vector<std::string> { "b", "d" });

    REQUIRE(items_only(z.range_by_rank(0, -1, 0, 100, true)) == std::vector<std::string> { "d", "b", "a", "c" });

    REQUIRE(items_only(z.range_by_rank(0, -1, 1, 2)) == std::vector<std::string> { "a", "b" });
}

TEST_CASE("SortedSet range_by_score and count are inclusive and support "
          "offset/count/reverse")
{
    SortedSet z;
    z.add("b", 1.0);
    z.add("a", 1.0);
    z.add("c", 0.5);
    z.add("d", 2.0);

    REQUIRE(z.count({ 1.0, 1.0 }) == 2);
    REQUIRE(z.count({ 0.0, 0.49 }) == 0);

    REQUIRE(items_only(z.range_by_score({ 1.0, 2.0 })) == std::vector<std::string> { "a", "b", "d" });
    REQUIRE(items_only(z.range_by_score({ 1.0, 2.0 }, 1)) == std::vector<std::string> { "b", "d" });
    REQUIRE(items_only(z.range_by_score({ 1.0, 2.0 }, 0, 2)) == std::vector<std::string> { "a", "b" });

    REQUIRE(items_only(z.range_by_score({ 1.0, 2.0 }, 0, 100, true)) == std::vector<std::string> { "d", "b", "a" });
}

TEST_CASE("SortedSet increment updates score and ordering")
{
    SortedSet z;
    z.add("a", 1.0);
    z.add("b", 2.0);

    REQUIRE(z.increment("c", 5.0) == 5.0);
    REQUIRE(z.score("c").value() == 5.0);

    REQUIRE(z.increment("a", 10.0) == 11.0);
    REQUIRE(z.score("a").value() == 11.0);

    REQUIRE(items_only(z.range_by_rank(0, -1)) == std::vector<std::string> { "b", "c", "a" });
}

TEST_CASE("SortedSet remove updates cardinality and lookups")
{
    SortedSet z;
    z.add("a", 1.0);
    z.add("b", 2.0);

    REQUIRE(z.remove("a"));
    REQUIRE_FALSE(z.remove("a"));
    REQUIRE(z.cardinality() == 1);

    REQUIRE_FALSE(z.score("a").has_value());
    REQUIRE_FALSE(z.rank("a").has_value());

    REQUIRE(items_only(z.range_by_rank(0, -1)) == std::vector<std::string> { "b" });
}
