#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

class BloomFilter
{
  public:
  BloomFilter(std::size_t expected_insertions = 1024,
      double false_positive_rate = 0.01);
  static BloomFilter from_raw(std::size_t bit_count, std::size_t hash_count,
      std::vector<std::uint64_t> words, std::size_t insertions = 0,
      std::size_t expected_insertions = 1,
      double target_false_positive_rate = 0.01);

  bool add(std::string_view value);
  bool possibly_contains(std::string_view value) const;

  void clear();

  std::size_t bit_count() const;
  std::size_t hash_count() const;
  std::size_t byte_count() const;
  std::size_t insertions() const;
  std::size_t expected_insertions() const;
  double target_false_positive_rate() const;
  const std::vector<std::uint64_t>& words() const;

  double estimated_false_positive_rate() const;
  bool operator==(const BloomFilter& other) const = default;

  private:
  std::vector<std::uint64_t> words_;
  std::size_t bit_count_ = 0;
  std::size_t hash_count_ = 0;
  std::size_t insertions_ = 0;
  std::size_t expected_insertions_ = 0;
  double target_false_positive_rate_ = 0.01;

  static std::size_t optimal_bit_count(std::size_t expected_insertions,
      double false_positive_rate);
  static std::size_t optimal_hash_count(std::size_t bit_count,
      std::size_t expected_insertions);

  static std::uint64_t mix64(std::uint64_t value);
  static std::uint64_t seeded_hash(std::string_view value, std::uint64_t seed);
};
