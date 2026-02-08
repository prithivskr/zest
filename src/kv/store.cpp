#include "store.h"

#include <utility>

bool Store::apply_set(std::string_view key, Value value) {
  auto it = values_.find(key);

  if (it == values_.end()) {
    values_.emplace(std::string(key), std::move(value));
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
  auto it = values_.find(key);
  if (it == values_.end()) {
    return false;
  }

  values_.erase(it);
  return true;
}

void Store::apply_clear() { values_.clear(); }

std::optional<Store::Value> Store::query_get(std::string_view key) const {
  auto it = values_.find(key);
  if (it == values_.end()) {
    return std::nullopt;
  }

  return it->second;
}

std::optional<std::string> Store::query_get_string(std::string_view key) const {
  return query_get<std::string>(key);
}

std::optional<int> Store::query_get_int(std::string_view key) const {
  return query_get<int>(key);
}

std::optional<double> Store::query_get_double(std::string_view key) const {
  return query_get<double>(key);
}

bool Store::query_exists(std::string_view key) const {
  return values_.find(key) != values_.end();
}

std::size_t Store::query_size() const { return values_.size(); }
