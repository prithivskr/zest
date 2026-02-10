#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

struct StringObject {
  enum class Encoding {
    Int,
    Str
  };

  Encoding encoding;
  std::variant<int64_t, std::string> data;
  std::optional<std::string> exact_input;

  static StringObject from(std::string_view s);
  static StringObject from(int64_t n);

  std::string to_string() const;

  std::optional<int64_t> as_int() const;
};

bool operator==(const StringObject &lhs, const StringObject &rhs);

struct ListObject {
  std::deque<StringObject> values;
};

bool operator==(const ListObject &lhs, const ListObject &rhs);

using StoreValue = std::variant<StringObject, ListObject>;
