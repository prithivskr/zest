#include "sorted_set.h"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

SortedSet::SortedSet()
    : head_(std::make_unique<SkipNode>("", 0.0, MAX_LEVEL))
    , rng_(static_cast<std::mt19937::result_type>(
          std::chrono::steady_clock::now().time_since_epoch().count()))
{ }

SortedSet::SortedSet(const SortedSet& other)
    : SortedSet()
{
    const auto items = other.range_by_rank(0, -1);
    for (const auto& it : items)
    {
        add(it.item, it.score);
    }
}

SortedSet& SortedSet::operator=(const SortedSet& other)
{
    if (this == &other)
    {
        return *this;
    }

    free_nodes();
    scores_.clear();
    const auto items = other.range_by_rank(0, -1);
    for (const auto& it : items)
    {
        add(it.item, it.score);
    }

    return *this;
}

SortedSet::SortedSet(SortedSet&& other)
    : head_(std::move(other.head_))
    , tail_(other.tail_)
    , level_(other.level_)
    , size_(other.size_)
    , scores_(std::move(other.scores_))
    , rng_(std::move(other.rng_))
    , dist_(other.dist_)
{
    other.reset_to_empty();
}

SortedSet& SortedSet::operator=(SortedSet&& other)
{
    if (this == &other)
    {
        return *this;
    }

    free_nodes();

    head_ = std::move(other.head_);
    tail_ = other.tail_;
    level_ = other.level_;
    size_ = other.size_;
    scores_ = std::move(other.scores_);
    rng_ = std::move(other.rng_);
    dist_ = other.dist_;

    other.reset_to_empty();
    return *this;
}

SortedSet::~SortedSet() { free_nodes(); }

void SortedSet::free_nodes()
{
    if (!head_)
    {
        return;
    }

    SkipNode* node = head_->levels[0].forward;
    while (node)
    {
        SkipNode* next = node->levels[0].forward;
        delete node;
        node = next;
    }

    for (auto& lvl : head_->levels)
    {
        lvl.forward = nullptr;
        lvl.span = 0;
    }

    tail_ = nullptr;
    level_ = 1;
    size_ = 0;
}

void SortedSet::reset_to_empty()
{
    head_ = std::make_unique<SkipNode>("", 0.0, MAX_LEVEL);
    tail_ = nullptr;
    level_ = 1;
    size_ = 0;
    scores_.clear();
}

bool SortedSet::add(std::string_view item, double score)
{
    auto it = scores_.find(item);

    if (it != scores_.end())
    {
        if (it->second != score)
        {
            sl_remove(item, it->second);
            sl_insert(item, score);

            it->second = score;
        }

        return false;
    }

    sl_insert(item, score);
    scores_.emplace(item, score);
    return true;
}

bool SortedSet::remove(std::string_view item)
{
    auto it = scores_.find(item);

    if (it == scores_.end())
    {
        return false;
    }

    sl_remove(item, it->second);
    scores_.erase(it);
    return true;
}

double SortedSet::increment(std::string_view item, double delta)
{
    auto it = scores_.find(item);

    if (it == scores_.end())
    {
        add(item, delta);
        return delta;
    }

    double new_score = it->second + delta;
    sl_remove(item, it->second);
    sl_insert(item, new_score);

    it->second = new_score;
    return new_score;
}

std::optional<double> SortedSet::score(std::string_view item) const
{
    auto it = scores_.find(item);

    if (it == scores_.end())
    {
        return std::nullopt;
    }
    return it->second;
}

std::optional<std::size_t> SortedSet::rank(std::string_view item) const
{
    auto it = scores_.find(item);
    if (it == scores_.end())
    {
        return std::nullopt;
    }

    std::size_t r = sl_get_rank(item, it->second);
    if (r == 0)
    {
        return std::nullopt;
    }

    return r - 1;
}

std::size_t SortedSet::cardinality() const { return size_; }

std::size_t SortedSet::count(const std::pair<double, double>& range) const
{
    std::size_t n = 0;
    SkipNode* node = first_in_range(range);

    while (node && score_in_range(node->score, range))
    {
        ++n;
        node = node->levels[0].forward;
    }

    return n;
}

void SortedSet::normalize_indices(long long& start, long long& stop) const
{
    long long n = static_cast<long long>(size_);

    if (start < 0)
    {
        start = std::max(0LL, n + start);
    }

    if (stop < 0)
    {
        stop = n + stop;
    }

    if (stop >= n)
    {
        stop = n - 1;
    }
}

std::vector<SortedSet::Item>
SortedSet::range_by_rank(long long start, long long stop, std::size_t offset,
    std::size_t count, bool reverse) const
{
    normalize_indices(start, stop);
    if (size_ == 0 || start > stop)
        return { };

    std::size_t from, to;
    if (!reverse)
    {
        from = static_cast<std::size_t>(start) + 1;
        to = static_cast<std::size_t>(stop) + 1;
    }
    else
    {
        from = size_ - static_cast<std::size_t>(stop);
        to = size_ - static_cast<std::size_t>(start);
    }

    from += offset;
    if (from > to)
        return { };

    std::vector<Item> res;
    SkipNode* node = sl_get_by_rank(from);
    std::size_t seen = 0;

    while (node && from + seen <= to && seen < count)
    {
        ++seen;

        res.push_back({ node->item, node->score });
        node = node->levels[0].forward;
    }

    if (reverse)
        std::reverse(res.begin(), res.end());
    return res;
}

