#include "store_value.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

bool operator==(const StringObject& lhs, const StringObject& rhs)
{
  return lhs.encoding == rhs.encoding && lhs.data == rhs.data && lhs.exact_input == rhs.exact_input;
}

bool operator==(const ListObject& lhs, const ListObject& rhs)
{
  return lhs.values == rhs.values;
}

bool operator==(const SortedSetObject& lhs, const SortedSetObject& rhs)
{
  if (lhs.values.cardinality() != rhs.values.cardinality())
  {
    return false;
  }

  const auto lhs_items = lhs.values.range_by_rank(0, -1);
  const auto rhs_items = rhs.values.range_by_rank(0, -1);
  if (lhs_items.size() != rhs_items.size())
  {
    return false;
  }

  for (std::size_t i = 0; i < lhs_items.size(); ++i)
  {
    if (lhs_items[i].item != rhs_items[i].item || lhs_items[i].score != rhs_items[i].score)
    {
      return false;
    }
  }

  return true;
}

bool operator==(const SetObject& lhs, const SetObject& rhs)
{
  return lhs.values == rhs.values;
}

bool operator==(const HashObject& lhs, const HashObject& rhs)
{
  return lhs.values == rhs.values;
}

bool operator==(const BloomFilterObject& lhs, const BloomFilterObject& rhs)
{
  return lhs.values == rhs.values;
}

StringObject StringObject::from(std::string_view s)
{
  int64_t n;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), n);

  if (ec == std::errc { } && ptr == s.data() + s.size())
  {
    return { Encoding::Int, n, std::string(s) };
  }

  std::string owned(s);
  return { Encoding::Str, std::move(owned), std::string(s) };
}

StringObject StringObject::from(int64_t n)
{
  return { Encoding::Int, n, std::nullopt };
}

std::string StringObject::to_string() const
{
  if (exact_input)
  {
    return *exact_input;
  }

  if (const auto* n = std::get_if<int64_t>(&data))
  {
    return std::to_string(*n);
  }
  return std::get<std::string>(data);
}

std::optional<int64_t> StringObject::as_int() const
{
  if (const auto* n = std::get_if<int64_t>(&data))
  {
    return *n;
  }
  return std::nullopt;
}
