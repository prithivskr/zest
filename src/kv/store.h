#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>

class Store {
public:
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

private:
  std::unordered_map<Key, Value> values_;
};
