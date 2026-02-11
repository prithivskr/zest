#include "store.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

std::optional<std::size_t> normalize_index(std::size_t len, int64_t index) {
  int64_t normalized = index;
  if (normalized < 0) {
    normalized += static_cast<int64_t>(len);
  }

  if (normalized < 0 || normalized >= static_cast<int64_t>(len)) {
    return std::nullopt;
  }

  return static_cast<std::size_t>(normalized);
}

std::optional<std::pair<std::size_t, std::size_t>>
normalize_range(std::size_t len, int64_t start, int64_t stop) {
  if (len == 0) {
    return std::nullopt;
  }

  int64_t normalized_start = start;
  int64_t normalized_stop = stop;

  if (normalized_start < 0) {
    normalized_start += static_cast<int64_t>(len);
  }
  if (normalized_stop < 0) {
    normalized_stop += static_cast<int64_t>(len);
  }

  if (normalized_start < 0) {
    normalized_start = 0;
  }
  if (normalized_stop < 0) {
    return std::nullopt;
  }
  if (normalized_start >= static_cast<int64_t>(len)) {
    return std::nullopt;
  }
  if (normalized_stop >= static_cast<int64_t>(len)) {
    normalized_stop = static_cast<int64_t>(len) - 1;
  }
  if (normalized_start > normalized_stop) {
    return std::nullopt;
  }

  return std::pair{static_cast<std::size_t>(normalized_start),
                   static_cast<std::size_t>(normalized_stop)};
}

