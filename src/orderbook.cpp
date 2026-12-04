#include "../include/orderbook.hpp"

OrderBook::OrderBook(uint32_t expected_orders)
    : pool_(expected_orders), ids_(expected_orders) {
    trades_.reserve(1024);
}

const std::vector<Trade>& OrderBook::submit(Order order) {
    trades_.clear();

    switch (order.type) {
    case OrderType::CANCEL:
        cancel(order.order_id);
        break;

    case OrderType::MARKET:
        // Unfilled remainder is cancelled, never rested.
        if (order.side == Side::BUY) run_matching_loop(order, asks_);
        else                         run_matching_loop(order, bids_);
        break;

    case OrderType::LIMIT:
        if (order.quantity == 0) break;
        // Reject a duplicate of a resting ID before it can trade: otherwise
        // two live orders would share one cancel-index entry.
        if (ids_.find(order.order_id) != kNil) break;
        if (order.side == Side::BUY) run_matching_loop(order, asks_);
        else                         run_matching_loop(order, bids_);
        if (order.quantity > 0) rest(order);
        break;
    }
    return trades_;
}

void OrderBook::rest(const Order& order) {
    uint32_t idx = pool_.acquire(order);
    ids_.insert(order.order_id, idx);
    if (order.side == Side::BUY) bids_.get_or_insert(order.price).push_back(pool_, idx);
    else                         asks_.get_or_insert(order.price).push_back(pool_, idx);
}

bool OrderBook::cancel(uint64_t order_id) {
    uint32_t idx = ids_.find(order_id);
    if (idx == kNil) return false;

    const Order& o = pool_[idx].order;
    auto remove_from = [&](auto& levels) {
        if (PriceLevel* level = levels.find(o.price)) {
            level->unlink(pool_, idx);
            if (level->is_empty()) levels.erase(o.price);
        }
    };
    if (o.side == Side::BUY) remove_from(bids_);
    else                     remove_from(asks_);

    ids_.erase(order_id);
    pool_.release(idx);
    return true;
}

std::optional<double> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.best_price();
}

std::optional<double> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.best_price();
}

std::optional<double> OrderBook::spread() const {
    auto bid = best_bid();
    auto ask = best_ask();
    if (!bid || !ask) return std::nullopt;
    return *ask - *bid;
}

uint64_t OrderBook::bid_quantity_at(double price) const {
    const PriceLevel* level = bids_.find(price);
    return level ? level->total_quantity() : 0;
}

uint64_t OrderBook::ask_quantity_at(double price) const {
    const PriceLevel* level = asks_.find(price);
    return level ? level->total_quantity() : 0;
}
