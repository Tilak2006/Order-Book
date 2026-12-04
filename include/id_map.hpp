#pragma once

#include "order_pool.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

// Open-addressing hash map: order ID -> pool index.
//
// std::unordered_map allocates a heap node for every insert; this map stores
// entries inline in one power-of-two array, so inserts and erases never
// allocate (except when the table doubles, which `reserve` lets callers do up
// front). Collisions use linear probing, which keeps a probe sequence inside
// one or two cache lines. Erase uses backward-shift deletion instead of
// tombstones, so the table never degrades under the insert/erase churn of a
// live order book.
class IdMap {
public:
    explicit IdMap(size_t expected = 1u << 16) { reserve(expected); }

    // Returns false (and changes nothing) if `key` is already present.
    bool insert(uint64_t key, uint32_t value) {
        if ((size_ + 1) * 2 > slots_.size()) rehash(slots_.size() * 2);
        size_t i = home(key);
        while (slots_[i].used) {
            if (slots_[i].key == key) return false;
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{key, value, true};
        ++size_;
        return true;
    }

    // Returns kNil if absent.
    uint32_t find(uint64_t key) const {
        size_t i = home(key);
        while (slots_[i].used) {
            if (slots_[i].key == key) return slots_[i].value;
            i = (i + 1) & mask_;
        }
        return kNil;
    }

    bool erase(uint64_t key) {
        size_t i = home(key);
        while (true) {
            if (!slots_[i].used) return false;
            if (slots_[i].key == key) break;
            i = (i + 1) & mask_;
        }
        // Backward-shift: pull later entries of the same probe run into the
        // hole whenever their home slot is not cyclically inside (hole, j].
        size_t hole = i;
        for (size_t j = (hole + 1) & mask_; slots_[j].used; j = (j + 1) & mask_) {
            size_t h = home(slots_[j].key);
            bool stays = (hole < j) ? (hole < h && h <= j)
                                    : (hole < h || h <= j);
            if (!stays) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole].used = false;
        --size_;
        return true;
    }

    size_t size() const { return size_; }

    // Size the table so `n` entries fit under the 50% load-factor ceiling.
    void reserve(size_t n) {
        size_t cap = 16;
        while (cap < n * 2) cap <<= 1;
        if (cap > slots_.size()) rehash(cap);
    }

private:
    struct Slot {
        uint64_t key   = 0;
        uint32_t value = kNil;
        bool     used  = false;
    };

    std::vector<Slot> slots_;
    size_t mask_ = 0;
    size_t size_ = 0;

    // splitmix64 finaliser: sequential order IDs spread across the table
    // instead of clustering into one long probe run.
    size_t home(uint64_t key) const {
        key ^= key >> 30; key *= 0xbf58476d1ce4e5b9ULL;
        key ^= key >> 27; key *= 0x94d049bb133111ebULL;
        key ^= key >> 31;
        return static_cast<size_t>(key) & mask_;
    }

    void rehash(size_t new_cap) {
        std::vector<Slot> old;
        old.swap(slots_);
        slots_.assign(new_cap, Slot{});
        mask_ = new_cap - 1;
        size_ = 0;
        for (const Slot& s : old)
            if (s.used) insert(s.key, s.value);
    }
};
