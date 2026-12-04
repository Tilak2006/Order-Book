// Correctness tests for the order book. Every check asserts; any failure
// prints the location and the run exits non-zero.
//
//   make test

#include "../include/engine.hpp"
#include "../include/id_map.hpp"
#include "../include/order_pool.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <new>
#include <random>
#include <unordered_map>
#include <vector>

// ------------------------------------------------- allocation counting ---
// Replace global operator new so a test can assert that a code path makes no
// heap allocations at all.

static bool   g_count_allocs = false;
static size_t g_allocs       = 0;

// GCC flags free() on memory from a replaced operator new as mismatched; the
// pair below is consistent (malloc/free), so the warning is a false positive.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void* operator new(std::size_t n) {
    if (g_count_allocs) ++g_allocs;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

// ---------------------------------------------------------------- harness ---

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

#define RUN(test)                                                            \
    do {                                                                     \
        int before = g_failures;                                             \
        test();                                                              \
        std::printf("%s %s\n", g_failures == before ? "PASS" : "FAIL", #test);\
    } while (0)

static Order limit(uint64_t id, Side side, double price, uint64_t qty) {
    return Order{id, 0, price, qty, side, OrderType::LIMIT};
}
static Order market(uint64_t id, Side side, uint64_t qty) {
    return Order{id, 0, 0.0, qty, side, OrderType::MARKET};
}

static bool same_trade(const Trade& t, uint64_t buy, uint64_t sell, double px, uint32_t qty) {
    return t.buy_order_id == buy && t.sell_order_id == sell && t.price == px && t.quantity == qty;
}

// ---------------------------------------------------------- scenario tests ---

static void test_empty_book() {
    OrderBook b;
    CHECK(!b.best_bid());
    CHECK(!b.best_ask());
    CHECK(!b.spread());
    CHECK_EQ(b.live_orders(), 0u);
    CHECK(!b.cancel(42));
}

static void test_resting_orders_set_top_of_book() {
    OrderBook b;
    CHECK(b.submit(limit(1, Side::BUY, 100.0, 200)).empty());
    CHECK(b.submit(limit(2, Side::BUY, 99.5, 300)).empty());
    CHECK(b.submit(limit(3, Side::SELL, 101.0, 150)).empty());
    CHECK(b.submit(limit(4, Side::SELL, 102.0, 400)).empty());

    CHECK_EQ(*b.best_bid(), 100.0);
    CHECK_EQ(*b.best_ask(), 101.0);
    CHECK_EQ(*b.spread(), 1.0);
    CHECK_EQ(b.bid_quantity_at(99.5), 300u);
    CHECK_EQ(b.ask_quantity_at(102.0), 400u);
    CHECK_EQ(b.ask_quantity_at(105.0), 0u);
    CHECK_EQ(b.live_orders(), 4u);
}

static void test_better_price_inserted_ahead_of_existing_levels() {
    // Exercises insertion at both ends and in the middle of the flat ladder.
    OrderBook b;
    b.submit(limit(1, Side::BUY, 100.0, 10));
    b.submit(limit(2, Side::BUY, 98.0, 10));   // worse: goes to the front
    b.submit(limit(3, Side::BUY, 102.0, 10));  // better: new best
    b.submit(limit(4, Side::BUY, 99.0, 10));   // middle
    CHECK_EQ(*b.best_bid(), 102.0);

    // Sweep with a market sell and check strict price order of the fills.
    auto trades = b.submit(market(10, Side::SELL, 40));
    CHECK_EQ(trades.size(), 4u);
    if (trades.size() == 4) {
        CHECK_EQ(trades[0].price, 102.0);
        CHECK_EQ(trades[1].price, 100.0);
        CHECK_EQ(trades[2].price, 99.0);
        CHECK_EQ(trades[3].price, 98.0);
    }
    CHECK(!b.best_bid());
}

static void test_price_time_priority_within_level() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 50));
    b.submit(limit(2, Side::SELL, 100.0, 50));
    b.submit(limit(3, Side::SELL, 100.0, 50));

    auto trades = b.submit(limit(10, Side::BUY, 100.0, 80));
    CHECK_EQ(trades.size(), 2u);
    if (trades.size() == 2) {
        CHECK(same_trade(trades[0], 10, 1, 100.0, 50));  // oldest first
        CHECK(same_trade(trades[1], 10, 2, 100.0, 30));
    }
    CHECK_EQ(b.ask_quantity_at(100.0), 70u);  // 20 left of #2, 50 of #3
    CHECK_EQ(b.live_orders(), 2u);
}

