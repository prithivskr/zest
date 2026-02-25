#pragma once

#include "common/transparent_string.h"

#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class SortedSet
{
public:
    static constexpr int MAX_LEVEL = 32;
    static constexpr double PROBABILITY = 0.25;

    struct Item
    {
        std::string item;
        double score;
    };

    SortedSet();
    ~SortedSet();

    SortedSet(const SortedSet& other);
    SortedSet& operator=(const SortedSet& other);

    SortedSet(SortedSet&& other);
    SortedSet& operator=(SortedSet&& other);

    bool add(std::string_view item, double score);
    bool remove(std::string_view item);

    double increment(std::string_view item, double delta);

    std::optional<double> score(std::string_view item) const;
    std::optional<std::size_t> rank(std::string_view item) const;

    std::size_t cardinality() const;
    std::size_t count(const std::pair<double, double>& range) const;

    std::vector<Item>
    range_by_rank(long long start, long long stop, std::size_t offset = 0,
        std::size_t count = std::numeric_limits<std::size_t>::max(),
        bool reverse = false) const;

    std::vector<Item>
    range_by_score(const std::pair<double, double>& range, std::size_t offset = 0,
        std::size_t count = std::numeric_limits<std::size_t>::max(),
        bool reverse = false) const;

private:
    struct SkipNode
    {
        std::string item;
        double score;

        struct Level
        {
            SkipNode* forward = nullptr;
            std::size_t span = 0;
        };

        std::vector<Level> levels;

        SkipNode(std::string_view i, double s, int level)
            : item(i)
            , score(s)
            , levels(level)
        { }
    };

    std::unique_ptr<SkipNode> head_;
    SkipNode* tail_ = nullptr;

    int level_ = 1;
    std::size_t size_ = 0;

    std::unordered_map<std::string, double, zest::TransparentStringHash,
        zest::TransparentStringEqual>
        scores_;

    mutable std::mt19937 rng_;
    mutable std::uniform_real_distribution<double> dist_ { 0.0, 1.0 };

    int random_level() const;
    bool score_in_range(double score,
        const std::pair<double, double>& range) const;
    bool comes_before(std::string_view ia, double sa, std::string_view ib,
        double sb) const;

    void sl_insert(std::string_view item, double score);
    bool sl_remove(std::string_view item, double score);

    void find_update_nodes(double score, std::string_view member,
        SkipNode* update[], std::size_t rank[]) const;

    std::size_t sl_get_rank(std::string_view item, double score) const;
    SkipNode* sl_get_by_rank(std::size_t rank) const;

    SkipNode* first_in_range(const std::pair<double, double>& range) const;
    void normalize_indices(long long& start, long long& stop) const;

    void free_nodes();
    void reset_to_empty();
};
