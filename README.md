# High-Performance Order Book Matching Engine

A single-threaded, price-time priority matching engine in C++20. Correctness is checked by a randomized differential test against a brute-force reference book (200,000 random operations; the full suite runs 1.1M+ assertions). Resting orders live in a preallocated slab pool with intrusive FIFO lists and an open-addressing ID index, so steady-state `submit()` and `cancel()` make zero heap allocations (asserted by a test). Measured per operation over 500,000 operations per scenario: 9.65M orders/sec on a mixed workload at a p99 of 167 ns.

---

## Architecture

```
Engine
└── unordered_map<symbol, OrderBook>
        └── OrderBook
            ├── bids_  →  FlatLevels<less<>>     sorted vector of {price, PriceLevel}, best at back
            ├── asks_  →  FlatLevels<greater<>>  sorted vector of {price, PriceLevel}, best at back
            │                 └── PriceLevel {head, tail, total_qty}   intrusive FIFO, 24 bytes
            ├── pool_  →  OrderPool   contiguous slab of {Order, prev, next}, free list
            ├── ids_   →  IdMap       open addressing, order ID → pool index
            └── trades_ → vector<Trade>  reused output buffer
```

Each layer has exactly one responsibility. The engine routes by symbol. The orderbook manages matching. PriceLevel manages the queue at a single price point.

---

## Order Types

| Type   | Behaviour |
|--------|-----------|
| LIMIT  | Rests in book at specified price if unmatched, or matches aggressively if price crosses |
| MARKET | Matches immediately against best available price, remainder cancelled |
| CANCEL | Removes a resting order by ID: O(1) unlink, O(log L) level lookup |

---

## Matching Algorithm

Price-time priority: the standard used by most exchanges globally.

```
INCOMING BUY LIMIT @ $101, qty=300

  best ask = $100 (500 shares)
  101 >= 100 → MATCH 300 shares @ $100
  ask reduced to 200 shares
  buy fully filled → done

INCOMING BUY LIMIT @ $102, qty=700

  best ask = $100 (200 shares)
  102 >= 100 → MATCH 200 shares @ $100   ← level consumed, removed
  buy has 500 remaining

  best ask = $101 (400 shares)
  102 >= 101 → MATCH 400 shares @ $101   ← level consumed, removed
  buy has 100 remaining

  best ask = $103
  102 >= 103? NO → stop

  100 shares REST in bid book @ $102
```

---

## Key Design Decisions

**Why an order pool with intrusive lists?**

Each price level must support O(1) removal from the middle (cancel), so it is a doubly linked FIFO. The first version used `std::list` plus a per-level `unordered_map<id, iterator>`: three heap allocations per resting order, and those allocations were the p99 tail (see Benchmark Results). Now every resting order lives in one `OrderPool` slab (`include/order_pool.hpp`), and the FIFO is threaded through each node's `prev`/`next` fields. Free nodes form an intrusive LIFO free list through the same `next` field, so acquire and release are O(1) and never call the allocator, and the most recently freed (cache-warm) node is reused first.

Links are 32-bit indices, not pointers. The slab can grow by doubling (which relocates it) without invalidating any handle, nodes stay compact (48 bytes), and `PriceLevel` shrinks to `{head, tail, total_qty}`: 24 trivially copyable bytes, which makes shifting levels inside the flat ladder cheap. The slab is value-initialised at construction, so its pages are touched at startup rather than on the hot path.

**Why an open-addressing ID map?**

`std::unordered_map` allocates a node per insert. `IdMap` (`include/id_map.hpp`) stores `{key, index}` inline in a power-of-two array with linear probing (probe runs stay within a cache line or two), keeps load at or below 50%, spreads sequential IDs with a splitmix64 finaliser, and deletes by backward shift instead of tombstones, so heavy insert/erase churn never degrades lookups.

**Why return trades by `const&`?**

`submit()` fills a member buffer that keeps its capacity, so producing trades does not allocate. The reference is valid until the next `submit()` on the same book. LIMIT orders that reuse the ID of a resting order are rejected.

**Why a flat price ladder instead of `std::map`?**

```cpp
FlatLevels<std::less<double>>    bids_;  // ascending,  best (highest) bid at back()
FlatLevels<std::greater<double>> asks_;  // descending, best (lowest) ask at back()
```

`FlatLevels` (`include/flat_levels.hpp`) keeps price levels in one sorted, contiguous `std::vector` ordered worst price first, best price last. The operations the matching loop does most (read the best level, remove an emptied best level, add a level near the touch) all happen at the back of the vector, so they are O(1) or shift only the few levels better than the new one. Lookup by price is a binary search over contiguous memory instead of pointer chasing through tree nodes. `std::flat_map` (C++23, GCC 15+) would work too; this is a small hand-rolled equivalent that builds on GCC 13.

A `static_assert` in `FlatLevels` requires `PriceLevel` to stay trivially copyable, since levels are relocated by value when the ladder shifts or grows.

Measured honestly, the switch is neutral on these workloads (see Benchmark Results): the level container is not where the time goes.

**Why a template matching loop?**

`bids_` and `asks_` are different types (different comparator template parameter). A `template<typename Levels>` function defined in the header works on both without code duplication and with zero runtime overhead: the compiler generates separate versions at compile time.

**Cancel path**

