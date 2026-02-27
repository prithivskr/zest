#include <catch2/catch_test_macros.hpp>

#include "bloom_filter.h"

#include <string>

TEST_CASE("BloomFilter computes a valid shape")
{
  BloomFilter filter(1000, 0.01);
  REQUIRE(filter.bit_count() > 0);
  REQUIRE(filter.hash_count() > 0);
  REQUIRE(filter.byte_count() > 0);
  REQUIRE(filter.insertions() == 0);
}

TEST_CASE("BloomFilter add/query semantics")
{
  BloomFilter filter(256, 0.01);

  REQUIRE_FALSE(filter.possibly_contains("alpha"));
  REQUIRE(filter.add("alpha"));
  REQUIRE(filter.possibly_contains("alpha"));
  REQUIRE(filter.insertions() == 1);

  REQUIRE_FALSE(filter.add("alpha"));
  REQUIRE(filter.possibly_contains("alpha"));
  REQUIRE(filter.insertions() == 2);
}

TEST_CASE("BloomFilter has no false negatives and supports clear")
{
  BloomFilter filter(512, 0.005);

  for (int i = 0; i < 200; ++i)
  {
    filter.add("item-" + std::to_string(i));
  }

  for (int i = 0; i < 200; ++i)
  {
    REQUIRE(filter.possibly_contains("item-" + std::to_string(i)));
  }

  filter.clear();
  REQUIRE(filter.insertions() == 0);
  for (int i = 0; i < 200; ++i)
  {
    REQUIRE_FALSE(filter.possibly_contains("item-" + std::to_string(i)));
  }
}

TEST_CASE("BloomFilter false positive rate stays bounded in a sampled run")
{
  BloomFilter filter(1000, 0.01);

  for (int i = 0; i < 1000; ++i)
  {
    filter.add("present-" + std::to_string(i));
  }

  int false_positives = 0;
  for (int i = 0; i < 1000; ++i)
  {
    if (filter.possibly_contains("absent-" + std::to_string(i)))
    {
      ++false_positives;
    }
  }

  REQUIRE(false_positives < 100);
  REQUIRE(filter.estimated_false_positive_rate() < 0.05);
}

TEST_CASE("BloomFilter normalizes invalid constructor values")
{
  BloomFilter filter_zero(0, 0.0);
  REQUIRE(filter_zero.bit_count() >= 64);
  REQUIRE(filter_zero.hash_count() >= 1);

  BloomFilter filter_bad_rate(32, 5.0);
  REQUIRE(filter_bad_rate.bit_count() > 0);
  REQUIRE(filter_bad_rate.hash_count() > 0);
}