static void test_trade_prints_at_resting_price() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 10));
    auto trades = b.submit(limit(2, Side::BUY, 105.0, 10));  // aggressive buy
    CHECK_EQ(trades.size(), 1u);
    if (!trades.empty()) CHECK_EQ(trades[0].price, 100.0);
}

static void test_partial_fill_rests_remainder() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 100));
    auto trades = b.submit(limit(2, Side::BUY, 100.0, 250));
    CHECK_EQ(trades.size(), 1u);
    CHECK(!b.best_ask());
    CHECK_EQ(*b.best_bid(), 100.0);
    CHECK_EQ(b.bid_quantity_at(100.0), 150u);
    CHECK_EQ(b.live_orders(), 1u);
}

static void test_multi_level_sweep_stops_at_limit() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 200));
    b.submit(limit(2, Side::SELL, 101.0, 400));
    b.submit(limit(3, Side::SELL, 103.0, 500));

    auto trades = b.submit(limit(10, Side::BUY, 102.0, 700));
    CHECK_EQ(trades.size(), 2u);
    if (trades.size() == 2) {
        CHECK(same_trade(trades[0], 10, 1, 100.0, 200));
        CHECK(same_trade(trades[1], 10, 2, 101.0, 400));
    }
    CHECK_EQ(*b.best_ask(), 103.0);       // untouched level survives
    CHECK_EQ(*b.best_bid(), 102.0);       // 100 shares rest at the limit
    CHECK_EQ(b.bid_quantity_at(102.0), 100u);
    CHECK_EQ(b.ask_quantity_at(100.0), 0u);
    CHECK_EQ(b.ask_quantity_at(101.0), 0u);
    CHECK_EQ(b.live_orders(), 2u);
}

static void test_market_order_never_rests() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 30));
    auto trades = b.submit(market(2, Side::BUY, 100));  // more than available
    CHECK_EQ(trades.size(), 1u);
    CHECK(!b.best_ask());
    CHECK(!b.best_bid());                 // remainder cancelled, not rested
    CHECK_EQ(b.live_orders(), 0u);

    CHECK(b.submit(market(3, Side::SELL, 10)).empty());  // empty book
    CHECK_EQ(b.live_orders(), 0u);
}

static void test_cancel() {
    OrderBook b;
    b.submit(limit(1, Side::BUY, 100.0, 10));
    b.submit(limit(2, Side::BUY, 100.0, 20));
    b.submit(limit(3, Side::BUY, 99.0, 30));

    CHECK(b.cancel(1));
    CHECK_EQ(b.bid_quantity_at(100.0), 20u);
    CHECK(!b.cancel(1));                  // second cancel is a no-op

    CHECK(b.cancel(2));                   // level empties and is removed
    CHECK_EQ(*b.best_bid(), 99.0);
    CHECK_EQ(b.live_orders(), 1u);

    // Cancel via the CANCEL order type.
    b.submit(Order{3, 0, 0.0, 0, Side::BUY, OrderType::CANCEL});
    CHECK(!b.best_bid());
    CHECK_EQ(b.live_orders(), 0u);
}

