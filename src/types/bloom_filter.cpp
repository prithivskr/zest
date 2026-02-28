#include "bloom_filter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace
{
constexpr double kLn2 = 0.693147180559945309417232121458176568;
constexpr double kLn2Squared = kLn2 * kLn2;
constexpr std::uint64_t kHashSeed1 = 0x9E3779B97F4A7C15ULL;
constexpr std::uint64_t kHashSeed2 = 0xC2B2AE3D27D4EB4FULL;
} // namespace

BloomFilter::BloomFilter(std::size_t expected_insertions,
    double false_positive_rate)
{
  const std::size_t norm_inserts = std::max<std::size_t>(1, expected_insertions);
  const double norm_fp_rate = (false_positive_rate > 0.0 && false_positive_rate < 1.0)
      ? false_positive_rate
      : 0.01;
  expected_insertions_ = norm_inserts;
  target_false_positive_rate_ = norm_fp_rate;
  bit_count_ = optimal_bit_count(norm_inserts, norm_fp_rate);
  hash_count_ = optimal_hash_count(bit_count_, norm_inserts);
  words_.assign((bit_count_ + 63) / 64, 0);
}

BloomFilter BloomFilter::from_raw(std::size_t bit_count, std::size_t hash_count,
    std::vector<std::uint64_t> words, std::size_t insertions,
    std::size_t expected_insertions, double target_false_positive_rate)
{
  BloomFilter filter;
  filter.bit_count_ = std::max<std::size_t>(64, bit_count);
  filter.hash_count_ = std::max<std::size_t>(1, hash_count);
  filter.insertions_ = insertions;
  filter.expected_insertions_ = std::max<std::size_t>(1, expected_insertions);
  filter.target_false_positive_rate_ = (target_false_positive_rate > 0.0
                                           && target_false_positive_rate < 1.0)
      ? target_false_positive_rate
      : 0.01;

  const std::size_t required_words = (filter.bit_count_ + 63) / 64;
  if (words.size() < required_words)
  {
    words.resize(required_words, 0);
  }
  else if (words.size() > required_words)
  {
    words.resize(required_words);
  }
  filter.words_ = std::move(words);
  return filter;
}

bool BloomFilter::add(std::string_view value)
{
  std::uint64_t h1 = seeded_hash(value, kHashSeed1);
  std::uint64_t h2 = seeded_hash(value, kHashSeed2) | 1ULL;
  bool changed = false;

  for (std::size_t i = 0; i < hash_count_; ++i)
  {
    const std::size_t bit_index = static_cast<std::size_t>(
        (h1 + static_cast<std::uint64_t>(i) * h2) % bit_count_);
    const std::size_t word_index = bit_index >> 6;
    const std::uint64_t mask = 1ULL << (bit_index & 63ULL);

    if ((words_[word_index] & mask) == 0)
    {
      words_[word_index] |= mask;
      changed = true;
    }
  }

  ++insertions_;
  return changed;
}

bool BloomFilter::possibly_contains(std::string_view value) const
{
  const std::uint64_t h1 = seeded_hash(value, kHashSeed1);
  const std::uint64_t h2 = seeded_hash(value, kHashSeed2) | 1ULL;

  for (std::size_t i = 0; i < hash_count_; ++i)
  {
    const std::size_t bit_index = static_cast<std::size_t>(
        (h1 + static_cast<std::uint64_t>(i) * h2) % bit_count_);
    const std::size_t word_index = bit_index >> 6;
    const std::uint64_t mask = 1ULL << (bit_index & 63ULL);

    if ((words_[word_index] & mask) == 0)
    {
      return false;
    }
  }

  return true;
}

void BloomFilter::clear()
{
  std::fill(words_.begin(), words_.end(), 0);
  insertions_ = 0;
}

std::size_t BloomFilter::bit_count() const { return bit_count_; }

std::size_t BloomFilter::hash_count() const { return hash_count_; }

std::size_t BloomFilter::byte_count() const { return words_.size() * sizeof(std::uint64_t); }

std::size_t BloomFilter::insertions() const { return insertions_; }

std::size_t BloomFilter::expected_insertions() const
{
  return expected_insertions_;
}

double BloomFilter::target_false_positive_rate() const
{
  return target_false_positive_rate_;
}

const std::vector<std::uint64_t>& BloomFilter::words() const { return words_; }

double BloomFilter::estimated_false_positive_rate() const
{
  if (bit_count_ == 0)
  {
    return 1.0;
  }

  const double k = static_cast<double>(hash_count_);
  const double n = static_cast<double>(insertions_);
  const double m = static_cast<double>(bit_count_);
  const double fpr = std::pow(1.0 - std::exp(-k * n / m), k);
  return std::clamp(fpr, 0.0, 1.0);
}

std::size_t BloomFilter::optimal_bit_count(std::size_t expected_insertions,
    double false_positive_rate)
{
  const double p = (false_positive_rate > 0.0 && false_positive_rate < 1.0)
      ? false_positive_rate
      : 0.01;

  const double n = static_cast<double>(std::max<std::size_t>(1, expected_insertions));
  const double bits = std::ceil((-n * std::log(p)) / kLn2Squared);
  return std::max<std::size_t>(64, static_cast<std::size_t>(bits));
}

std::size_t BloomFilter::optimal_hash_count(std::size_t bit_count,
    std::size_t expected_insertions)
{
  const double m = static_cast<double>(std::max<std::size_t>(1, bit_count));
  const double n = static_cast<double>(std::max<std::size_t>(1, expected_insertions));
  const double hashes = std::round((m / n) * kLn2);
  return std::max<std::size_t>(1, static_cast<std::size_t>(hashes));
}

std::uint64_t BloomFilter::mix64(std::uint64_t value)
{
  value ^= value >> 30;
  value *= 0xBF58476D1CE4E5B9ULL;
  value ^= value >> 27;
  value *= 0x94D049BB133111EBULL;
  value ^= value >> 31;
  return value;
}

std::uint64_t BloomFilter::seeded_hash(std::string_view value,
    std::uint64_t seed)
{
  constexpr std::uint64_t kOffset = 14695981039346656037ULL;
  constexpr std::uint64_t kPrime = 1099511628211ULL;

  std::uint64_t hash = kOffset ^ seed;
  for (unsigned char ch : value)
  {
    hash ^= static_cast<std::uint64_t>(ch);
    hash *= kPrime;
  }

  return mix64(hash);
}
