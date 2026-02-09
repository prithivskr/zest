#include "store.h"

#include <cstdint>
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

std::optional<int64_t> Store::apply_incrby(std::string_view key,
                                           int64_t delta) {
  auto it = values_.find(key);
  if (it == values_.end()) {
    const int64_t new_value = delta;
    values_.emplace(std::string(key),
                    StoreValue{StringObject::from(new_value)});
    return new_value;
  }

  auto *existing = std::get_if<StringObject>(&it->second);
  if (!existing) {
    return std::nullopt;
  }

  auto current = existing->as_int();
  if (!current) {
    return std::nullopt;
  }

  const int64_t updated = *current + delta;
  it->second = StoreValue{StringObject::from(updated)};
  return updated;
}

bool Store::query_exists(std::string_view key) const {
  return values_.find(key) != values_.end();
}

std::size_t Store::query_size() const { return values_.size(); }