// Regression: fully filled resting orders used to stay in the cancel index
// unless they were the last order on their level.
static void test_filled_orders_leave_cancel_index() {
    OrderBook b;
    b.submit(limit(1, Side::SELL, 100.0, 10));
    b.submit(limit(2, Side::SELL, 100.0, 10));
    b.submit(limit(3, Side::SELL, 100.0, 10));

    b.submit(limit(10, Side::BUY, 100.0, 15));  // fills #1, partially fills #2

    CHECK_EQ(b.live_orders(), 2u);        // #2 (5 left) and #3
    CHECK(!b.cancel(1));                  // #1 is gone: cancel must fail
    CHECK(b.cancel(2));
    CHECK(b.cancel(3));
    CHECK_EQ(b.live_orders(), 0u);
    CHECK(!b.best_ask());
}

static void test_duplicate_resting_id_rejected() {
    OrderBook b;
    b.submit(limit(1, Side::BUY, 100.0, 10));
    // Same ID again, even at a crossing price on the other side: rejected.
    b.submit(limit(2, Side::SELL, 105.0, 10));
    CHECK(b.submit(limit(1, Side::SELL, 99.0, 10)).empty());
    CHECK_EQ(b.bid_quantity_at(100.0), 10u);
    CHECK_EQ(b.live_orders(), 2u);
    // Once the original is gone, the ID may be reused.
    CHECK(b.cancel(1));
    b.submit(limit(1, Side::BUY, 101.0, 5));
    CHECK_EQ(*b.best_bid(), 101.0);
}

static void test_pool_grows_from_tiny_capacity() {
    OrderBook b(4);   // forces many slab and ID-map doublings
    for (uint64_t id = 1; id <= 5000; ++id)
        b.submit(limit(id, Side::BUY, 50.0 + static_cast<double>(id % 100), 1));
    CHECK_EQ(b.live_orders(), 5000u);
    CHECK_EQ(b.pool_in_use(), 5000u);
    CHECK_EQ(b.bid_quantity_at(99.0), 50u);
    for (uint64_t id = 1; id <= 5000; id += 2) CHECK(b.cancel(id));
    CHECK_EQ(b.live_orders(), 2500u);
    CHECK_EQ(b.pool_in_use(), 2500u);
    auto trades = b.submit(market(9999, Side::SELL, 2500));
    CHECK_EQ(trades.size(), 2500u);
    CHECK_EQ(b.live_orders(), 0u);
    CHECK_EQ(b.pool_in_use(), 0u);
}

static void test_id_map_against_unordered_map() {
    IdMap m(4);       // tiny table: lots of collisions, wrap-around, rehash
    std::unordered_map<uint64_t, uint32_t> ref;
    std::mt19937_64 rng(7);
    for (int i = 0; i < 200000; ++i) {
        uint64_t key = rng() % 3000;            // dense keys force reuse
        int op = static_cast<int>(rng() % 3);
        if (op == 0) {
            uint32_t v = static_cast<uint32_t>(rng() % 1000000);
            bool fresh = ref.emplace(key, v).second;
            CHECK_EQ(m.insert(key, v), fresh);
        } else if (op == 1) {
            CHECK_EQ(m.erase(key), ref.erase(key) == 1);
        } else {
            auto it = ref.find(key);
            CHECK_EQ(m.find(key), it == ref.end() ? kNil : it->second);
        }
        CHECK_EQ(m.size(), ref.size());
    }
    for (const auto& [k, v] : ref) CHECK_EQ(m.find(k), v);   // nothing lost
}

