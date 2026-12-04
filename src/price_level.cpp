#include "../include/price_level.hpp"

void PriceLevel::push_back(OrderPool& pool, uint32_t idx) {
    OrderNode& node = pool[idx];
    node.prev = tail_;
    node.next = kNil;
    if (tail_ != kNil) pool[tail_].next = idx;
    else               head_ = idx;
    tail_ = idx;
    total_qty_ += node.order.quantity;
}

void PriceLevel::unlink(OrderPool& pool, uint32_t idx) {
    OrderNode& node = pool[idx];
    if (node.prev != kNil) pool[node.prev].next = node.next;
    else                   head_ = node.next;
    if (node.next != kNil) pool[node.next].prev = node.prev;
    else                   tail_ = node.prev;
    total_qty_ -= node.order.quantity;
    node.prev = node.next = kNil;
}