`cancel(id)`: one `IdMap` probe gives the pool index; the node holds price and side; an O(log L) binary search finds the level among L levels; the intrusive unlink is O(1); the node goes back on the free list. Every fully filled resting order leaves the ID map and the pool the moment it fills, so both always hold exactly the resting orders (the tests assert this after every operation).

---

## Benchmark Results

500,000 operations per scenario, each timed individually with `clock_gettime(CLOCK_MONOTONIC)`. Single thread pinned to one core (`taskset -c 2`), Intel i7-1355U, g++ 13, library at `-O2`, harness at `-O3`. Median of 7 runs. The book uses its default capacity (65,536 orders), so the book-building scenario still pays for a few pool and ID-map doublings.

| Test | Throughput | Median | p99 | p99.9 |
|------|-----------|--------|-----|-------|
| Limit orders (no match, building book) | 5.77M/sec | 77 ns | 263 ns | 528 ns |
| Limit orders (matching) | 10.78M/sec | 58 ns | 138 ns | 433 ns |
| Market orders | 16.24M/sec | 47 ns | 52 ns | 103 ns |
| Cancel orders | 9.41M/sec | 83 ns | 328 ns | 502 ns |
| Mixed (40% rest, 30% match, 20% market, 10% cancel) | 9.65M/sec | 57 ns | 167 ns | 470 ns |

**What the pool changed.** Same harness, same machine, previous design (`std::list` nodes plus two hash-table nodes per order) vs the pool:

| Scenario | Before | After |
|---|---|---|
| Building book, p99 | 1,081 ns | 263 ns |
| Cancel, throughput | 6.15M/sec | 9.41M/sec |
| Mixed workload run alone from a cold heap, p99 | 930 ns | 158 ns |
| Mixed workload run alone from a cold heap, throughput | 7.46M/sec | 9.98M/sec |
| Limit orders (matching), p99 | 124 ns | 138 ns (slightly worse) |

**How the tail was found.** `perf` was not available on the test machine, so the cause was isolated with controlled A/B runs. Swapping `std::map` for the flat ladder changed nothing. Pre-reserving the hash tables changed nothing. Running the mixed workload alone showed p99 of about 980 ns from a cold heap but about 200 ns after the allocator was warmed with freed blocks, identically for both containers: the tail was first-touch heap allocation for each resting order. The pool removes allocation from the hot path, and the cold-heap p99 dropped to 158 ns.

**Note on older numbers.** Earlier versions of this README reported 8M+ orders/sec at p99 under 250 ns for the mixed workload. Those runs were flattered by a bug: a market BUY carried price 0.0 into the price check and never executed, so 20% of the mixed workload and the whole market-order scenario did no work. The bug was found by the differential test and is fixed.

---

## Build & Run

**Requirements:** g++ 10+ with C++20 (designated initializers), Linux (uses `clock_gettime`)

```bash
# Clone
git clone https://github.com/Tilak2006/orderbook.git
cd orderbook

# Run the asserting test suite
make test

# Build and run the demo scenarios
make && ./main

# Build and run benchmarks (O3)
make bench
```

---

## File Structure

```
orderbook/
├── include/
│   ├── order.hpp          # Order struct, Side and OrderType enums
│   ├── price_level.hpp    # Intrusive FIFO at one price (head, tail, qty)
│   ├── flat_levels.hpp    # Sorted-vector price ladder, best level at back
│   ├── order_pool.hpp     # Slab pool of order nodes, intrusive free list
│   ├── id_map.hpp         # Open-addressing order ID -> pool index map
│   ├── orderbook.hpp      # Bid/ask ladders, matching engine, template loop
│   └── engine.hpp         # Symbol router, manages multiple books
├── src/
│   ├── price_level.cpp
│   ├── orderbook.cpp
│   └── engine.cpp
├── benchmarks/
│   └── bench.cpp          # Latency and throughput measurements
├── tests/
│   └── test_matching.cpp  # Asserting unit tests + randomized differential test
├── main.cpp               # 6 demo scenarios with printed output
└── Makefile
```

---

## Tests

`make test` builds `tests/test_matching.cpp` and exits non-zero on any failure.

- Scenario tests: empty book, top of book, level insertion at both ends and the middle of the ladder, price-time priority within a level, trades printing at the resting price, partial fills, multi-level sweeps that stop at the limit, market orders never resting, cancel (including double cancel), symbol isolation.
- Regression: a fully filled resting order must leave the cancel index, and cancelling it must return false.
- Duplicate resting IDs are rejected; the pool grows correctly from a capacity of 4; `IdMap` matches `std::unordered_map` over 200,000 random operations on a tiny, collision-heavy table.
- Zero allocation: global `operator new` is replaced with a counter, and 50,000 steady-state operations must allocate nothing (a negative control with one stray allocation fails it).
- Randomized differential test: 20 seeds x 10,000 random limit, market and cancel operations over 41 price levels, compared after every operation against a brute-force reference book (trades, best bid/ask, live order count, pool usage) and level by level at the end of each run.

## Demo scenarios in main.cpp

1. Limit orders resting with no match: verifies book state
2. Incoming buy crosses the ask: single clean match
3. Partial fill: one order consuming multiple price levels
4. Market order: greedy execution, remainder cancelled
5. Cancel order: removal, book state verified before and after
6. Symbol isolation: AAPL and RELIANCE books are fully independent
