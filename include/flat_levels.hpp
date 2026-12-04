#pragma once

#include "price_level.hpp"
#include <algorithm>
#include <type_traits>
#include <utility>
#include <vector>

// Flat, contiguous price ladder for one side of the book.
//
// Levels live in a sorted std::vector<pair<price, PriceLevel>> instead of a
// node-based std::map. The vector is ordered WORST price first, BEST price
// last, so the operations the matching loop does most often all happen at the
// back of the vector:
//
//   best level            -> back()           O(1)
//   remove best level     -> pop_back()       O(1), no shifting
//   new level near touch  -> insert near end  O(k), k = levels better than it
//   lookup by price       -> binary search    O(log L), cache-friendly
//
// Real books are dense around the touch, so k is small in practice, and the
// contiguous layout avoids the pointer chasing and per-node allocation of a
// red-black tree.
//
// WorseThan(a, b) is true when price a is worse than price b for this side:
//   bids: std::less<double>    (a lower bid is worse)
//   asks: std::greater<double> (a higher ask is worse)
template <typename WorseThan>
class FlatLevels {
public:
    using value_type = std::pair<double, PriceLevel>;

    // Levels are shifted and relocated by value inside the vector. PriceLevel
    // holds only pool indices (no pointers or iterators), so this is safe and
    // cheap; keep it that way.
    static_assert(std::is_trivially_copyable_v<PriceLevel>,
                  "PriceLevel must stay trivially copyable: it is relocated "
                  "by value when the ladder shifts or grows");

    bool   empty() const { return levels_.empty(); }
    size_t size()  const { return levels_.size(); }

    double            best_price() const { return levels_.back().first; }
    PriceLevel&       best_level()       { return levels_.back().second; }
    const PriceLevel& best_level() const { return levels_.back().second; }
    void              pop_best()         { levels_.pop_back(); }

    // Returns the level at `price`, creating an empty one in sorted position
    // if it does not exist yet.
    PriceLevel& get_or_insert(double price) {
        auto it = lower_bound(price);
        if (it != levels_.end() && it->first == price) return it->second;
        return levels_.emplace(it, price, PriceLevel{})->second;
    }

    PriceLevel* find(double price) {
        auto it = lower_bound(price);
        return (it != levels_.end() && it->first == price) ? &it->second : nullptr;
    }

    const PriceLevel* find(double price) const {
        auto it = lower_bound(price);
        return (it != levels_.end() && it->first == price) ? &it->second : nullptr;
    }

    void erase(double price) {
        auto it = lower_bound(price);
        if (it != levels_.end() && it->first == price) levels_.erase(it);
    }

private:
    std::vector<value_type> levels_;

    // First element whose price is not worse than `price`.
    auto lower_bound(double price) {
        return std::lower_bound(levels_.begin(), levels_.end(), price,
            [](const value_type& lvl, double p) { return WorseThan{}(lvl.first, p); });
    }
    auto lower_bound(double price) const {
        return std::lower_bound(levels_.begin(), levels_.end(), price,
            [](const value_type& lvl, double p) { return WorseThan{}(lvl.first, p); });
    }
};
