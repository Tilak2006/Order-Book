#pragma once

#include "flat_levels.hpp"
#include "id_map.hpp"
#include "order.hpp"
#include "order_pool.hpp"
#include "price_level.hpp"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

struct Trade {
    uint64_t buy_order_id;
    uint64_t sell_order_id;
    double   price;
    uint32_t quantity;
};

// Single-threaded limit order book with price-time priority.
//
// Hot-path memory: resting orders live in a preallocated OrderPool, the
// order-ID index is an open-addressing IdMap, price levels are a flat sorted
// vector, and trades go into a reused buffer. Once capacity is reserved,
// submit() and cancel() perform no heap allocation.
class OrderBook {
public:
    // `expected_orders`: how many orders may rest at once before the pool and
    // ID map have to grow. Sizing it for the peak keeps growth off the hot path.
    explicit OrderBook(uint32_t expected_orders = 1u << 16);

    // Returns the trades this order produced. The reference points into an
    // internal buffer and is valid until the next submit() on this book; copy
    // it if you need it longer. A LIMIT order whose ID is already resting is
    // rejected (no trades, book unchanged).
    const std::vector<Trade>& submit(Order order);
    bool cancel(uint64_t order_id);

    std::optional<double> best_bid() const;
    std::optional<double> best_ask() const;
    std::optional<double> spread()   const;

    uint64_t bid_quantity_at(double price) const;
    uint64_t ask_quantity_at(double price) const;

    // Number of resting orders tracked by the ID index. Always equals the
    // number of orders actually resting in the book (and in the pool).
    size_t live_orders() const { return ids_.size(); }
    size_t pool_in_use() const { return pool_.in_use(); }

private:
    FlatLevels<std::less<double>>    bids_;  // best (highest) bid at the back
    FlatLevels<std::greater<double>> asks_;  // best (lowest) ask at the back

    OrderPool          pool_;
    IdMap              ids_;     // order ID -> pool index
    std::vector<Trade> trades_;  // reused output buffer

    void rest(const Order& order);

    template<typename Levels>
    void run_matching_loop(Order& order, Levels& passive_side) {
        while (order.quantity > 0 && !passive_side.empty()) {
            double      best_price = passive_side.best_price();
            PriceLevel& level      = passive_side.best_level();

            // A market order takes any price; its price field is ignored.
            // (Previously a market BUY carried price 0.0 into this comparison,
            // so it could never cross and silently did nothing.)
            bool price_matches = order.type == OrderType::MARKET
                || ((order.side == Side::BUY) ? (order.price >= best_price)
                                              : (order.price <= best_price));
            if (!price_matches) break;

            uint32_t idx        = level.front();
            Order&   resting    = pool_[idx].order;
            uint64_t fill_qty   = std::min(order.quantity, resting.quantity);
            uint64_t resting_id = resting.order_id;

            trades_.push_back(Trade{
                .buy_order_id  = (order.side == Side::BUY)  ? order.order_id : resting_id,
                .sell_order_id = (order.side == Side::SELL) ? order.order_id : resting_id,
                .price         = best_price,
                .quantity      = static_cast<uint32_t>(fill_qty)
            });

            order.quantity   -= fill_qty;
            resting.quantity -= fill_qty;
            level.reduce(fill_qty);

            // Every fully filled resting order leaves the level, the ID index
            // and the pool immediately.
            if (resting.quantity == 0) {
                level.unlink(pool_, idx);
                ids_.erase(resting_id);
                pool_.release(idx);
            }

            if (level.is_empty()) passive_side.pop_best();
        }
    }
};
