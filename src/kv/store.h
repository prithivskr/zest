#pragma once

#include <string>
#include <unordered_map>
#include <variant>

class Store {
public:
  using Key = std::string;
  using Value = std::variant<std::string, int, double>;

private:
  std::unordered_map<Key, Value> values_;
};