static void test_steady_state_makes_no_heap_allocations() {
    OrderBook b(1u << 14);
    std::mt19937_64 rng(11);
    std::vector<uint64_t> ids;
    ids.reserve(100000);
    uint64_t next = 1;
    auto step = [&] {
        int r = static_cast<int>(rng() % 10);
        if (r < 6) {
            Side s = (rng() & 1) ? Side::BUY : Side::SELL;
            double px = 95.0 + 0.25 * static_cast<double>(rng() % 41);
            ids.push_back(next);
            b.submit(limit(next++, s, px, 1 + rng() % 200));
        } else if (r < 8) {
            b.submit(market(next++, (rng() & 1) ? Side::BUY : Side::SELL, 1 + rng() % 200));
        } else if (!ids.empty()) {
            b.cancel(ids[rng() % ids.size()]);
        }
    };
    for (int i = 0; i < 20000; ++i) step();   // warm up: levels, buffers

    g_allocs = 0;
    g_count_allocs = true;
    for (int i = 0; i < 50000; ++i) step();
    g_count_allocs = false;

    CHECK(b.live_orders() < (1u << 14));      // stayed inside reserved capacity
    CHECK_EQ(g_allocs, 0u);
    if (g_allocs) std::printf("  %zu heap allocations in steady state\n", g_allocs);
}

static void test_engine_symbol_isolation() {
    Engine e;
    e.submit("AAPL", limit(1, Side::BUY, 100.0, 10));
    e.submit("RELIANCE", limit(2, Side::SELL, 2500.0, 10));

    CHECK_EQ(*e.best_bid("AAPL"), 100.0);
    CHECK(!e.best_ask("AAPL"));
    CHECK_EQ(*e.best_ask("RELIANCE"), 2500.0);
    CHECK(!e.best_bid("RELIANCE"));
    CHECK(!e.best_bid("UNKNOWN"));
    CHECK(!e.cancel("RELIANCE", 1));      // id 1 lives in the AAPL book
    CHECK(e.cancel("AAPL", 1));
}

// ------------------------------------------------- randomized differential ---
//
// A deliberately naive reference book: every resting order in one vector,
// best match found by linear scan. Too slow for production, easy to trust.
// The real book must produce identical trades and identical state after every
// operation.

struct RefOrder {
    uint64_t id;
    uint64_t seq;
    double   price;
    uint64_t qty;
    Side     side;
};

class ReferenceBook {
public:
    std::vector<Trade> submit(Order o) {
        std::vector<Trade> trades;
        if (o.type == OrderType::CANCEL) { cancel(o.order_id); return trades; }

        bool is_market = (o.type == OrderType::MARKET);
        while (o.quantity > 0) {
            auto best = best_opposite(o.side);
            if (best == resting_.end()) break;
            bool crosses = is_market ||
                (o.side == Side::BUY ? o.price >= best->price : o.price <= best->price);
            if (!crosses) break;

            uint64_t fill = std::min(o.quantity, best->qty);
            trades.push_back(Trade{
                o.side == Side::BUY ? o.order_id : best->id,
                o.side == Side::SELL ? o.order_id : best->id,
                best->price, static_cast<uint32_t>(fill)});
            o.quantity -= fill;
            best->qty -= fill;
            if (best->qty == 0) resting_.erase(best);
        }
        if (!is_market && o.quantity > 0)
            resting_.push_back({o.order_id, seq_++, o.price, o.quantity, o.side});
        return trades;
    }

    bool cancel(uint64_t id) {
        auto it = std::find_if(resting_.begin(), resting_.end(),
                               [&](const RefOrder& r) { return r.id == id; });
        if (it == resting_.end()) return false;
        resting_.erase(it);
        return true;
    }

    std::optional<double> best(Side side) const {
        std::optional<double> px;
        for (const auto& r : resting_)
            if (r.side == side && (!px || (side == Side::BUY ? r.price > *px : r.price < *px)))
                px = r.price;
        return px;
    }

    uint64_t qty_at(Side side, double price) const {
        uint64_t q = 0;
        for (const auto& r : resting_)
            if (r.side == side && r.price == price) q += r.qty;
        return q;
    }

    size_t size() const { return resting_.size(); }
    const std::vector<RefOrder>& resting() const { return resting_; }

private:
    std::vector<RefOrder> resting_;
    uint64_t seq_ = 0;

