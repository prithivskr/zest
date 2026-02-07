#include "store.h"

#include <utility>

bool Store::apply_set(std::string_view key, Value value) {
  const Key normalized_key(key);
  auto it = values_.find(normalized_key);

  if (it == values_.end()) {
    values_.emplace(normalized_key, std::move(value));
    return true;
  }

  if (it->second == value) {
    return false;
  }

  it->second = std::move(value);
  return true;
}

bool Store::apply_set(std::string_view key, std::string value) {
  return apply_set(key, Value(std::move(value)));
}

bool Store::apply_set(std::string_view key, const char *value) {
  return apply_set(key, Value(std::string(value)));
}

bool Store::apply_set(std::string_view key, int value) {
  return apply_set(key, Value(value));
}

bool Store::apply_set(std::string_view key, double value) {
  return apply_set(key, Value(value));
}

bool Store::apply_delete(std::string_view key) {
  return values_.erase(std::string(key)) > 0;
}

void Store::apply_clear() { values_.clear(); }
