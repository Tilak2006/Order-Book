#pragma once

#include "order.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

// Null handle for pool indices and intrusive links.
inline constexpr uint32_t kNil = UINT32_MAX;

// One slot in the pool. `prev`/`next` link the node into its price level's
// FIFO queue while the order rests; while the node is free, `next` links it
// into the pool's free list instead.
struct OrderNode {
    Order    order{};
    uint32_t prev = kNil;
    uint32_t next = kNil;
};

// Slab allocator for resting orders.
//
// All nodes live in one contiguous std::vector and are addressed by 32-bit
// index, never by pointer, so growing the slab (which relocates it) cannot
// invalidate any handle held by a price level or the ID map. Free nodes form
// an intrusive LIFO list threaded through `next`: acquire and release are
// O(1), touch one node, and never call the system allocator. LIFO reuse also
// hands back the most recently freed (cache-warm) node first.
//
// The slab is value-initialised up front, so every page it covers is touched
// at construction time instead of on the hot path. It grows (doubling) only if
// more orders rest at once than the capacity it was built with.
class OrderPool {
public:
    explicit OrderPool(uint32_t initial_capacity = 1u << 16) { reserve(initial_capacity); }

    uint32_t acquire(const Order& order) {
        if (free_head_ == kNil) reserve(nodes_.empty() ? 1024u : static_cast<uint32_t>(nodes_.size() * 2));
        uint32_t idx = free_head_;
        OrderNode& node = nodes_[idx];
        free_head_ = node.next;
        node.order = order;
        node.prev = node.next = kNil;
        ++in_use_;
        return idx;
    }

    void release(uint32_t idx) {
        nodes_[idx].next = free_head_;
        free_head_ = idx;
        --in_use_;
    }

    OrderNode&       operator[](uint32_t idx)       { return nodes_[idx]; }
    const OrderNode& operator[](uint32_t idx) const { return nodes_[idx]; }

    size_t in_use()   const { return in_use_; }
    size_t capacity() const { return nodes_.size(); }

    // Ensure at least `n` nodes exist; new nodes go on the free list so that
    // the lowest new index is handed out first.
    void reserve(uint32_t n) {
        uint32_t old = static_cast<uint32_t>(nodes_.size());
        if (n <= old) return;
        nodes_.resize(n);
        for (uint32_t i = n; i-- > old;) {
            nodes_[i].next = free_head_;
            free_head_ = i;
        }
    }

private:
    std::vector<OrderNode> nodes_;
    uint32_t free_head_ = kNil;
    size_t   in_use_    = 0;
};
