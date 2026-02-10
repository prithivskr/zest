#include "store.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

std::optional<Store::Value> Store::execute(const Command &command) {
  auto get_string_arg = [&](std::size_t idx) -> const StringObject * {
    if (idx >= command.arguments.size()) {
      return nullptr;
    }
    return std::get_if<StringObject>(&command.arguments[idx].value);
  };
  auto get_identifier_arg = [&](std::size_t idx) -> const IdentifierObject * {
    if (idx >= command.arguments.size()) {
      return nullptr;
    }
    return std::get_if<IdentifierObject>(&command.arguments[idx].value);
  };

  switch (command.type) {
  case CommandType::Set: {
    const auto *key = get_identifier_arg(0);
    const auto *value = get_string_arg(1);
    if (!key || !value) {
      return std::nullopt;
    }
    apply_set(key->to_string(), StoreValue{*value});
    return StoreValue{*value};
  }
  case CommandType::Get: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }
    return query_get(key->to_string());
  }
  case CommandType::Del: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }
    apply_delete(key->to_string());
    return std::nullopt;
  }
  case CommandType::Clear: {
    apply_clear();
    return std::nullopt;
  }
  case CommandType::Incr: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }
    auto result = apply_incrby(key->to_string(), 1);
    if (!result) {
      return std::nullopt;
    }
    return StoreValue{StringObject::from(*result)};
  }
  case CommandType::IncrBy: {
    const auto *key = get_identifier_arg(0);
    const auto *delta_obj = get_string_arg(1);
    if (!key || !delta_obj) {
      return std::nullopt;
    }
    auto delta = delta_obj->as_int();
    if (!delta) {
      return std::nullopt;
    }
    auto result = apply_incrby(key->to_string(), *delta);
    if (!result) {
      return std::nullopt;
    }
    return StoreValue{StringObject::from(*result)};
  }
  case CommandType::Replay:
    return std::nullopt;
  case CommandType::Unknown:
    return std::nullopt;
  }

  return std::nullopt;
}

std::vector<std::optional<Store::Value>>
Store::execute(const std::vector<Command> &commands) {
  std::vector<std::optional<Store::Value>> results;
  results.reserve(commands.size());

  for (const auto &cmd : commands) {
    results.push_back(execute(cmd));
  }

  return results;
}
