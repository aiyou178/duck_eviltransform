#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

#ifndef EVILTRANSFORM_FORCE_INLINE
#if defined(__GNUC__) || defined(__clang__)
#define EVILTRANSFORM_FORCE_INLINE __attribute__((always_inline)) inline
#define EVILTRANSFORM_COLD_NOINLINE __attribute__((cold, noinline))
#define EVILTRANSFORM_LIKELY(x) __builtin_expect(!!(x), 1)
#define EVILTRANSFORM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#elif defined(_MSC_VER)
#define EVILTRANSFORM_FORCE_INLINE __forceinline
#define EVILTRANSFORM_COLD_NOINLINE __declspec(noinline)
#define EVILTRANSFORM_LIKELY(x) (x)
#define EVILTRANSFORM_UNLIKELY(x) (x)
#else
#define EVILTRANSFORM_FORCE_INLINE inline
#define EVILTRANSFORM_COLD_NOINLINE
#define EVILTRANSFORM_LIKELY(x) (x)
#define EVILTRANSFORM_UNLIKELY(x) (x)
#endif
#endif

namespace eviltransform::jenks {

using WeightedValue = std::pair<double, uint64_t>;
constexpr size_t DIRECT_SORT_THRESHOLD = 65536;
constexpr uint64_t SIGN = uint64_t{1} << 63;

EVILTRANSFORM_FORCE_INLINE uint64_t FiniteBits(double value) {
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    if (EVILTRANSFORM_UNLIKELY((bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL)) {
        throw std::invalid_argument("Jenks input must contain only finite DOUBLE values");
    }
    return bits == SIGN ? 0ULL : bits;
}

// Flip the sign bit for positives and complement negatives for unsigned sorting.
EVILTRANSFORM_FORCE_INLINE uint64_t BitsToSortable(uint64_t bits) {
    return static_cast<int64_t>(bits) < 0 ? ~bits : (bits ^ SIGN);
}

EVILTRANSFORM_FORCE_INLINE uint64_t Key(double value) {
    return BitsToSortable(FiniteBits(value));
}

EVILTRANSFORM_FORCE_INLINE double Value(uint64_t key) {
    const uint64_t bits = (key & SIGN) ? (key ^ SIGN) : ~key;
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Single-pass 8-byte histogram LSD radix sort with zero-copy ping-pong.
template <class T, class GetKey>
void RadixSort(std::vector<T> &items, GetKey key) {
    const size_t n = items.size();
    if (n <= 256) {
        std::sort(items.begin(), items.end(), [&](const T &a, const T &b) { return key(a) < key(b); });
        return;
    }
    size_t hist[8][256] = {};
    const T *const base = items.data();
    for (size_t i = 0; i < n; ++i) {
        const uint64_t k = key(base[i]);
        ++hist[0][k & 255U];
        ++hist[1][(k >> 8) & 255U];
        ++hist[2][(k >> 16) & 255U];
        ++hist[3][(k >> 24) & 255U];
        ++hist[4][(k >> 32) & 255U];
        ++hist[5][(k >> 40) & 255U];
        ++hist[6][(k >> 48) & 255U];
        ++hist[7][(k >> 56) & 255U];
    }
    std::vector<T> buffer(n);
    T *src = items.data();
    T *dst = buffer.data();
    const uint64_t first_key = key(src[0]);
    for (unsigned pass = 0; pass < 8; ++pass) {
        const unsigned shift = pass * 8;
        size_t *offsets = hist[pass];
        if (offsets[(first_key >> shift) & 255U] == n) continue;
        size_t pos = 0;
        for (unsigned b = 0; b < 256; ++b) {
            const size_t count = offsets[b];
            offsets[b] = pos;
            pos += count;
        }
        for (size_t i = 0; i < n; ++i) {
            const T &v = src[i];
            dst[offsets[(key(v) >> shift) & 255U]++] = v;
        }
        std::swap(src, dst);
    }
    if (src != items.data()) items.swap(buffer);
}

inline std::vector<WeightedValue> SortedKeys(std::vector<uint64_t> &keys) {
    if (keys.empty()) return {};
    RadixSort(keys, [](uint64_t key) { return key; });
    std::vector<WeightedValue> values;
    values.reserve(std::min<size_t>(4096, keys.size()));
    uint64_t cur = keys[0];
    uint64_t cnt = 1;
    for (size_t i = 1; i < keys.size(); ++i) {
        const uint64_t k = keys[i];
        if (k == cur) {
            ++cnt;
        } else {
            values.emplace_back(Value(cur), cnt);
            cur = k;
            cnt = 1;
        }
    }
    values.emplace_back(Value(cur), cnt);
    return values;
}

class Counts {
    // -0.0 bit pattern; never occurs as a key because FiniteBits normalizes -0.0 to +0.0.
    static constexpr uint64_t EMPTY = SIGN;
    struct Entry {
        uint64_t key = EMPTY;
        uint64_t count = 0;
    };
    std::vector<Entry> slots;
    size_t mask = 0;
    size_t used = 0;
    size_t grow_at = 0;
    uint64_t total = 0;
    uint64_t seed = 0;

    static uint64_t MakeSeed(const void *self) {
        uint64_t x = reinterpret_cast<std::uintptr_t>(self) ^ 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return (x ^ (x >> 31)) | 1ULL;
    }

    EVILTRANSFORM_FORCE_INLINE static size_t Hash(uint64_t key, uint64_t salt) {
        uint64_t x = key ^ salt;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return static_cast<size_t>(x ^ (x >> 31));
    }

    EVILTRANSFORM_COLD_NOINLINE void Grow() {
        if (slots.empty()) {
            constexpr size_t cap = 64;
            slots.assign(cap, Entry{});
            mask = cap - 1;
            grow_at = (cap * 5) / 8;
            seed = MakeSeed(this);
            return;
        }
        if (slots.size() > slots.max_size() / 2) throw std::length_error("too many distinct Jenks values");
        const size_t new_cap = slots.size() * 2;
        const size_t new_mask = new_cap - 1;
        std::vector<Entry> next(new_cap);
        Entry *const table = next.data();
        const uint64_t salt = seed;
        for (const auto &entry : slots) {
            if (entry.key != EMPTY) {
                size_t idx = Hash(entry.key, salt) & new_mask;
                while (table[idx].key != EMPTY) idx = (idx + 1) & new_mask;
                table[idx] = entry;
            }
        }
        slots.swap(next);
        mask = new_mask;
        grow_at = (new_cap * 5) / 8;
    }

    void ReserveDistinct(size_t expected_distinct) {
        if (expected_distinct <= grow_at) return;
        if (slots.empty()) {
            *this = Counts(expected_distinct);
            return;
        }
        size_t new_cap = slots.size();
        while ((new_cap * 5) / 8 < expected_distinct && new_cap <= slots.max_size() / 2) {
            new_cap <<= 1;
        }
        if (new_cap <= slots.size()) return;
        const size_t new_mask = new_cap - 1;
        std::vector<Entry> next(new_cap);
        Entry *const table = next.data();
        const uint64_t salt = seed;
        for (const auto &entry : slots) {
            if (entry.key != EMPTY) {
                size_t idx = Hash(entry.key, salt) & new_mask;
                while (table[idx].key != EMPTY) idx = (idx + 1) & new_mask;
                table[idx] = entry;
            }
        }
        slots.swap(next);
        mask = new_mask;
        grow_at = (new_cap * 5) / 8;
    }

    EVILTRANSFORM_FORCE_INLINE void InsertKey(uint64_t key, uint64_t count) {
        if (count > std::numeric_limits<uint64_t>::max() - total) {
            throw std::overflow_error("too many Jenks input values");
        }
        if (EVILTRANSFORM_UNLIKELY(used >= grow_at)) Grow();
        const size_t m = mask;
        Entry *const table = slots.data();
        size_t idx = Hash(key, seed) & m;
        for (;;) {
            Entry &entry = table[idx];
            if (entry.key == key) {
                entry.count += count;
                total += count;
                return;
            }
            if (entry.key == EMPTY) {
                entry.key = key;
                entry.count = count;
                ++used;
                total += count;
                return;
            }
            idx = (idx + 1) & m;
        }
    }

public:
    Counts() = default;

    explicit Counts(size_t expected_distinct) {
        if (expected_distinct == 0) return;
        const size_t limit = std::numeric_limits<size_t>::max() / 10;
        const size_t target = expected_distinct > limit ? (expected_distinct / 6) * 10
                                                        : (expected_distinct * 10) / 6;
        size_t cap = 64;
        while (cap < target && cap <= slots.max_size() / 2) cap <<= 1;
        slots.assign(cap, Entry{});
        mask = cap - 1;
        grow_at = (cap * 5) / 8;
        seed = MakeSeed(this);
    }

    // Allocation-free, exception-free fast path for streaming inserts.
    // Returns false if value is non-finite, table must grow, or total would overflow.
    EVILTRANSFORM_FORCE_INLINE bool AddNoGrow(double value) {
        uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        if (EVILTRANSFORM_UNLIKELY((bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL ||
                                   used >= grow_at ||
                                   total == std::numeric_limits<uint64_t>::max())) {
            return false;
        }
        const uint64_t key = (bits == SIGN) ? 0ULL : bits;
        const size_t m = mask;
        Entry *const table = slots.data();
        size_t idx = Hash(key, seed) & m;
        for (;;) {
            Entry &entry = table[idx];
            if (entry.key == key) {
                ++entry.count;
                ++total;
                return true;
            }
            if (entry.key == EMPTY) {
                entry.key = key;
                entry.count = 1;
                ++used;
                ++total;
                return true;
            }
            idx = (idx + 1) & m;
        }
    }

    void Add(double value) { InsertKey(FiniteBits(value), 1); }

    bool Empty() const { return total == 0; }

    void Merge(const Counts &other) {
        if (!other.used) return;
        if (!used) {
            *this = other;
            return;
        }
        if (other.used <= std::numeric_limits<size_t>::max() - used) {
            ReserveDistinct(used + other.used);
        }
        for (const auto &entry : other.slots) {
            if (entry.key != EMPTY) InsertKey(entry.key, entry.count);
        }
    }

    std::vector<WeightedValue> Sorted() const {
        std::vector<Entry> entries;
        entries.reserve(used);
        for (const auto &entry : slots) {
            if (entry.key != EMPTY) entries.push_back({BitsToSortable(entry.key), entry.count});
        }
        RadixSort(entries, [](const Entry &entry) { return entry.key; });
        std::vector<WeightedValue> values;
        values.reserve(used);
        for (const auto &entry : entries) values.emplace_back(Value(entry.key), entry.count);
        return values;
    }
};

class Variance {
public:
    struct Prefix {
        double weight, sum, squares;
    };

private:
    struct Node {
        double weight = 0, mean = 0, m2 = 0;
    };
    const std::vector<WeightedValue> &values;
    std::vector<Prefix> prefix;
    mutable std::vector<Node> tree;
    double scale, inverse_span_sq, tolerance;

    EVILTRANSFORM_FORCE_INLINE static Node Merge(Node a, Node b) {
        if (!a.weight) return b;
        if (!b.weight) return a;
        const double weight = a.weight + b.weight;
        const double fraction = b.weight / weight;
        const double delta = b.mean - a.mean;
        return {weight, a.mean + delta * fraction, a.m2 + b.m2 + delta * delta * (a.weight * fraction)};
    }

    EVILTRANSFORM_FORCE_INLINE Node Leaf(size_t i) const {
        return {static_cast<double>(values[i].second), values[i].first * scale, 0};
    }

public:
    // Chan's pairwise variance avoids subtracting nearly equal prefix sums.
    // Build a segment tree only if a long interval actually needs it.
    EVILTRANSFORM_COLD_NOINLINE double StableCost(size_t left, size_t right) const {
        Node a, b;
        if (right - left <= 8) {
            for (size_t i = left; i < right; ++i) a = Merge(a, Leaf(i));
        } else {
            const size_t n = values.size();
            if (tree.empty()) {
                if (n > tree.max_size() / 2) throw std::length_error("Jenks variance tree too large");
                tree.resize(2 * n);
                for (size_t i = 0; i < n; ++i) tree[n + i] = Leaf(i);
                for (size_t i = n - 1; i; --i) tree[i] = Merge(tree[2 * i], tree[2 * i + 1]);
            }
            left += n;
            right += n;
            while (left < right) {
                if (left & 1) a = Merge(a, tree[left++]);
                if (right & 1) b = Merge(tree[--right], b);
                left >>= 1;
                right >>= 1;
            }
        }
        return std::max(0.0, Merge(a, b).m2 * inverse_span_sq);
    }

    explicit Variance(const std::vector<WeightedValue> &input) : values(input) {
        const auto magnitude = std::max(std::abs(values.front().first), std::abs(values.back().first));
        scale = magnitude == 0.0 ? 1.0
                                 : std::ldexp(1.0, std::clamp(-std::ilogb(magnitude), -1022, 1022));
        const double minimum = values.front().first * scale;
        const double inverse_span = 1.0 / (values.back().first * scale - minimum);
        inverse_span_sq = inverse_span * inverse_span;
        tolerance = std::clamp(values.size() * 1e-14, 1e-11, 1e-9);
        prefix.reserve(values.size() + 1);
        Prefix p{};
        prefix.push_back(p);
        for (const auto &[value, count] : values) {
            const double x = (value * scale - minimum) * inverse_span;
            const double weighted = x * count;
            p.weight += count;
            p.sum += weighted;
            p.squares += x * weighted;
            prefix.push_back(p);
        }
    }

    const Prefix *PrefixData() const { return prefix.data(); }
    double Tolerance() const { return tolerance; }

    EVILTRANSFORM_FORCE_INLINE double operator()(size_t left, size_t right) const {
        if (right - left <= 1) return 0;
        const auto a = prefix[left];
        const auto b = prefix[right];
        const double sum = b.sum - a.sum;
        const double cost = (b.squares - a.squares) - sum * sum / (b.weight - a.weight);
        if (EVILTRANSFORM_LIKELY(cost > b.squares * tolerance)) return cost;
        return StableCost(left, right);
    }
};

template <bool Reverse>
EVILTRANSFORM_FORCE_INLINE double EvalInterval(const Variance &variance, const Variance::Prefix *prefix,
                                               double tol, size_t origin, size_t l, size_t r) {
    const size_t lo = Reverse ? origin - r : origin + l;
    const size_t hi = Reverse ? origin - l : origin + r;
    if (hi - lo <= 1) return 0.0;
    const auto a = prefix[lo];
    const auto b = prefix[hi];
    const double sum = b.sum - a.sum;
    const double cost = (b.squares - a.squares) - sum * sum / (b.weight - a.weight);
    if (EVILTRANSFORM_LIKELY(cost > b.squares * tol)) return cost;
    return variance.StableCost(lo, hi);
}

template <bool Reverse, class SplitT>
EVILTRANSFORM_FORCE_INLINE void ScanRow(size_t row, const SplitT *active, size_t search_lo, size_t search_hi,
                                        SplitT *minima, double *current, const double *previous,
                                        const Variance &variance, const Variance::Prefix *prefix,
                                        double tol, size_t origin, size_t cls) {
    double best_cost = std::numeric_limits<double>::infinity();
    size_t best_col = static_cast<size_t>(active[search_lo]);
    if constexpr (!Reverse) {
        const size_t hi = origin + cls + row;
        const size_t lo_base = origin + cls - 1;
        const auto b = prefix[hi];
        const double tol_b = b.squares * tol;
        for (size_t pos = search_lo; pos <= search_hi; ++pos) {
            const size_t col = static_cast<size_t>(active[pos]);
            if (col > row) break;
            const double prev = previous[col];
            if (prev >= best_cost) break;
            double iv;
            if (col == row) {
                iv = 0.0;
            } else {
                const size_t lo = lo_base + col;
                const auto a = prefix[lo];
                const double sum = b.sum - a.sum;
                iv = (b.squares - a.squares) - sum * sum / (b.weight - a.weight);
                if (EVILTRANSFORM_UNLIKELY(!(iv > tol_b))) iv = variance.StableCost(lo, hi);
            }
            const double cand = prev + iv;
            if (cand < best_cost) {
                best_cost = cand;
                best_col = col;
            }
        }
    } else {
        const size_t lo = origin - (cls + row);
        const size_t hi_base = origin - (cls - 1);
        const auto a = prefix[lo];
        for (size_t pos = search_lo; pos <= search_hi; ++pos) {
            const size_t col = static_cast<size_t>(active[pos]);
            if (col > row) break;
            const double prev = previous[col];
            if (prev >= best_cost) break;
            double iv;
            if (col == row) {
                iv = 0.0;
            } else {
                const size_t hi = hi_base - col;
                const auto b = prefix[hi];
                const double sum = b.sum - a.sum;
                iv = (b.squares - a.squares) - sum * sum / (b.weight - a.weight);
                if (EVILTRANSFORM_UNLIKELY(!(iv > b.squares * tol))) iv = variance.StableCost(lo, hi);
            }
            const double cand = prev + iv;
            if (cand < best_cost) {
                best_cost = cand;
                best_col = col;
            }
        }
    }
    minima[row] = static_cast<SplitT>(best_col);
    current[row] = best_cost;
}

// SMAWK row minima for a totally monotone cost matrix. Reduce columns, solve
// odd rows recursively, then search between neighboring minima for even rows.
template <bool Reverse, class SplitT>
void RowMinima(size_t first, size_t step, size_t rows, const SplitT *columns, size_t count,
               SplitT *scratch, SplitT *minima, double *current, const double *previous,
               const Variance &variance, const Variance::Prefix *prefix, double tol,
               size_t origin, size_t cls) {
    if (rows == 0) return;
    if (rows == 1) {
        ScanRow<Reverse, SplitT>(first, columns, 0, count - 1, minima, current, previous,
                                 variance, prefix, tol, origin, cls);
        return;
    }

    const SplitT *active = columns;
    size_t active_count = count;
    SplitT *next_scratch = scratch;
    if (count > rows) {
        size_t kept = 0;
        const size_t last = first + (rows - 1) * step;
        for (size_t i = 0; i < count; ++i) {
            const size_t col = static_cast<size_t>(columns[i]);
            if (col > last) break;
            const double prev_col = previous[col];
            while (kept) {
                const size_t row = first + (kept - 1) * step;
                if (col > row) break;
                const size_t top = static_cast<size_t>(scratch[kept - 1]);
                const double v_top =
                    previous[top] + EvalInterval<Reverse>(variance, prefix, tol, origin, cls - 1 + top, cls + row);
                if (prev_col >= v_top) break;
                const double v_new =
                    prev_col + EvalInterval<Reverse>(variance, prefix, tol, origin, cls - 1 + col, cls + row);
                if (v_new >= v_top) break;
                --kept;
            }
            if (kept < rows) scratch[kept++] = static_cast<SplitT>(col);
        }
        active = scratch;
        active_count = kept;
        next_scratch = scratch + kept;
    }
    const size_t odd_rows = rows / 2;
    if (odd_rows > 0) {
        RowMinima<Reverse, SplitT>(first + step, step * 2, odd_rows, active, active_count,
                                   next_scratch, minima, current, previous, variance, prefix, tol, origin, cls);
    }
    size_t lo = 0;
    for (size_t i = 0; i < rows; i += 2) {
        const size_t row = first + i * step;
        size_t search_lo, search_hi, next_lo;
        if (i + 1 < rows) {
            const SplitT target = minima[row + step];
            size_t pos = lo;
            while (pos + 1 < active_count && active[pos] < target) ++pos;
            size_t found = pos;
            if (active[pos] != target) {
                const auto it = std::lower_bound(active, active + active_count, target);
                found = it < active + active_count ? static_cast<size_t>(it - active) : active_count - 1;
            }
            search_lo = std::min(lo, found);
            search_hi = std::max(lo, found);
            next_lo = found;
        } else {
            search_lo = lo;
            search_hi = active_count - 1;
            next_lo = active_count - 1;
        }
        ScanRow<Reverse, SplitT>(row, active, search_lo, search_hi, minima, current, previous,
                                 variance, prefix, tol, origin, cls);
        lo = next_lo;
    }
}

// A state for c classes and i excess values covers c+i distinct values.
// Keeping only feasible states shrinks every row to n-k+1 entries.
template <bool Reverse, class SplitT>
inline std::vector<double> CostsImpl(const Variance &variance, size_t origin, size_t width,
                                     size_t classes, SplitT *splits) {
    std::vector<double> previous(width);
    if constexpr (!Reverse) {
        for (size_t i = 0; i < width; ++i) previous[i] = variance(origin, origin + i + 1);
    } else {
        for (size_t i = 0; i < width; ++i) previous[i] = variance(origin - (i + 1), origin);
    }
    if (classes == 1) return previous;
    std::vector<double> current(width);
    // Reduction starts at half width and needs at most width/2 + width/4 + ... slots.
    std::vector<SplitT> columns(width), scratch(width);
    std::vector<SplitT> local_minima;
    if (!splits) local_minima.resize(width);
    std::iota(columns.begin(), columns.end(), SplitT{0});
    const auto *prefix = variance.PrefixData();
    const double tol = variance.Tolerance();
    for (size_t c = 2; c <= classes; ++c) {
        SplitT *row_splits = splits ? (splits + (c - 2) * width) : local_minima.data();
        RowMinima<Reverse, SplitT>(0, 1, width, columns.data(), width, scratch.data(), row_splits,
                                   current.data(), previous.data(), variance, prefix, tol, origin, c);
        previous.swap(current);
    }
    return previous;
}

constexpr size_t MAX_SPLIT_ENTRIES = 64 * 1024 * 1024;
inline void Partition(const Variance &variance, size_t left, size_t right, size_t k,
                      std::vector<size_t> &cuts, size_t budget = MAX_SPLIT_ENTRIES) {
    if (k <= 1) return;
    const size_t width = right - left - k + 1;
    if (k == 2) {
        double best = std::numeric_limits<double>::infinity();
        size_t split = left + 1;
        for (size_t j = left + 1; j < right; ++j) {
            const double prefix = variance(left, j);
            if (prefix >= best) break;
            const double cost = prefix + variance(j, right);
            if (cost < best) {
                best = cost;
                split = j;
            }
        }
        cuts.push_back(split);
        return;
    }
    if (k - 2 <= budget / width && width <= std::numeric_limits<uint32_t>::max()) {
        std::vector<uint32_t> splits((k - 2) * width);
        const auto previous = CostsImpl<false, uint32_t>(variance, left, width, k - 1, splits.data());
        // Only the last cell is needed for class k.
        double best = std::numeric_limits<double>::infinity();
        size_t end = 0;
        for (size_t j = 0; j < width; ++j) {
            const double prev = previous[j];
            if (prev >= best) break;
            const double cost = prev + variance(left + k - 1 + j, right);
            if (cost < best) {
                best = cost;
                end = j;
            }
        }
        const size_t base = cuts.size();
        cuts.resize(base + k - 1);
        for (size_t c = k - 1; c > 0; --c) {
            cuts[base + c - 1] = left + c + end;
            if (c > 1) end = splits[(c - 2) * width + end];
        }
        return;
    }

    // Hirschberg reconstruction: release both cost rows before descending.
    const size_t half = k / 2;
    size_t split = left + half;
    {
        const auto forward = CostsImpl<false, size_t>(variance, left, width, half, static_cast<size_t *>(nullptr));
        const auto backward = CostsImpl<true, size_t>(variance, right, width, k - half, static_cast<size_t *>(nullptr));
        double best = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < width; ++i) {
            const double cost = forward[i] + backward[width - 1 - i];
            if (cost < best) {
                best = cost;
                split = left + half + i;
            }
        }
    }
    Partition(variance, left, split, half, cuts, budget);
    cuts.push_back(split);
    Partition(variance, split, right, k - half, cuts, budget);
}

inline std::vector<double> Breaks(const std::vector<WeightedValue> &values, int32_t breaks, bool invert) {
    if (breaks < 1) throw std::invalid_argument("Jenks breaks must be greater than or equal to 1");
    const size_t n = values.size(), k = static_cast<size_t>(breaks);
    std::vector<double> edges;
    edges.reserve(std::min(n, k));
    if (n <= k) {
        for (auto value : values) edges.push_back(value.first);
    } else if (k == 1) {
        edges.push_back(values[invert ? 0 : n - 1].first);
    } else {
        Variance variance(values);
        std::vector<size_t> cuts;
        cuts.reserve(k);
        Partition(variance, 0, n, k, cuts);
        cuts.push_back(n);
        size_t start = 0;
        for (auto end : cuts) {
            edges.push_back(values[invert ? start : end - 1].first);
            start = end;
        }
    }
    return edges;
}

} // namespace eviltransform::jenks
