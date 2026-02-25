#pragma once

#include "commands/command_models.h"
#include "common/transparent_string.h"
#include "kv/store_value.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class Store
{
public:
    using CommandInput = Command;
    using Key = std::string;
    using Value = StoreValue;

    bool apply_set(std::string_view key, Value value);
    std::optional<int64_t> apply_incrby(std::string_view key, int64_t delta);

    bool apply_delete(std::string_view key);
    void apply_clear();

    std::optional<Value> query_get(std::string_view key) const;

    bool query_exists(std::string_view key) const;
    std::size_t query_size() const;

    std::optional<Value> execute(const Command& command);
    std::vector<std::optional<Value>>
    execute(const std::vector<Command>& commands);
    std::vector<std::pair<Key, Value>> export_entries() const;
    void import_entries(std::vector<std::pair<Key, Value>> entries);

private:
    std::unordered_map<Key, Value, zest::TransparentStringHash,
        zest::TransparentStringEqual>
        values_;
};