std::vector<SortedSet::Item>
SortedSet::range_by_score(const std::pair<double, double>& range,
    std::size_t offset, std::size_t count,
    bool reverse) const
{
    std::vector<Item> res;
    SkipNode* node = first_in_range(range);

    for (std::size_t i = 0; node && i < offset; ++i)
    {
        node = node->levels[0].forward;
    }

    std::size_t seen = 0;

    while (node && score_in_range(node->score, range) && seen < count)
    {
        ++seen;
        res.push_back({ node->item, node->score });
        node = node->levels[0].forward;
    }

    if (reverse)
        std::reverse(res.begin(), res.end());
    return res;
}

int SortedSet::random_level() const
{
    int lvl = 1;

    while (lvl < MAX_LEVEL && dist_(rng_) < PROBABILITY)
    {
        ++lvl;
    }

    return lvl;
}

bool SortedSet::score_in_range(double score,
    const std::pair<double, double>& range) const
{
    return score >= range.first && score <= range.second;
}

bool SortedSet::comes_before(std::string_view ia, double sa,
    std::string_view ib, double sb) const
{
    if (sa < sb)
        return true;
    if (sa > sb)
        return false;
    return ia < ib;
}

void SortedSet::find_update_nodes(double score, std::string_view item,
    SkipNode* update[],
    std::size_t rank[]) const
{
    SkipNode* p = head_.get();

    for (int i = level_ - 1; i >= 0; --i)
    {
        rank[i] = (i == level_ - 1) ? 0 : rank[i + 1];

        while (p->levels[i].forward && comes_before(p->levels[i].forward->item, p->levels[i].forward->score, item, score))
        {
            rank[i] += p->levels[i].span;
            p = p->levels[i].forward;
        }

        update[i] = p;
    }
}

void SortedSet::sl_insert(std::string_view item, double score)
{
    SkipNode* update[MAX_LEVEL];
    std::size_t rank[MAX_LEVEL] = { };
    find_update_nodes(score, item, update, rank);

    int new_level = random_level();
    if (new_level > level_)
    {
        for (int i = level_; i < new_level; ++i)
        {
            rank[i] = 0;
            update[i] = head_.get();
            update[i]->levels[i].span = size_;
        }

        level_ = new_level;
    }

    auto* node = new SkipNode(item, score, new_level);

    for (int i = 0; i < new_level; ++i)
    {
        node->levels[i].forward = update[i]->levels[i].forward;
        update[i]->levels[i].forward = node;

        node->levels[i].span = update[i]->levels[i].span - (rank[0] - rank[i]);
        update[i]->levels[i].span = (rank[0] - rank[i]) + 1;
    }

    for (int i = new_level; i < level_; ++i)
    {
        ++update[i]->levels[i].span;
    }

    tail_ = head_.get();

    for (SkipNode* n = head_->levels[0].forward; n; n = n->levels[0].forward)
    {
        tail_ = n;
    }

    ++size_;
}

bool SortedSet::sl_remove(std::string_view item, double score)
{
    SkipNode* update[MAX_LEVEL];
    std::size_t rank[MAX_LEVEL] = { };
    find_update_nodes(score, item, update, rank);

    SkipNode* target = update[0]->levels[0].forward;
    if (!target || target->score != score || target->item != item)
    {
        return false;
    }

    for (int i = 0; i < level_; ++i)
    {
        if (update[i]->levels[i].forward != target)
        {
            --update[i]->levels[i].span;
        }
        else
        {
            update[i]->levels[i].span += target->levels[i].span - 1;
            update[i]->levels[i].forward = target->levels[i].forward;
        }
    }

    while (level_ > 1 && !head_->levels[level_ - 1].forward)
    {
        --level_;
    }

    delete target;
    --size_;

    return true;
}

std::size_t SortedSet::sl_get_rank(std::string_view item, double score) const
{
    SkipNode* cur = head_.get();
    std::size_t r = 0;

    for (int i = level_ - 1; i >= 0; --i)
    {
        while (cur->levels[i].forward && comes_before(cur->levels[i].forward->item, cur->levels[i].forward->score, item, score))
        {
            r += cur->levels[i].span;
            cur = cur->levels[i].forward;
        }

        if (cur->levels[i].forward && cur->levels[i].forward->score == score && cur->levels[i].forward->item == item)
        {
            return r + cur->levels[i].span;
        }
    }

    return 0;
}

SortedSet::SkipNode* SortedSet::sl_get_by_rank(std::size_t rank) const
{
    if (rank == 0 || rank > size_)
    {
        return nullptr;
    }

    SkipNode* cur = head_.get();
    std::size_t traversed = 0;

    for (int i = level_ - 1; i >= 0; --i)
    {
        while (cur->levels[i].forward && traversed + cur->levels[i].span <= rank)
        {
            traversed += cur->levels[i].span;
            cur = cur->levels[i].forward;

            if (traversed == rank)
            {
                return cur;
            }
        }
    }

    return nullptr;
}

SortedSet::SkipNode*
SortedSet::first_in_range(const std::pair<double, double>& range) const
{
    SkipNode* cur = head_.get();

    for (int i = level_ - 1; i >= 0; --i)
    {
        while (cur->levels[i].forward && cur->levels[i].forward->score < range.first)
        {
            cur = cur->levels[i].forward;
        }
    }

    SkipNode* node = cur->levels[0].forward;

    if (node && score_in_range(node->score, range))
    {
        return node;
    }

    return nullptr;
}
