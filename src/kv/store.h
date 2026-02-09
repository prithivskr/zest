#pragma once

#include "commands/command_models.h"
#include "common/transparent_string.h"

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>

class Store {
public:
  using CommandInput = Command;
  using Key = std::string;
  using Value = std::variant<std::string, int, double>;
  template <typename T>
  using IsSupportedType =
      std::disjunction<std::is_same<std::decay_t<T>, std::string>,
                       std::is_same<std::decay_t<T>, int>,
                       std::is_same<std::decay_t<T>, double>>;

  bool apply_set(std::string_view key, Value value);

  template <typename T, typename = std::enable_if_t<IsSupportedType<T>::value>>
  bool apply_set(std::string_view key, T &&value) {
    return apply_set(key, Value(std::forward<T>(value)));
  }

  bool apply_set(std::string_view key, std::string value);
  bool apply_set(std::string_view key, const char *value);
  bool apply_set(std::string_view key, int value);
  bool apply_set(std::string_view key, double value);

  bool apply_delete(std::string_view key);
  void apply_clear();

  std::optional<Value> query_get(std::string_view key) const;

  template <typename T, typename = std::enable_if_t<IsSupportedType<T>::value>>
  std::optional<std::decay_t<T>> query_get(std::string_view key) const {
    auto value = query_get(key);
    if (!value) {
      return std::nullopt;
    }

    using DecayedType = std::decay_t<T>;
    if (const auto *typed = std::get_if<DecayedType>(&(*value))) {
      return *typed;
    }

    return std::nullopt;
  }

  std::optional<std::string> query_get_string(std::string_view key) const;
  std::optional<int> query_get_int(std::string_view key) const;
  std::optional<double> query_get_double(std::string_view key) const;

  bool query_exists(std::string_view key) const;
  std::size_t query_size() const;

private:
  std::unordered_map<Key, Value, zest::TransparentStringHash,
                     zest::TransparentStringEqual>
      values_;
};
