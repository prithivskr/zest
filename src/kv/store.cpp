#include "store.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

std::optional<std::size_t> normalize_index(std::size_t len, int64_t index)
{
    int64_t normalized = index;
    if (normalized < 0)
    {
        normalized += static_cast<int64_t>(len);
    }

    if (normalized < 0 || normalized >= static_cast<int64_t>(len))
    {
        return std::nullopt;
    }

    return static_cast<std::size_t>(normalized);
}

std::optional<std::pair<std::size_t, std::size_t>>
normalize_range(std::size_t len, int64_t start, int64_t stop)
{
    if (len == 0)
    {
        return std::nullopt;
    }

    int64_t normalized_start = start;
    int64_t normalized_stop = stop;

    if (normalized_start < 0)
    {
        normalized_start += static_cast<int64_t>(len);
    }
    if (normalized_stop < 0)
    {
        normalized_stop += static_cast<int64_t>(len);
    }

    if (normalized_start < 0)
    {
        normalized_start = 0;
    }
    if (normalized_stop < 0)
    {
        return std::nullopt;
    }
    if (normalized_start >= static_cast<int64_t>(len))
    {
        return std::nullopt;
    }
    if (normalized_stop >= static_cast<int64_t>(len))
    {
        normalized_stop = static_cast<int64_t>(len) - 1;
    }
    if (normalized_start > normalized_stop)
    {
        return std::nullopt;
    }

    return std::pair { static_cast<std::size_t>(normalized_start),
        static_cast<std::size_t>(normalized_stop) };
}

std::string to_upper(std::string_view input)
{
    std::string out(input);
    for (char& c : out)
    {
        if (c >= 'a' && c <= 'z')
        {
            c = static_cast<char>('A' + (c - 'a'));
        }
    }
    return out;
}

std::optional<int64_t> parse_int64_token(std::string_view token)
{
    int64_t out = 0;
    auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), out);
    if (ec != std::errc { } || ptr != token.data() + token.size())
    {
        return std::nullopt;
    }
    return out;
}

std::optional<std::size_t> parse_size_token(std::string_view token)
{
    auto value = parse_int64_token(token);
    if (!value || *value < 0)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(*value);
}

std::optional<double> parse_double_token(std::string_view token)
{
    if (token.empty())
    {
        return std::nullopt;
    }

    std::string owned(token);
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(owned.c_str(), &end);
    if (errno == ERANGE || end != owned.c_str() + owned.size())
    {
        return std::nullopt;
    }
    return value;
}

std::string format_double(double value)
{
    if (std::isinf(value))
    {
        return value > 0 ? "inf" : "-inf";
    }

    std::ostringstream out;
    out << std::setprecision(17) << value;
    std::string text = out.str();

    if (text.find('.') != std::string::npos)
    {
        while (!text.empty() && text.back() == '0')
        {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.')
        {
            text.pop_back();
        }
    }

    if (text == "-0")
    {
        return "0";
    }

    return text;
}

struct ScoreBound
{
    double value = 0.0;
    bool exclusive = false;
};

std::optional<ScoreBound> parse_score_bound(std::string_view token)
{
    if (token == "-inf")
    {
        return ScoreBound { -std::numeric_limits<double>::infinity(), false };
    }
    if (token == "+inf" || token == "inf")
    {
        return ScoreBound { std::numeric_limits<double>::infinity(), false };
    }

    bool exclusive = false;
    if (!token.empty() && (token.front() == '(' || token.front() == '['))
    {
        exclusive = token.front() == '(';
        token.remove_prefix(1);
    }

    auto value = parse_double_token(token);
    if (!value)
    {
        return std::nullopt;
    }
    return ScoreBound { *value, exclusive };
}

std::optional<std::pair<double, double>>
parse_inclusive_score_range(std::string_view min_token,
    std::string_view max_token)
{
    auto min_bound = parse_score_bound(min_token);
    auto max_bound = parse_score_bound(max_token);
    if (!min_bound || !max_bound)
    {
        return std::nullopt;
    }

    double min_value = min_bound->value;
    double max_value = max_bound->value;

    if (min_bound->exclusive && std::isfinite(min_value))
    {
        min_value = std::nextafter(min_value, std::numeric_limits<double>::infinity());
    }
    if (max_bound->exclusive && std::isfinite(max_value))
    {
        max_value = std::nextafter(max_value, -std::numeric_limits<double>::infinity());
    }

    if (min_value > max_value)
    {
        return std::nullopt;
    }

    return std::pair { min_value, max_value };
}

ListObject flatten_items(const std::vector<SortedSet::Item>& items,
    bool with_scores)
{
    ListObject out;
    for (const auto& it : items)
    {
        out.values.push_back(StringObject::from(it.item));
        if (with_scores)
        {
            out.values.push_back(StringObject::from(format_double(it.score)));
        }
    }
    return out;
}

enum class AggregateMode
{
    Sum,
    Min,
    Max
};

double aggregate_scores(AggregateMode mode, double lhs, double rhs)
{
    switch (mode)
    {
    case AggregateMode::Sum:
        return lhs + rhs;
    case AggregateMode::Min:
        return std::min(lhs, rhs);
    case AggregateMode::Max:
        return std::max(lhs, rhs);
    }
    return lhs + rhs;
}

std::optional<AggregateMode> parse_aggregate_mode(std::string_view token)
{
    const auto upper = to_upper(token);
    if (upper == "SUM")
    {
        return AggregateMode::Sum;
    }
    if (upper == "MIN")
    {
        return AggregateMode::Min;
    }
    if (upper == "MAX")
    {
        return AggregateMode::Max;
    }
    return std::nullopt;
}

std::mt19937& random_engine()
{
    static std::mt19937 engine(
        static_cast<std::mt19937::result_type>(std::random_device { }()));
    return engine;
}

std::vector<std::string> collect_members(const SetObject& set_obj)
{
    std::vector<std::string> out;
    out.reserve(set_obj.values.size());
    for (const auto& member : set_obj.values)
    {
        out.push_back(member);
    }
    return out;
}

std::vector<std::string> collect_hash_fields(const HashObject& hash_obj)
{
    std::vector<std::string> out;
    out.reserve(hash_obj.values.size());
    for (const auto& kv : hash_obj.values)
    {
        out.push_back(kv.first);
    }
    return out;
}

ListObject list_from_members(std::vector<std::string> members, bool sort)
{
    if (sort)
    {
        std::sort(members.begin(), members.end());
    }

    ListObject out;
    for (const auto& member : members)
    {
        out.values.push_back(StringObject::from(member));
    }
    return out;
}

} // namespace

bool Store::apply_set(std::string_view key, Value value)
{
    auto it = values_.find(key);

    if (it == values_.end())
    {
        values_.emplace(std::string(key), std::move(value));
        return true;
    }

    if (it->second == value)
    {
        return false;
    }

    it->second = std::move(value);
    return true;
}

bool Store::apply_delete(std::string_view key)
{
    auto it = values_.find(key);
    if (it == values_.end())
    {
        return false;
    }

    values_.erase(it);
    return true;
}

void Store::apply_clear() { values_.clear(); }

std::optional<Store::Value> Store::query_get(std::string_view key) const
{
    auto it = values_.find(key);
    if (it == values_.end())
    {
        return std::nullopt;
    }

    return it->second;
}

std::optional<int64_t> Store::apply_incrby(std::string_view key,
    int64_t delta)
{
    auto it = values_.find(key);
    if (it == values_.end())
    {
        const int64_t new_value = delta;
        values_.emplace(std::string(key),
            StoreValue { StringObject::from(new_value) });
        return new_value;
    }

    auto* existing = std::get_if<StringObject>(&it->second);
    if (!existing)
    {
        return std::nullopt;
    }

    auto current = existing->as_int();
    if (!current)
    {
        return std::nullopt;
    }

    const int64_t updated = *current + delta;
    it->second = StoreValue { StringObject::from(updated) };
    return updated;
}