std::optional<int64_t> as_int(const StringObject *obj) {
  if (!obj) {
    return std::nullopt;
  }
  return obj->as_int();
}

} // namespace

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
  auto get_or_create_list = [&](std::string_view key) -> ListObject * {
    auto it = values_.find(key);
    if (it == values_.end()) {
      auto [inserted_it, _] =
          values_.emplace(std::string(key), StoreValue{ListObject{}});
      return std::get_if<ListObject>(&inserted_it->second);
    }

    auto *list = std::get_if<ListObject>(&it->second);
    if (!list) {
      it->second = StoreValue{ListObject{}};
      list = std::get_if<ListObject>(&it->second);
    }

    return list;
  };
  auto get_list = [&](std::string_view key) -> ListObject * {
    auto it = values_.find(key);
    if (it == values_.end()) {
      return nullptr;
    }
    return std::get_if<ListObject>(&it->second);
  };
  auto get_list_const = [&](std::string_view key) -> const ListObject * {
    auto it = values_.find(key);
    if (it == values_.end()) {
      return nullptr;
    }
    return std::get_if<ListObject>(&it->second);
  };
  auto erase_if_list_empty = [&](std::string_view key) {
    auto it = values_.find(key);
    if (it == values_.end()) {
      return;
    }
    auto *list = std::get_if<ListObject>(&it->second);
    if (list && list->values.empty()) {
      values_.erase(it);
    }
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
  case CommandType::LPush: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }

    auto *list = get_or_create_list(key->to_string());
    if (!list) {
      return std::nullopt;
    }

    for (std::size_t i = 1; i < command.arguments.size(); ++i) {
      const auto *value = get_string_arg(i);
      if (!value) {
        return std::nullopt;
      }
      list->values.push_front(*value);
    }

    return StoreValue{
        StringObject::from(static_cast<int64_t>(list->values.size()))};
  }
  case CommandType::RPush: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }

    auto *list = get_or_create_list(key->to_string());
    if (!list) {
      return std::nullopt;
    }

    for (std::size_t i = 1; i < command.arguments.size(); ++i) {
      const auto *value = get_string_arg(i);
      if (!value) {
        return std::nullopt;
      }
      list->values.push_back(*value);
    }

    return StoreValue{
        StringObject::from(static_cast<int64_t>(list->values.size()))};
  }
  case CommandType::LPop: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }
    auto *list = get_list(key->to_string());
    if (!list || list->values.empty()) {
      return std::nullopt;
    }

    StringObject out = list->values.front();
    list->values.pop_front();
    erase_if_list_empty(key->to_string());
    return StoreValue{std::move(out)};
  }
  case CommandType::RPop: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }
    auto *list = get_list(key->to_string());
    if (!list || list->values.empty()) {
      return std::nullopt;
    }

    StringObject out = list->values.back();
    list->values.pop_back();
    erase_if_list_empty(key->to_string());
    return StoreValue{std::move(out)};
  }
  case CommandType::LLen: {
    const auto *key = get_identifier_arg(0);
    if (!key) {
      return std::nullopt;
    }

    const auto *list = get_list_const(key->to_string());
    const int64_t len =
        list ? static_cast<int64_t>(list->values.size()) : int64_t{0};
    return StoreValue{StringObject::from(len)};
  }
  case CommandType::LIndex: {
    const auto *key = get_identifier_arg(0);
    const auto *index_obj = get_string_arg(1);
    if (!key || !index_obj) {
      return std::nullopt;
    }

    const auto *list = get_list_const(key->to_string());
    if (!list) {
      return std::nullopt;
    }

    auto index = as_int(index_obj);
    if (!index) {
      return std::nullopt;
    }

    auto normalized = normalize_index(list->values.size(), *index);
    if (!normalized) {
      return std::nullopt;
    }

    return StoreValue{list->values[*normalized]};
  }
  case CommandType::LRange: {
    const auto *key = get_identifier_arg(0);
    const auto *start_obj = get_string_arg(1);
    const auto *stop_obj = get_string_arg(2);
    if (!key || !start_obj || !stop_obj) {
      return std::nullopt;
    }

    ListObject out;
    const auto *list = get_list_const(key->to_string());
    if (!list) {
      return StoreValue{std::move(out)};
    }

    auto start = as_int(start_obj);
    auto stop = as_int(stop_obj);
    if (!start || !stop) {
      return std::nullopt;
    }

    auto range = normalize_range(list->values.size(), *start, *stop);
    if (!range) {
      return StoreValue{std::move(out)};
    }

    for (std::size_t i = range->first; i <= range->second; ++i) {
      out.values.push_back(list->values[i]);
    }

    return StoreValue{std::move(out)};
  }
  case CommandType::LSet: {
    const auto *key = get_identifier_arg(0);
    const auto *index_obj = get_string_arg(1);
    const auto *value_obj = get_string_arg(2);
    if (!key || !index_obj || !value_obj) {
      return std::nullopt;
    }

    auto *list = get_list(key->to_string());
    if (!list) {
      return std::nullopt;
    }

    auto index = as_int(index_obj);
    if (!index) {
      return std::nullopt;
    }

    auto normalized = normalize_index(list->values.size(), *index);
    if (!normalized) {
      return std::nullopt;
    }

    list->values[*normalized] = *value_obj;
    return StoreValue{*value_obj};
  }
  case CommandType::LRem: {
    const auto *key = get_identifier_arg(0);
    const auto *count_obj = get_string_arg(1);
    const auto *value_obj = get_string_arg(2);
    if (!key || !count_obj || !value_obj) {
      return std::nullopt;
    }

    auto *list = get_list(key->to_string());
    if (!list || list->values.empty()) {
      return StoreValue{StringObject::from(0)};
    }

    auto count = as_int(count_obj);
    if (!count) {
      return std::nullopt;
    }

    std::vector<bool> remove_mask(list->values.size(), false);
    int64_t removed = 0;
    if (*count == 0) {
      for (std::size_t i = 0; i < list->values.size(); ++i) {
        if (list->values[i] == *value_obj) {
          remove_mask[i] = true;
          ++removed;
        }
      }
    } else {
      uint64_t limit;
      if (*count > 0) {
        limit = static_cast<uint64_t>(*count);
      } else if (*count == std::numeric_limits<int64_t>::min()) {
        limit = std::numeric_limits<uint64_t>::max();
      } else {
        limit = static_cast<uint64_t>(-*count);
      }

      if (*count > 0) {
        for (std::size_t i = 0; i < list->values.size(); ++i) {
          if (list->values[i] == *value_obj &&
              static_cast<uint64_t>(removed) < limit) {
            remove_mask[i] = true;
            ++removed;
          }
        }
      } else {
        for (std::size_t i = list->values.size(); i > 0; --i) {
          const std::size_t idx = i - 1;
          if (list->values[idx] == *value_obj &&
              static_cast<uint64_t>(removed) < limit) {
            remove_mask[idx] = true;
            ++removed;
          }
        }
      }
    }

    if (removed > 0) {
      std::deque<StringObject> updated;
      for (std::size_t i = 0; i < list->values.size(); ++i) {
        if (!remove_mask[i]) {
          updated.push_back(list->values[i]);
        }
      }
      list->values = std::move(updated);
      erase_if_list_empty(key->to_string());
    }

    return StoreValue{StringObject::from(removed)};
  }
  case CommandType::LTrim: {
    const auto *key = get_identifier_arg(0);
    const auto *start_obj = get_string_arg(1);
    const auto *stop_obj = get_string_arg(2);
    if (!key || !start_obj || !stop_obj) {
      return std::nullopt;
    }

    auto *list = get_list(key->to_string());
    if (!list) {
      return std::nullopt;
    }

    auto start = as_int(start_obj);
    auto stop = as_int(stop_obj);
    if (!start || !stop) {
      return std::nullopt;
    }

    auto range = normalize_range(list->values.size(), *start, *stop);
    if (!range) {
      values_.erase(key->to_string());
      return std::nullopt;
    }

    std::deque<StringObject> updated;
    for (std::size_t i = range->first; i <= range->second; ++i) {
      updated.push_back(list->values[i]);
    }
    list->values = std::move(updated);
    erase_if_list_empty(key->to_string());
    return std::nullopt;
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