    std::vector<RefOrder>::iterator best_opposite(Side incoming) {
        Side want = (incoming == Side::BUY) ? Side::SELL : Side::BUY;
        auto best = resting_.end();
        for (auto it = resting_.begin(); it != resting_.end(); ++it) {
            if (it->side != want) continue;
            if (best == resting_.end()) { best = it; continue; }
            bool better = (want == Side::SELL) ? it->price < best->price
                                               : it->price > best->price;
            bool same_px_earlier = it->price == best->price && it->seq < best->seq;
            if (better || same_px_earlier) best = it;
        }
        return best;
    }
};

static void test_randomized_against_reference() {
    std::mt19937_64 rng(20260213);
    std::uniform_int_distribution<int> op(0, 99);
    std::uniform_int_distribution<int> tick(0, 40);   // 41 price levels
    std::uniform_int_distribution<int> qty(1, 500);

    const int kSeeds = 20;
    const int kOpsPerSeed = 10000;
    int mismatches_reported = 0;

    for (int seed = 0; seed < kSeeds; ++seed) {
        OrderBook book;
        ReferenceBook ref;
        std::vector<uint64_t> ids;
        uint64_t next_id = 1;

        for (int i = 0; i < kOpsPerSeed; ++i) {
            int r = op(rng);
            Order o{};
            if (r < 55) {          // limit, around a mid of 100 in 0.25 ticks
                Side s = (rng() & 1) ? Side::BUY : Side::SELL;
                double px = 95.0 + 0.25 * tick(rng);
                o = limit(next_id, s, px, qty(rng));
                ids.push_back(next_id++);
            } else if (r < 70) {   // market
                o = market(next_id++, (rng() & 1) ? Side::BUY : Side::SELL, qty(rng));
            } else {               // cancel a random id we have used (may be filled)
                if (ids.empty()) continue;
                uint64_t id = ids[rng() % ids.size()];
                bool a = book.cancel(id);
                bool b = ref.cancel(id);
                CHECK_EQ(a, b);
                continue;
            }

            auto got  = book.submit(o);
            auto want = ref.submit(o);
            bool trades_equal = got.size() == want.size();
            for (size_t k = 0; trades_equal && k < got.size(); ++k)
                trades_equal = same_trade(got[k], want[k].buy_order_id, want[k].sell_order_id,
                                          want[k].price, want[k].quantity);
            CHECK(trades_equal);

            CHECK(book.best_bid() == ref.best(Side::BUY));
            CHECK(book.best_ask() == ref.best(Side::SELL));
            CHECK_EQ(book.live_orders(), ref.size());   // cancel index never leaks
            CHECK_EQ(book.pool_in_use(), ref.size());   // pool never leaks

            if (!trades_equal && mismatches_reported++ < 3)
                std::printf("  mismatch seed=%d op=%d got=%zu want=%zu trades\n",
                            seed, i, got.size(), want.size());
        }

        // Full depth comparison at the end of each run.
        for (int t = 0; t <= 40; ++t) {
            double px = 95.0 + 0.25 * t;
            CHECK_EQ(book.bid_quantity_at(px), ref.qty_at(Side::BUY, px));
            CHECK_EQ(book.ask_quantity_at(px), ref.qty_at(Side::SELL, px));
        }
    }
}

int main() {
    RUN(test_empty_book);
    RUN(test_resting_orders_set_top_of_book);
    RUN(test_better_price_inserted_ahead_of_existing_levels);
    RUN(test_price_time_priority_within_level);
    RUN(test_trade_prints_at_resting_price);
    RUN(test_partial_fill_rests_remainder);
    RUN(test_multi_level_sweep_stops_at_limit);
    RUN(test_market_order_never_rests);
    RUN(test_cancel);
    RUN(test_filled_orders_leave_cancel_index);
    RUN(test_duplicate_resting_id_rejected);
    RUN(test_pool_grows_from_tiny_capacity);
    RUN(test_id_map_against_unordered_map);
    RUN(test_steady_state_makes_no_heap_allocations);
    RUN(test_engine_symbol_isolation);
    RUN(test_randomized_against_reference);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