bool Store::query_exists(std::string_view key) const
{
    return values_.find(key) != values_.end();
}

std::size_t Store::query_size() const { return values_.size(); }

std::optional<Store::Value> Store::execute(const Command& command)
{
    auto get_string_arg = [&](std::size_t idx) -> const StringObject* {
        if (idx >= command.arguments.size())
        {
            return nullptr;
        }
        return std::get_if<StringObject>(&command.arguments[idx].value);
    };
    auto get_identifier_arg = [&](std::size_t idx) -> const IdentifierObject* {
        if (idx >= command.arguments.size())
        {
            return nullptr;
        }
        return std::get_if<IdentifierObject>(&command.arguments[idx].value);
    };
    auto get_token_arg = [&](std::size_t idx) -> const TokenObject* {
        if (idx >= command.arguments.size())
        {
            return nullptr;
        }
        return std::get_if<TokenObject>(&command.arguments[idx].value);
    };
    auto get_text_arg = [&](std::size_t idx) -> std::optional<std::string> {
        if (idx >= command.arguments.size())
        {
            return std::nullopt;
        }
        if (const auto* token = std::get_if<TokenObject>(&command.arguments[idx].value))
        {
            return token->to_string();
        }
        if (const auto* str = std::get_if<StringObject>(&command.arguments[idx].value))
        {
            return str->to_string();
        }
        return std::nullopt;
    };
    auto get_or_create_list = [&](std::string_view key) -> ListObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            auto [inserted_it, _] = values_.emplace(std::string(key), StoreValue { ListObject { } });
            return std::get_if<ListObject>(&inserted_it->second);
        }

        auto* list = std::get_if<ListObject>(&it->second);
        if (!list)
        {
            it->second = StoreValue { ListObject { } };
            list = std::get_if<ListObject>(&it->second);
        }

        return list;
    };
    auto get_list = [&](std::string_view key) -> ListObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<ListObject>(&it->second);
    };
    auto get_list_const = [&](std::string_view key) -> const ListObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<ListObject>(&it->second);
    };
    auto erase_if_list_empty = [&](std::string_view key) {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return;
        }
        auto* list = std::get_if<ListObject>(&it->second);
        if (list && list->values.empty())
        {
            values_.erase(it);
        }
    };
    auto get_or_create_zset = [&](std::string_view key) -> SortedSetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            auto [inserted_it, _] = values_.emplace(std::string(key), StoreValue { SortedSetObject { } });
            return std::get_if<SortedSetObject>(&inserted_it->second);
        }

        auto* zset = std::get_if<SortedSetObject>(&it->second);
        if (!zset)
        {
            it->second = StoreValue { SortedSetObject { } };
            zset = std::get_if<SortedSetObject>(&it->second);
        }

        return zset;
    };
    auto get_zset = [&](std::string_view key) -> SortedSetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<SortedSetObject>(&it->second);
    };
    auto get_zset_const = [&](std::string_view key) -> const SortedSetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<SortedSetObject>(&it->second);
    };
    auto erase_if_zset_empty = [&](std::string_view key) {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return;
        }
        auto* zset = std::get_if<SortedSetObject>(&it->second);
        if (zset && zset->values.cardinality() == 0)
        {
            values_.erase(it);
        }
    };
    auto get_or_create_set = [&](std::string_view key) -> SetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            auto [inserted_it, _] = values_.emplace(std::string(key), StoreValue { SetObject { } });
            return std::get_if<SetObject>(&inserted_it->second);
        }

        auto* set_obj = std::get_if<SetObject>(&it->second);
        if (!set_obj)
        {
            it->second = StoreValue { SetObject { } };
            set_obj = std::get_if<SetObject>(&it->second);
        }
        return set_obj;
    };
    auto get_set = [&](std::string_view key) -> SetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<SetObject>(&it->second);
    };
    auto get_set_const = [&](std::string_view key) -> const SetObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<SetObject>(&it->second);
    };
    auto erase_if_set_empty = [&](std::string_view key) {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return;
        }
        auto* set_obj = std::get_if<SetObject>(&it->second);
        if (set_obj && set_obj->values.empty())
        {
            values_.erase(it);
        }
    };
    auto get_or_create_hash = [&](std::string_view key) -> HashObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            auto [inserted_it, _] = values_.emplace(std::string(key), StoreValue { HashObject { } });
            return std::get_if<HashObject>(&inserted_it->second);
        }

        auto* hash_obj = std::get_if<HashObject>(&it->second);
        if (!hash_obj)
        {
            it->second = StoreValue { HashObject { } };
            hash_obj = std::get_if<HashObject>(&it->second);
        }
        return hash_obj;
    };
    auto get_hash = [&](std::string_view key) -> HashObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<HashObject>(&it->second);
    };
    auto get_hash_const = [&](std::string_view key) -> const HashObject* {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return nullptr;
        }
        return std::get_if<HashObject>(&it->second);
    };
    auto erase_if_hash_empty = [&](std::string_view key) {
        auto it = values_.find(key);
        if (it == values_.end())
        {
            return;
        }
        auto* hash_obj = std::get_if<HashObject>(&it->second);
        if (hash_obj && hash_obj->values.empty())
        {
            values_.erase(it);
        }
    };

    switch (command.type)
    {
    case CommandType::Set:
    {
        const auto* key = get_identifier_arg(0);
        auto value_text = get_text_arg(1);
        if (!key || !value_text)
        {
            return std::nullopt;
        }
        const StringObject value = StringObject::from(*value_text);
        apply_set(key->to_string(), StoreValue { value });
        return StoreValue { value };
    }
    case CommandType::Get:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        return query_get(key->to_string());
    }
    case CommandType::Del:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        apply_delete(key->to_string());
        return std::nullopt;
    }
    case CommandType::Clear:
    {
        apply_clear();
        return std::nullopt;
    }
    case CommandType::Incr:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        auto result = apply_incrby(key->to_string(), 1);
        if (!result)
        {
            return std::nullopt;
        }
        return StoreValue { StringObject::from(*result) };
    }
    case CommandType::IncrBy:
    {
        const auto* key = get_identifier_arg(0);
        auto delta_token = get_text_arg(1);
        if (!key || !delta_token)
        {
            return std::nullopt;
        }
        auto delta = parse_int64_token(*delta_token);
        if (!delta)
        {
            return std::nullopt;
        }
        auto result = apply_incrby(key->to_string(), *delta);
        if (!result)
        {
            return std::nullopt;
        }
        return StoreValue { StringObject::from(*result) };
    }
    case CommandType::LPush:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* list = get_or_create_list(key->to_string());
        if (!list)
        {
            return std::nullopt;
        }

        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto value_text = get_text_arg(i);
            if (!value_text)
            {
                return std::nullopt;
            }
            list->values.push_front(StringObject::from(*value_text));
        }

        return StoreValue {
            StringObject::from(static_cast<int64_t>(list->values.size()))
        };
    }
    case CommandType::RPush:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* list = get_or_create_list(key->to_string());
        if (!list)
        {
            return std::nullopt;
        }

        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto value_text = get_text_arg(i);
            if (!value_text)
            {
                return std::nullopt;
            }
            list->values.push_back(StringObject::from(*value_text));
        }

        return StoreValue {
            StringObject::from(static_cast<int64_t>(list->values.size()))
        };
    }
    case CommandType::LPop:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        auto* list = get_list(key->to_string());
        if (!list || list->values.empty())
        {
            return std::nullopt;
        }

        StringObject out = list->values.front();
        list->values.pop_front();
        erase_if_list_empty(key->to_string());
        return StoreValue { std::move(out) };
    }
    case CommandType::RPop:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        auto* list = get_list(key->to_string());
        if (!list || list->values.empty())
        {
            return std::nullopt;
        }

        StringObject out = list->values.back();
        list->values.pop_back();
        erase_if_list_empty(key->to_string());
        return StoreValue { std::move(out) };
    }
    case CommandType::LLen:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* list = get_list_const(key->to_string());
        const int64_t len = list ? static_cast<int64_t>(list->values.size()) : int64_t { 0 };
        return StoreValue { StringObject::from(len) };
    }
    case CommandType::LIndex:
    {
        const auto* key = get_identifier_arg(0);
        auto index_token = get_text_arg(1);
        if (!key || !index_token)
        {
            return std::nullopt;
        }

        const auto* list = get_list_const(key->to_string());
        if (!list)
        {
            return std::nullopt;
        }

        auto index = parse_int64_token(*index_token);
        if (!index)
        {
            return std::nullopt;
        }

        auto normalized = normalize_index(list->values.size(), *index);
        if (!normalized)
        {
            return std::nullopt;
        }

        return StoreValue { list->values[*normalized] };
    }
    case CommandType::LRange:
    {
        const auto* key = get_identifier_arg(0);
        auto start_token = get_text_arg(1);
        auto stop_token = get_text_arg(2);
        if (!key || !start_token || !stop_token)
        {
            return std::nullopt;
        }

        ListObject out;
        const auto* list = get_list_const(key->to_string());
        if (!list)
        {
            return StoreValue { std::move(out) };
        }

        auto start = parse_int64_token(*start_token);
        auto stop = parse_int64_token(*stop_token);
        if (!start || !stop)
        {
            return std::nullopt;
        }

        auto range = normalize_range(list->values.size(), *start, *stop);
        if (!range)
        {
            return StoreValue { std::move(out) };
        }

        for (std::size_t i = range->first; i <= range->second; ++i)
        {
            out.values.push_back(list->values[i]);
        }

        return StoreValue { std::move(out) };
    }
    case CommandType::LSet:
    {
        const auto* key = get_identifier_arg(0);
        auto index_token = get_text_arg(1);
        auto value_text = get_text_arg(2);
        if (!key || !index_token || !value_text)
        {
            return std::nullopt;
        }

        auto* list = get_list(key->to_string());
        if (!list)
        {
            return std::nullopt;
        }

        auto index = parse_int64_token(*index_token);
        if (!index)
        {
            return std::nullopt;
        }

        auto normalized = normalize_index(list->values.size(), *index);
        if (!normalized)
        {
            return std::nullopt;
        }

        StringObject value_obj = StringObject::from(*value_text);
        list->values[*normalized] = value_obj;
        return StoreValue { value_obj };
    }
    case CommandType::LRem:
    {
        const auto* key = get_identifier_arg(0);
        auto count_token = get_text_arg(1);
        auto value_text = get_text_arg(2);
        if (!key || !count_token || !value_text)
        {
            return std::nullopt;
        }

        auto* list = get_list(key->to_string());
        if (!list || list->values.empty())
        {
            return StoreValue { StringObject::from(0) };
        }

        auto count = parse_int64_token(*count_token);
        if (!count)
        {
            return std::nullopt;
        }
        StringObject value_obj = StringObject::from(*value_text);

        std::vector<bool> remove_mask(list->values.size(), false);
        int64_t removed = 0;
        if (*count == 0)
        {
            for (std::size_t i = 0; i < list->values.size(); ++i)
            {
                if (list->values[i] == value_obj)
                {
                    remove_mask[i] = true;
                    ++removed;
                }
            }
        }
        else
        {
            uint64_t limit;
            if (*count > 0)
            {
                limit = static_cast<uint64_t>(*count);
            }
            else if (*count == std::numeric_limits<int64_t>::min())
            {
                limit = std::numeric_limits<uint64_t>::max();
            }
            else
            {
                limit = static_cast<uint64_t>(-*count);
            }

            if (*count > 0)
            {
                for (std::size_t i = 0; i < list->values.size(); ++i)
                {
                    if (list->values[i] == value_obj && static_cast<uint64_t>(removed) < limit)
                    {
                        remove_mask[i] = true;
                        ++removed;
                    }
                }
            }
            else
            {
                for (std::size_t i = list->values.size(); i > 0; --i)
                {
                    const std::size_t idx = i - 1;
                    if (list->values[idx] == value_obj && static_cast<uint64_t>(removed) < limit)
                    {
                        remove_mask[idx] = true;
                        ++removed;
                    }
                }
            }
        }

        if (removed > 0)
        {
            std::deque<StringObject> updated;
            for (std::size_t i = 0; i < list->values.size(); ++i)
            {
                if (!remove_mask[i])
                {
                    updated.push_back(list->values[i]);
                }
            }
            list->values = std::move(updated);
            erase_if_list_empty(key->to_string());
        }

        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::LTrim:
    {
        const auto* key = get_identifier_arg(0);
        auto start_token = get_text_arg(1);
        auto stop_token = get_text_arg(2);
        if (!key || !start_token || !stop_token)
        {
            return std::nullopt;
        }

        auto* list = get_list(key->to_string());
        if (!list)
        {
            return std::nullopt;
        }

        auto start = parse_int64_token(*start_token);
        auto stop = parse_int64_token(*stop_token);
        if (!start || !stop)
        {
            return std::nullopt;
        }

        auto range = normalize_range(list->values.size(), *start, *stop);
        if (!range)
        {
            values_.erase(key->to_string());
            return std::nullopt;
        }

        std::deque<StringObject> updated;
        for (std::size_t i = range->first; i <= range->second; ++i)
        {
            updated.push_back(list->values[i]);
        }
        list->values = std::move(updated);
        erase_if_list_empty(key->to_string());
        return std::nullopt;
    }
    case CommandType::ZAdd:
    {
        const auto* key = get_identifier_arg(0);
        if (!key || command.arguments.size() < 3)
        {
            return std::nullopt;
        }

        bool nx = false;
        bool xx = false;
        bool gt = false;
        bool lt = false;
        bool ch = false;
        bool incr = false;
        std::size_t i = 1;
        for (; i < command.arguments.size(); ++i)
        {
            const auto* arg = get_token_arg(i);
            if (!arg)
            {
                return std::nullopt;
            }
            const auto upper = to_upper(arg->to_string());
            if (upper == "NX")
            {
                nx = true;
            }
            else if (upper == "XX")
            {
                xx = true;
            }
            else if (upper == "GT")
            {
                gt = true;
            }
            else if (upper == "LT")
            {
                lt = true;
            }
            else if (upper == "CH")
            {
                ch = true;
            }
            else if (upper == "INCR")
            {
                incr = true;
            }
            else
            {
                break;
            }
        }

        if ((nx && xx) || (gt && lt) || i >= command.arguments.size())
        {
            return std::nullopt;
        }

        const std::size_t remaining = command.arguments.size() - i;
        if (remaining % 2 != 0)
        {
            return std::nullopt;
        }
        if (incr && remaining != 2)
        {
            return std::nullopt;
        }

        auto* zset = get_zset(key->to_string());
        int64_t added_count = 0;
        int64_t changed_count = 0;
        std::optional<double> incr_result;

        while (i < command.arguments.size())
        {
            const auto* score_token = get_token_arg(i++);
            const auto* member_token = get_token_arg(i++);
            if (!score_token || !member_token)
            {
                return std::nullopt;
            }

            auto parsed_score = parse_double_token(score_token->to_string());
            if (!parsed_score)
            {
                return std::nullopt;
            }

            const std::string member = member_token->to_string();
            std::optional<double> existing_score = zset ? zset->values.score(member) : std::nullopt;

            if (xx && !existing_score)
            {
                continue;
            }
            if (nx && existing_score)
            {
                continue;
            }

            double target_score = *parsed_score;
            if (incr)
            {
                target_score = existing_score.value_or(0.0) + *parsed_score;
            }

            if (existing_score)
            {
                if (gt && target_score <= *existing_score)
                {
                    continue;
                }
                if (lt && target_score >= *existing_score)
                {
                    continue;
                }
            }

            if (!zset)
            {
                zset = get_or_create_zset(key->to_string());
            }
            if (!zset)
            {
                return std::nullopt;
            }

            const bool added = zset->values.add(member, target_score);
            if (added)
            {
                ++added_count;
                ++changed_count;
            }
            else if (!existing_score || *existing_score != target_score)
            {
                ++changed_count;
            }

            if (incr)
            {
                incr_result = target_score;
            }
        }

        if (incr)
        {
            if (!incr_result)
            {
                return std::nullopt;
            }
            return StoreValue { StringObject::from(format_double(*incr_result)) };
        }

        const int64_t result = ch ? changed_count : added_count;
        return StoreValue { StringObject::from(result) };
    }
    case CommandType::ZRem:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* zset = get_zset(key->to_string());
        if (!zset)
        {
            return StoreValue { StringObject::from(0) };
        }

        int64_t removed = 0;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            const auto* member = get_token_arg(i);
            if (!member)
            {
                return std::nullopt;
            }
            if (zset->values.remove(member->to_string()))
            {
                ++removed;
            }
        }

        erase_if_zset_empty(key->to_string());
        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::ZPopMin:
    case CommandType::ZPopMax:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        std::size_t count = 1;
        if (const auto* count_token = get_token_arg(1))
        {
            auto parsed_count = parse_size_token(count_token->to_string());
            if (!parsed_count)
            {
                return std::nullopt;
            }
            count = *parsed_count;
        }

        ListObject out;
        if (count == 0)
        {
            return StoreValue { std::move(out) };
        }

        auto* zset = get_zset(key->to_string());
        if (!zset)
        {
            return StoreValue { std::move(out) };
        }

        const bool reverse = command.type == CommandType::ZPopMax;
        const auto items = zset->values.range_by_rank(0, -1, 0, count, reverse);
        for (const auto& it : items)
        {
            out.values.push_back(StringObject::from(it.item));
            out.values.push_back(StringObject::from(format_double(it.score)));
            zset->values.remove(it.item);
        }
        erase_if_zset_empty(key->to_string());

        return StoreValue { std::move(out) };
    }
    case CommandType::ZMPop:
    {
        if (command.arguments.size() < 3)
        {
            return std::nullopt;
        }

        const auto* numkeys_token = get_token_arg(0);
        if (!numkeys_token)
        {
            return std::nullopt;
        }
        auto numkeys = parse_size_token(numkeys_token->to_string());
        if (!numkeys || *numkeys == 0)
        {
            return std::nullopt;
        }
        if (command.arguments.size() < 2 + *numkeys)
        {
            return std::nullopt;
        }

        std::vector<std::string> keys;
        keys.reserve(*numkeys);
        std::size_t idx = 1;
        for (std::size_t i = 0; i < *numkeys; ++i)
        {
            const auto* key_token = get_token_arg(idx++);
            if (!key_token)
            {
                return std::nullopt;
            }
            keys.push_back(key_token->to_string());
        }

        const auto* mode_token = get_token_arg(idx++);
        if (!mode_token)
        {
            return std::nullopt;
        }
        const auto mode_upper = to_upper(mode_token->to_string());
        bool reverse = false;
        if (mode_upper == "MIN")
        {
            reverse = false;
        }
        else if (mode_upper == "MAX")
        {
            reverse = true;
        }
        else
        {
            return std::nullopt;
        }

        std::size_t count = 1;
        if (idx < command.arguments.size())
        {
            const auto* count_kw = get_token_arg(idx++);
            const auto* count_token = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
            if (!count_kw || !count_token || to_upper(count_kw->to_string()) != "COUNT")
            {
                return std::nullopt;
            }
            auto parsed_count = parse_size_token(count_token->to_string());
            if (!parsed_count)
            {
                return std::nullopt;
            }
            count = *parsed_count;
        }
        if (idx != command.arguments.size())
        {
            return std::nullopt;
        }

        ListObject out;
        if (count == 0)
        {
            return StoreValue { std::move(out) };
        }

        for (const auto& key_name : keys)
        {
            auto* zset = get_zset(key_name);
            if (!zset || zset->values.cardinality() == 0)
            {
                continue;
            }

            out.values.push_back(StringObject::from(key_name));
            const auto items = zset->values.range_by_rank(0, -1, 0, count, reverse);
            for (const auto& it : items)
            {
                out.values.push_back(StringObject::from(it.item));
                out.values.push_back(StringObject::from(format_double(it.score)));
                zset->values.remove(it.item);
            }
            erase_if_zset_empty(key_name);
            break;
        }

        return StoreValue { std::move(out) };
    }
    case CommandType::ZIncrBy:
    {
        const auto* key = get_identifier_arg(0);
        const auto* delta_token = get_token_arg(1);
        const auto* member = get_token_arg(2);
        if (!key || !delta_token || !member)
        {
            return std::nullopt;
        }

        auto delta = parse_double_token(delta_token->to_string());
        if (!delta)
        {
            return std::nullopt;
        }

        auto* zset = get_or_create_zset(key->to_string());
        if (!zset)
        {
            return std::nullopt;
        }
        const double updated = zset->values.increment(member->to_string(), *delta);
        return StoreValue { StringObject::from(format_double(updated)) };
    }
    case CommandType::ZScore:
    {
        const auto* key = get_identifier_arg(0);
        const auto* member = get_token_arg(1);
        if (!key || !member)
        {
            return std::nullopt;
        }

        const auto* zset = get_zset_const(key->to_string());
        if (!zset)
        {
            return std::nullopt;
        }
        auto score = zset->values.score(member->to_string());
        if (!score)
        {
            return std::nullopt;
        }

        return StoreValue { StringObject::from(format_double(*score)) };
    }
    case CommandType::ZMScore:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* zset = get_zset_const(key->to_string());
        ListObject out;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            const auto* member = get_token_arg(i);
            if (!member)
            {
                return std::nullopt;
            }

            if (zset)
            {
                auto score = zset->values.score(member->to_string());
                if (score)
                {
                    out.values.push_back(StringObject::from(format_double(*score)));
                    continue;
                }
            }
            out.values.push_back(StringObject::from("nil"));
        }

        return StoreValue { std::move(out) };
    }
    case CommandType::ZRank:
    case CommandType::ZRevRank:
    {
        const auto* key = get_identifier_arg(0);
        const auto* member = get_token_arg(1);
        if (!key || !member)
        {
            return std::nullopt;
        }

        bool withscore = false;
        if (const auto* opt = get_token_arg(2))
        {
            if (to_upper(opt->to_string()) != "WITHSCORE")
            {
                return std::nullopt;
            }
            withscore = true;
        }

        const auto* zset = get_zset_const(key->to_string());
        if (!zset)
        {
            return std::nullopt;
        }

        auto rank = zset->values.rank(member->to_string());
        if (!rank)
        {
            return std::nullopt;
        }

        std::size_t result_rank = *rank;
        if (command.type == CommandType::ZRevRank)
        {
            result_rank = zset->values.cardinality() - 1 - *rank;
        }

        if (!withscore)
        {
            return StoreValue { StringObject::from(static_cast<int64_t>(result_rank)) };
        }

        auto score = zset->values.score(member->to_string());
        if (!score)
        {
            return std::nullopt;
        }

        ListObject out;
        out.values.push_back(StringObject::from(static_cast<int64_t>(result_rank)));
        out.values.push_back(StringObject::from(format_double(*score)));
        return StoreValue { std::move(out) };
    }
    case CommandType::ZRange:
    case CommandType::ZRangeByScore:
    case CommandType::ZRevRangeByScore:
    case CommandType::ZRevRange:
    {
        const auto* key = get_identifier_arg(0);
        const auto* a = get_token_arg(1);
        const auto* b = get_token_arg(2);
        if (!key || !a || !b)
        {
            return std::nullopt;
        }

        const auto* zset = get_zset_const(key->to_string());
        ListObject out;
        if (!zset)
        {
            return StoreValue { std::move(out) };
        }

        bool byscore = command.type == CommandType::ZRangeByScore || command.type == CommandType::ZRevRangeByScore;
        bool reverse = command.type == CommandType::ZRevRange || command.type == CommandType::ZRevRangeByScore;
        bool withscores = false;
        std::size_t offset = 0;
        std::size_t count = std::numeric_limits<std::size_t>::max();

        std::size_t opt_start = 3;
        if (command.type == CommandType::ZRange)
        {
            opt_start = 3;
            std::size_t idx = opt_start;
            while (idx < command.arguments.size())
            {
                const auto* opt = get_token_arg(idx++);
                if (!opt)
                {
                    return std::nullopt;
                }
                const auto upper = to_upper(opt->to_string());
                if (upper == "BYSCORE")
                {
                    byscore = true;
                }
                else if (upper == "BYLEX")
                {
                    return std::nullopt;
                }
                else if (upper == "REV")
                {
                    reverse = true;
                }
                else if (upper == "WITHSCORES")
                {
                    withscores = true;
                }
                else if (upper == "LIMIT")
                {
                    const auto* off = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
                    const auto* cnt = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
                    if (!off || !cnt)
                    {
                        return std::nullopt;
                    }
                    auto parsed_offset = parse_size_token(off->to_string());
                    auto parsed_count = parse_size_token(cnt->to_string());
                    if (!parsed_offset || !parsed_count)
                    {
                        return std::nullopt;
                    }
                    offset = *parsed_offset;
                    count = *parsed_count;
                }
                else
                {
                    return std::nullopt;
                }
            }
        }
        else
        {
            std::size_t idx = opt_start;
            while (idx < command.arguments.size())
            {
                const auto* opt = get_token_arg(idx++);
                if (!opt)
                {
                    return std::nullopt;
                }
                const auto upper = to_upper(opt->to_string());
                if (upper == "WITHSCORES")
                {
                    withscores = true;
                }
                else if (upper == "LIMIT")
                {
                    const auto* off = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
                    const auto* cnt = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
                    if (!off || !cnt)
                    {
                        return std::nullopt;
                    }
                    auto parsed_offset = parse_size_token(off->to_string());
                    auto parsed_count = parse_size_token(cnt->to_string());
                    if (!parsed_offset || !parsed_count)
                    {
                        return std::nullopt;
                    }
                    offset = *parsed_offset;
                    count = *parsed_count;
                }
                else
                {
                    return std::nullopt;
                }
            }
        }

        std::vector<SortedSet::Item> items;
        if (byscore)
        {
            std::string min_token = a->to_string();
            std::string max_token = b->to_string();
            if (reverse)
            {
                std::swap(min_token, max_token);
            }
            auto range = parse_inclusive_score_range(min_token, max_token);
            if (!range)
            {
                return StoreValue { std::move(out) };
            }
            items = zset->values.range_by_score(*range, offset, count, reverse);
        }
        else
        {
            auto start = parse_int64_token(a->to_string());
            auto stop = parse_int64_token(b->to_string());
            if (!start || !stop)
            {
                return std::nullopt;
            }
            items = zset->values.range_by_rank(*start, *stop, offset, count, reverse);
        }

        out = flatten_items(items, withscores);
        return StoreValue { std::move(out) };
    }
    case CommandType::ZCard:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* zset = get_zset_const(key->to_string());
        const int64_t card = zset ? static_cast<int64_t>(zset->values.cardinality()) : int64_t { 0 };
        return StoreValue { StringObject::from(card) };
    }
    case CommandType::ZCount:
    {
        const auto* key = get_identifier_arg(0);
        const auto* min_token = get_token_arg(1);
        const auto* max_token = get_token_arg(2);
        if (!key || !min_token || !max_token)
        {
            return std::nullopt;
        }

        const auto* zset = get_zset_const(key->to_string());
        if (!zset)
        {
            return StoreValue { StringObject::from(0) };
        }

        auto range = parse_inclusive_score_range(min_token->to_string(),
            max_token->to_string());
        if (!range)
        {
            return StoreValue { StringObject::from(0) };
        }

        return StoreValue {
            StringObject::from(static_cast<int64_t>(zset->values.count(*range)))
        };
    }
    case CommandType::ZRemRangeByScore:
    {
        const auto* key = get_identifier_arg(0);
        const auto* min_token = get_token_arg(1);
        const auto* max_token = get_token_arg(2);
        if (!key || !min_token || !max_token)
        {
            return std::nullopt;
        }

        auto* zset = get_zset(key->to_string());
        if (!zset)
        {
            return StoreValue { StringObject::from(0) };
        }

        auto range = parse_inclusive_score_range(min_token->to_string(),
            max_token->to_string());
        if (!range)
        {
            return StoreValue { StringObject::from(0) };
        }

        const auto items = zset->values.range_by_score(*range);
        int64_t removed = 0;
        for (const auto& it : items)
        {
            if (zset->values.remove(it.item))
            {
                ++removed;
            }
        }
        erase_if_zset_empty(key->to_string());
        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::ZRemRangeByRank:
    {
        const auto* key = get_identifier_arg(0);
        const auto* start_token = get_token_arg(1);
        const auto* stop_token = get_token_arg(2);
        if (!key || !start_token || !stop_token)
        {
            return std::nullopt;
        }

        auto* zset = get_zset(key->to_string());
        if (!zset)
        {
            return StoreValue { StringObject::from(0) };
        }

        auto start = parse_int64_token(start_token->to_string());
        auto stop = parse_int64_token(stop_token->to_string());
        if (!start || !stop)
        {
            return std::nullopt;
        }

        const auto items = zset->values.range_by_rank(*start, *stop);
        int64_t removed = 0;
        for (const auto& it : items)
        {
            if (zset->values.remove(it.item))
            {
                ++removed;
            }
        }
        erase_if_zset_empty(key->to_string());
        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::ZUnion:
    case CommandType::ZInter:
    case CommandType::ZDiff:
    {
        const bool is_union = command.type == CommandType::ZUnion;
        const bool is_inter = command.type == CommandType::ZInter;
        std::size_t idx = 0;

        const auto* numkeys_token = get_token_arg(idx++);
        if (!numkeys_token)
        {
            return std::nullopt;
        }
        auto numkeys = parse_size_token(numkeys_token->to_string());
        if (!numkeys || *numkeys == 0)
        {
            return std::nullopt;
        }

        if (idx + *numkeys > command.arguments.size())
        {
            return std::nullopt;
        }

        std::vector<std::string> keys;
        keys.reserve(*numkeys);
        for (std::size_t i = 0; i < *numkeys; ++i)
        {
            const auto* k = get_token_arg(idx++);
            if (!k)
            {
                return std::nullopt;
            }
            keys.push_back(k->to_string());
        }

        std::vector<double> weights(*numkeys, 1.0);
        AggregateMode aggregate = AggregateMode::Sum;
        bool withscores = false;

        while (idx < command.arguments.size())
        {
            const auto* opt = get_token_arg(idx++);
            if (!opt)
            {
                return std::nullopt;
            }

            const auto upper = to_upper(opt->to_string());
            if (upper == "WITHSCORES")
            {
                withscores = true;
            }
            else if (upper == "WEIGHTS" && !(!is_union && !is_inter))
            {
                if (idx + *numkeys > command.arguments.size())
                {
                    return std::nullopt;
                }
                for (std::size_t i = 0; i < *numkeys; ++i)
                {
                    const auto* w = get_token_arg(idx++);
                    if (!w)
                    {
                        return std::nullopt;
                    }
                    auto parsed_w = parse_double_token(w->to_string());
                    if (!parsed_w)
                    {
                        return std::nullopt;
                    }
                    weights[i] = *parsed_w;
                }
            }
            else if (upper == "AGGREGATE" && !(!is_union && !is_inter))
            {
                const auto* mode = idx < command.arguments.size() ? get_token_arg(idx++) : nullptr;
                if (!mode)
                {
                    return std::nullopt;
                }
                auto parsed_mode = parse_aggregate_mode(mode->to_string());
                if (!parsed_mode)
                {
                    return std::nullopt;
                }
                aggregate = *parsed_mode;
            }
            else
            {
                return std::nullopt;
            }
        }

        std::unordered_map<std::string, double> result_scores;
        if (is_union)
        {
            for (std::size_t i = 0; i < keys.size(); ++i)
            {
                const auto* zset = get_zset_const(keys[i]);
                if (!zset)
                {
                    continue;
                }

                const auto items = zset->values.range_by_rank(0, -1);
                for (const auto& it : items)
                {
                    const double weighted = it.score * weights[i];
                    auto existing = result_scores.find(it.item);
                    if (existing == result_scores.end())
                    {
                        result_scores.emplace(it.item, weighted);
                    }
                    else
                    {
                        existing->second = aggregate_scores(aggregate, existing->second, weighted);
                    }
                }
            }
        }
        else if (is_inter)
        {
            const auto* first = keys.empty() ? nullptr : get_zset_const(keys.front());
            if (first)
            {
                const auto first_items = first->values.range_by_rank(0, -1);
                for (const auto& it : first_items)
                {
                    result_scores.emplace(it.item, it.score * weights[0]);
                }

                for (std::size_t i = 1; i < keys.size(); ++i)
                {
                    const auto* next = get_zset_const(keys[i]);
                    if (!next)
                    {
                        result_scores.clear();
                        break;
                    }

                    std::unordered_map<std::string, double> next_scores;
                    for (const auto& it : next->values.range_by_rank(0, -1))
                    {
                        next_scores.emplace(it.item, it.score * weights[i]);
                    }

                    std::vector<std::string> missing;
                    for (auto& kv : result_scores)
                    {
                        auto found = next_scores.find(kv.first);
                        if (found == next_scores.end())
                        {
                            missing.push_back(kv.first);
                        }
                        else
                        {
                            kv.second = aggregate_scores(aggregate, kv.second, found->second);
                        }
                    }

                    for (const auto& member : missing)
                    {
                        result_scores.erase(member);
                    }
                    if (result_scores.empty())
                    {
                        break;
                    }
                }
            }
        }
        else
        {
            const auto* first = keys.empty() ? nullptr : get_zset_const(keys.front());
            if (first)
            {
                for (const auto& it : first->values.range_by_rank(0, -1))
                {
                    result_scores.emplace(it.item, it.score);
                }

                for (std::size_t i = 1; i < keys.size(); ++i)
                {
                    const auto* next = get_zset_const(keys[i]);
                    if (!next)
                    {
                        continue;
                    }
                    for (const auto& it : next->values.range_by_rank(0, -1))
                    {
                        result_scores.erase(it.item);
                    }
                    if (result_scores.empty())
                    {
                        break;
                    }
                }
            }
        }

        std::vector<SortedSet::Item> items;
        items.reserve(result_scores.size());
        for (const auto& kv : result_scores)
        {
            items.push_back({ kv.first, kv.second });
        }
        std::sort(items.begin(), items.end(),
            [](const SortedSet::Item& lhs, const SortedSet::Item& rhs) {
                if (lhs.score != rhs.score)
                {
                    return lhs.score < rhs.score;
                }
                return lhs.item < rhs.item;
            });

        ListObject out = flatten_items(items, withscores);
        return StoreValue { std::move(out) };
    }
    case CommandType::SAdd:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* set_obj = get_or_create_set(key->to_string());
        if (!set_obj)
        {
            return std::nullopt;
        }

        int64_t added = 0;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto member = get_text_arg(i);
            if (!member)
            {
                return std::nullopt;
            }
            if (set_obj->values.emplace(*member).second)
            {
                ++added;
            }
        }
        return StoreValue { StringObject::from(added) };
    }
    case CommandType::SRem:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* set_obj = get_set(key->to_string());
        if (!set_obj)
        {
            return StoreValue { StringObject::from(0) };
        }

        int64_t removed = 0;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto member = get_text_arg(i);
            if (!member)
            {
                return std::nullopt;
            }
            removed += static_cast<int64_t>(set_obj->values.erase(*member));
        }
        erase_if_set_empty(key->to_string());
        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::SPop:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const bool has_count = command.arguments.size() > 1;
        auto* set_obj = get_set(key->to_string());

        if (!has_count)
        {
            if (!set_obj || set_obj->values.empty())
            {
                return std::nullopt;
            }

            auto members = collect_members(*set_obj);
            std::uniform_int_distribution<std::size_t> dist(0, members.size() - 1);
            const std::string picked = members[dist(random_engine())];
            set_obj->values.erase(picked);
            erase_if_set_empty(key->to_string());
            return StoreValue { StringObject::from(picked) };
        }

        auto count_text = get_text_arg(1);
        if (!count_text)
        {
            return std::nullopt;
        }
        auto parsed_count = parse_int64_token(*count_text);
        if (!parsed_count || *parsed_count < 0)
        {
            return std::nullopt;
        }

        ListObject out;
        if (!set_obj || set_obj->values.empty() || *parsed_count == 0)
        {
            return StoreValue { std::move(out) };
        }

        auto members = collect_members(*set_obj);
        std::shuffle(members.begin(), members.end(), random_engine());
        const std::size_t take = std::min<std::size_t>(
            static_cast<std::size_t>(*parsed_count), members.size());

        for (std::size_t i = 0; i < take; ++i)
        {
            out.values.push_back(StringObject::from(members[i]));
            set_obj->values.erase(members[i]);
        }
        erase_if_set_empty(key->to_string());
        return StoreValue { std::move(out) };
    }
    case CommandType::SIsMember:
    {
        const auto* key = get_identifier_arg(0);
        auto member = get_text_arg(1);
        if (!key || !member)
        {
            return std::nullopt;
        }

        const auto* set_obj = get_set_const(key->to_string());
        const bool exists = set_obj && set_obj->values.find(*member) != set_obj->values.end();
        return StoreValue { StringObject::from(exists ? 1 : 0) };
    }
    case CommandType::SMIsMember:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        const auto* set_obj = get_set_const(key->to_string());

        ListObject out;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto member = get_text_arg(i);
            if (!member)
            {
                return std::nullopt;
            }
            const bool exists = set_obj && set_obj->values.find(*member) != set_obj->values.end();
            out.values.push_back(StringObject::from(exists ? 1 : 0));
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::SMembers:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* set_obj = get_set_const(key->to_string());
        if (!set_obj)
        {
            return StoreValue { ListObject { } };
        }
        return StoreValue { list_from_members(collect_members(*set_obj), true) };
    }
    case CommandType::SCard:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* set_obj = get_set_const(key->to_string());
        const int64_t size = set_obj ? static_cast<int64_t>(set_obj->values.size()) : int64_t { 0 };
        return StoreValue { StringObject::from(size) };
    }
    case CommandType::SRandMember:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }
        const auto* set_obj = get_set_const(key->to_string());

        const bool has_count = command.arguments.size() > 1;
        if (!has_count)
        {
            if (!set_obj || set_obj->values.empty())
            {
                return std::nullopt;
            }
            auto members = collect_members(*set_obj);
            std::uniform_int_distribution<std::size_t> dist(0, members.size() - 1);
            return StoreValue { StringObject::from(members[dist(random_engine())]) };
        }

        auto count_text = get_text_arg(1);
        if (!count_text)
        {
            return std::nullopt;
        }
        auto parsed_count = parse_int64_token(*count_text);
        if (!parsed_count)
        {
            return std::nullopt;
        }

        ListObject out;
        if (!set_obj || set_obj->values.empty() || *parsed_count == 0)
        {
            return StoreValue { std::move(out) };
        }

        auto members = collect_members(*set_obj);
        if (*parsed_count > 0)
        {
            std::shuffle(members.begin(), members.end(), random_engine());
            const std::size_t take = std::min<std::size_t>(
                static_cast<std::size_t>(*parsed_count), members.size());
            for (std::size_t i = 0; i < take; ++i)
            {
                out.values.push_back(StringObject::from(members[i]));
            }
        }
        else
        {
            const std::size_t take = static_cast<std::size_t>(-*parsed_count);
            std::uniform_int_distribution<std::size_t> dist(0, members.size() - 1);
            for (std::size_t i = 0; i < take; ++i)
            {
                out.values.push_back(
                    StringObject::from(members[dist(random_engine())]));
            }
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::SMove:
    {
        const auto* source = get_identifier_arg(0);
        const auto* destination = get_identifier_arg(1);
        auto member = get_text_arg(2);
        if (!source || !destination || !member)
        {
            return std::nullopt;
        }

        if (source->to_string() == destination->to_string())
        {
            const auto* set_obj = get_set_const(source->to_string());
            const bool exists = set_obj && set_obj->values.find(*member) != set_obj->values.end();
            return StoreValue { StringObject::from(exists ? 1 : 0) };
        }

        auto* source_set = get_set(source->to_string());
        if (!source_set)
        {
            return StoreValue { StringObject::from(0) };
        }
        auto it = source_set->values.find(*member);
        if (it == source_set->values.end())
        {
            return StoreValue { StringObject::from(0) };
        }

        source_set->values.erase(it);
        auto* dest_set = get_or_create_set(destination->to_string());
        if (!dest_set)
        {
            return std::nullopt;
        }
        dest_set->values.insert(*member);
        erase_if_set_empty(source->to_string());
        return StoreValue { StringObject::from(1) };
    }
    case CommandType::SUnion:
    case CommandType::SInter:
    case CommandType::SDiff:
    {
        const bool is_union = command.type == CommandType::SUnion;
        const bool is_inter = command.type == CommandType::SInter;
        std::size_t idx = 0;

        std::vector<std::string> keys;
        keys.reserve(command.arguments.size() - idx);
        for (std::size_t i = idx; i < command.arguments.size(); ++i)
        {
            const auto* k = get_identifier_arg(i);
            if (!k)
            {
                return std::nullopt;
            }
            keys.push_back(k->to_string());
        }
        if (keys.empty())
        {
            return std::nullopt;
        }

        SetObject result;
        if (is_union)
        {
            for (const auto& key_name : keys)
            {
                const auto* set_obj = get_set_const(key_name);
                if (!set_obj)
                {
                    continue;
                }
                result.values.insert(set_obj->values.begin(), set_obj->values.end());
            }
        }
        else if (is_inter)
        {
            const auto* first = get_set_const(keys.front());
            if (first)
            {
                result.values = first->values;
                for (std::size_t i = 1; i < keys.size(); ++i)
                {
                    const auto* next = get_set_const(keys[i]);
                    if (!next)
                    {
                        result.values.clear();
                        break;
                    }
                    for (auto it = result.values.begin(); it != result.values.end();)
                    {
                        if (next->values.find(*it) == next->values.end())
                        {
                            it = result.values.erase(it);
                        }
                        else
                        {
                            ++it;
                        }
                    }
                    if (result.values.empty())
                    {
                        break;
                    }
                }
            }
        }
        else
        {
            const auto* first = get_set_const(keys.front());
            if (first)
            {
                result.values = first->values;
                for (std::size_t i = 1; i < keys.size(); ++i)
                {
                    const auto* next = get_set_const(keys[i]);
                    if (!next)
                    {
                        continue;
                    }
                    for (const auto& member : next->values)
                    {
                        result.values.erase(member);
                    }
                    if (result.values.empty())
                    {
                        break;
                    }
                }
            }
        }

        return StoreValue { list_from_members(collect_members(result), true) };
    }
    case CommandType::SInterCard:
    {
        if (command.arguments.size() < 2)
        {
            return std::nullopt;
        }

        auto numkeys_text = get_text_arg(0);
        if (!numkeys_text)
        {
            return std::nullopt;
        }
        auto numkeys = parse_size_token(*numkeys_text);
        if (!numkeys || *numkeys == 0)
        {
            return std::nullopt;
        }

        if (command.arguments.size() < 1 + *numkeys)
        {
            return std::nullopt;
        }

        std::vector<std::string> keys;
        keys.reserve(*numkeys);
        std::size_t idx = 1;
        for (std::size_t i = 0; i < *numkeys; ++i)
        {
            auto key_name = get_text_arg(idx++);
            if (!key_name)
            {
                return std::nullopt;
            }
            keys.push_back(*key_name);
        }

        std::size_t limit = std::numeric_limits<std::size_t>::max();
        if (idx < command.arguments.size())
        {
            auto keyword = get_text_arg(idx++);
            auto limit_text = idx < command.arguments.size() ? get_text_arg(idx++) : std::nullopt;
            if (!keyword || !limit_text || to_upper(*keyword) != "LIMIT")
            {
                return std::nullopt;
            }
            auto parsed_limit = parse_size_token(*limit_text);
            if (!parsed_limit)
            {
                return std::nullopt;
            }
            if (*parsed_limit > 0)
            {
                limit = *parsed_limit;
            }
        }
        if (idx != command.arguments.size())
        {
            return std::nullopt;
        }

        const auto* first = get_set_const(keys.front());
        if (!first || first->values.empty())
        {
            return StoreValue { StringObject::from(0) };
        }

        std::size_t count = 0;
        for (const auto& member : first->values)
        {
            bool present = true;
            for (std::size_t i = 1; i < keys.size(); ++i)
            {
                const auto* next = get_set_const(keys[i]);
                if (!next || next->values.find(member) == next->values.end())
                {
                    present = false;
                    break;
                }
            }
            if (present)
            {
                ++count;
                if (count >= limit)
                {
                    break;
                }
            }
        }

        return StoreValue { StringObject::from(static_cast<int64_t>(count)) };
    }
    case CommandType::HSet:
    {
        const auto* key = get_identifier_arg(0);
        if (!key || command.arguments.size() < 3 || ((command.arguments.size() - 1) % 2 != 0))
        {
            return std::nullopt;
        }

        auto* hash_obj = get_or_create_hash(key->to_string());
        if (!hash_obj)
        {
            return std::nullopt;
        }

        int64_t added = 0;
        for (std::size_t i = 1; i < command.arguments.size(); i += 2)
        {
            auto field = get_text_arg(i);
            auto value = get_text_arg(i + 1);
            if (!field || !value)
            {
                return std::nullopt;
            }

            auto [it, inserted] = hash_obj->values.emplace(*field, StringObject::from(*value));
            if (inserted)
            {
                ++added;
            }
            else
            {
                it->second = StringObject::from(*value);
            }
        }

        return StoreValue { StringObject::from(added) };
    }
    case CommandType::HSetNx:
    {
        const auto* key = get_identifier_arg(0);
        auto field = get_text_arg(1);
        auto value = get_text_arg(2);
        if (!key || !field || !value)
        {
            return std::nullopt;
        }

        auto* hash_obj = get_or_create_hash(key->to_string());
        if (!hash_obj)
        {
            return std::nullopt;
        }
        const bool inserted = hash_obj->values.emplace(*field, StringObject::from(*value)).second;
        return StoreValue { StringObject::from(inserted ? 1 : 0) };
    }
    case CommandType::HGet:
    {
        const auto* key = get_identifier_arg(0);
        auto field = get_text_arg(1);
        if (!key || !field)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        if (!hash_obj)
        {
            return std::nullopt;
        }
        auto it = hash_obj->values.find(*field);
        if (it == hash_obj->values.end())
        {
            return std::nullopt;
        }
        return StoreValue { it->second };
    }
    case CommandType::HMGet:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        ListObject out;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto field = get_text_arg(i);
            if (!field)
            {
                return std::nullopt;
            }
            if (hash_obj)
            {
                auto it = hash_obj->values.find(*field);
                if (it != hash_obj->values.end())
                {
                    out.values.push_back(it->second);
                    continue;
                }
            }
            out.values.push_back(StringObject::from("nil"));
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::HGetAll:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        ListObject out;
        if (!hash_obj)
        {
            return StoreValue { std::move(out) };
        }

        auto fields = collect_hash_fields(*hash_obj);
        std::sort(fields.begin(), fields.end());
        for (const auto& field : fields)
        {
            out.values.push_back(StringObject::from(field));
            out.values.push_back(hash_obj->values.at(field));
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::HDel:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        auto* hash_obj = get_hash(key->to_string());
        if (!hash_obj)
        {
            return StoreValue { StringObject::from(0) };
        }

        int64_t removed = 0;
        for (std::size_t i = 1; i < command.arguments.size(); ++i)
        {
            auto field = get_text_arg(i);
            if (!field)
            {
                return std::nullopt;
            }
            removed += static_cast<int64_t>(hash_obj->values.erase(*field));
        }
        erase_if_hash_empty(key->to_string());
        return StoreValue { StringObject::from(removed) };
    }
    case CommandType::HExists:
    {
        const auto* key = get_identifier_arg(0);
        auto field = get_text_arg(1);
        if (!key || !field)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        const bool exists = hash_obj && hash_obj->values.find(*field) != hash_obj->values.end();
        return StoreValue { StringObject::from(exists ? 1 : 0) };
    }
    case CommandType::HLen:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        const int64_t size = hash_obj ? static_cast<int64_t>(hash_obj->values.size()) : int64_t { 0 };
        return StoreValue { StringObject::from(size) };
    }
    case CommandType::HKeys:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        ListObject out;
        if (!hash_obj)
        {
            return StoreValue { std::move(out) };
        }

        auto fields = collect_hash_fields(*hash_obj);
        std::sort(fields.begin(), fields.end());
        for (const auto& field : fields)
        {
            out.values.push_back(StringObject::from(field));
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::HVals:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        ListObject out;
        if (!hash_obj)
        {
            return StoreValue { std::move(out) };
        }

        auto fields = collect_hash_fields(*hash_obj);
        std::sort(fields.begin(), fields.end());
        for (const auto& field : fields)
        {
            out.values.push_back(hash_obj->values.at(field));
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::HIncrBy:
    {
        const auto* key = get_identifier_arg(0);
        auto field = get_text_arg(1);
        auto increment_text = get_text_arg(2);
        if (!key || !field || !increment_text)
        {
            return std::nullopt;
        }

        auto increment = parse_int64_token(*increment_text);
        if (!increment)
        {
            return std::nullopt;
        }

        auto* hash_obj = get_or_create_hash(key->to_string());
        if (!hash_obj)
        {
            return std::nullopt;
        }

        int64_t current = 0;
        if (auto it = hash_obj->values.find(*field); it != hash_obj->values.end())
        {
            auto current_int = it->second.as_int();
            if (!current_int)
            {
                return std::nullopt;
            }
            current = *current_int;
        }

        const int64_t updated = current + *increment;
        hash_obj->values[*field] = StringObject::from(updated);
        return StoreValue { StringObject::from(updated) };
    }
    case CommandType::HRandField:
    {
        const auto* key = get_identifier_arg(0);
        if (!key)
        {
            return std::nullopt;
        }

        const bool has_count = command.arguments.size() > 1;
        int64_t count = 1;
        if (has_count)
        {
            auto count_text = get_text_arg(1);
            if (!count_text)
            {
                return std::nullopt;
            }
            auto parsed_count = parse_int64_token(*count_text);
            if (!parsed_count)
            {
                return std::nullopt;
            }
            count = *parsed_count;
        }

        bool withvalues = false;
        if (command.arguments.size() > 2)
        {
            auto withvalues_text = get_text_arg(2);
            if (!withvalues_text || to_upper(*withvalues_text) != "WITHVALUES")
            {
                return std::nullopt;
            }
            withvalues = true;
        }
        if (!has_count && withvalues)
        {
            return std::nullopt;
        }

        const auto* hash_obj = get_hash_const(key->to_string());
        if (!hash_obj || hash_obj->values.empty())
        {
            if (has_count)
            {
                return StoreValue { ListObject { } };
            }
            return std::nullopt;
        }

        auto fields = collect_hash_fields(*hash_obj);
        if (!has_count)
        {
            std::uniform_int_distribution<std::size_t> dist(0, fields.size() - 1);
            return StoreValue { StringObject::from(fields[dist(random_engine())]) };
        }

        ListObject out;
        if (count == 0)
        {
            return StoreValue { std::move(out) };
        }

        if (count > 0)
        {
            std::shuffle(fields.begin(), fields.end(), random_engine());
            const std::size_t take = std::min<std::size_t>(static_cast<std::size_t>(count), fields.size());
            for (std::size_t i = 0; i < take; ++i)
            {
                out.values.push_back(StringObject::from(fields[i]));
                if (withvalues)
                {
                    out.values.push_back(hash_obj->values.at(fields[i]));
                }
            }
            return StoreValue { std::move(out) };
        }

        if (count == std::numeric_limits<int64_t>::min())
        {
            return std::nullopt;
        }
        const std::size_t take = static_cast<std::size_t>(-count);
        std::uniform_int_distribution<std::size_t> dist(0, fields.size() - 1);
        for (std::size_t i = 0; i < take; ++i)
        {
            const auto& field = fields[dist(random_engine())];
            out.values.push_back(StringObject::from(field));
            if (withvalues)
            {
                out.values.push_back(hash_obj->values.at(field));
            }
        }
        return StoreValue { std::move(out) };
    }
    case CommandType::Replay:
        return std::nullopt;
    case CommandType::Unknown:
        return std::nullopt;
    }

    return std::nullopt;
}

std::vector<std::optional<Store::Value>>
Store::execute(const std::vector<Command>& commands)
{
    std::vector<std::optional<Store::Value>> results;
    results.reserve(commands.size());

    for (const auto& cmd : commands)
    {
        results.push_back(execute(cmd));
    }

    return results;
}

std::vector<std::pair<Store::Key, Store::Value>> Store::export_entries() const
{
    std::vector<std::pair<Key, Value>> out;
    out.reserve(values_.size());
    for (const auto& entry : values_)
    {
        out.emplace_back(entry.first, entry.second);
    }
    std::sort(out.begin(), out.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.first < rhs.first;
    });
    return out;
}

void Store::import_entries(std::vector<std::pair<Key, Value>> entries)
{
    values_.clear();
    values_.reserve(entries.size());
    for (auto& entry : entries)
    {
        values_.emplace(std::move(entry.first), std::move(entry.second));
    }
}
