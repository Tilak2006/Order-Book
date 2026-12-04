#pragma once

#include "order_pool.hpp"
#include <cstdint>

// FIFO queue of resting orders at one price.
//
// The queue is intrusive: orders live in the OrderPool and are linked through
// their nodes' prev/next indices, so a level is just head, tail and a running
// quantity (24 bytes, trivially copyable). Push, pop and unlink from the
// middle (cancel) are O(1) and never allocate.
class PriceLevel {
public:
    // Append the order in pool slot `idx` to the back of the queue.
    void push_back(OrderPool& pool, uint32_t idx);

    // Remove slot `idx` from anywhere in the queue. Does not release it to the
    // pool; the caller owns that.
    void unlink(OrderPool& pool, uint32_t idx);

    // A fill of `qty` on the front order (its node quantity is updated by the
    // caller).
    void reduce(uint64_t qty) { total_qty_ -= qty; }

    uint32_t front()          const { return head_; }
    bool     is_empty()       const { return head_ == kNil; }
    uint64_t total_quantity() const { return total_qty_; }

private:
    uint32_t head_      = kNil;
    uint32_t tail_      = kNil;
    uint64_t total_qty_ = 0;
};
