#include "jenks_core.hpp"
#include "coord.hpp"
#include "wkb.hpp"

#include <iomanip>
#include <random>
#include <sstream>

using namespace eviltransform::jenks;

// Small independent quadratic DP checks both split reconstruction paths,
// including tied optima, without allocating the production 256 MiB table.
static void CheckPartitions(const std::vector<WeightedValue> &values) {
    const auto n = values.size();
    Variance variance(values);
    std::vector<double> previous(n + 1, std::numeric_limits<double>::infinity());
    previous[0] = 0;
    for (size_t k = 1; k <= n; ++k) {
        std::vector<double> next(n + 1, std::numeric_limits<double>::infinity());
        for (size_t end = k; end <= n; ++end) {
            for (size_t i = k - 1; i < end; ++i) {
                next[end] = std::min(next[end], previous[i] + variance(i, end));
            }
        }
        previous.swap(next);
        for (auto budget : {size_t{0}, MAX_SPLIT_ENTRIES}) {
            std::vector<size_t> cuts;
            Partition(variance, 0, n, k, cuts, budget);
            if (cuts.size() != k - 1) throw std::runtime_error("wrong number of cuts");
            cuts.push_back(n);
            size_t start = 0;
            double total = 0;
            for (auto end : cuts) {
                if (end <= start || end > n) throw std::runtime_error("invalid cut");
                total += variance(start, end);
                start = end;
            }
            if (!(std::abs(total - previous[n]) <= 1e-10 * previous[n])) {
                throw std::runtime_error("suboptimal partition");
            }
        }
    }
}

int main() {
    std::mt19937 random(42);
    for (size_t trial = 0; trial < 100; ++trial) {
        std::vector<WeightedValue> values;
        double x = -50;
        const size_t n = 3 + random() % 40;
        for (size_t i = 0; i < n; ++i) {
            x += trial % 3 ? 1 + random() % 10 : 1;
            values.emplace_back(x, trial % 3 ? 1 + random() % 20 : 1);
        }
        if (trial % 5 == 0) values.back().first = 1e16;
        CheckPartitions(values);
    }
    std::vector<WeightedValue> shifted, tiny, close, outliers{{-1e12, 1}};
    for (unsigned i = 0; i < 28; ++i) {
        shifted.emplace_back(1e15 + i, 1 + i % 5);
        tiny.emplace_back((i + 1) * 1e-305, i + 1);
        close.emplace_back(1.0 + i * 1e-13, i % 4 == 0 ? 10000 : 1);
        outliers.emplace_back((i / 14) * 10.0 + i * 1e-6, 100);
    }
    outliers.emplace_back(1e12, 1);
    for (const auto *sample : {&shifted, &tiny, &close, &outliers}) CheckPartitions(*sample);

    std::vector<WeightedValue> heavy = {{0, 1}, {0.4, 1000000000}, {0.500001, 1}, {0.500002, 1},
                                              {0.500003, 1}, {0.500010, 1}, {0.500011, 1}, {0.500012, 1}, {1, 1}};
    if (Breaks(heavy, 5, false) != std::vector<double>{0, 0.4, 0.500003, 0.500012, 1}) {
        throw std::runtime_error("heavy prefix regression");
    }

    heavy[1].first = 0.5;
    if (Breaks(heavy, 5, false) != std::vector<double>{0, 0.500001, 0.500003, 0.500012, 1}) {
        throw std::runtime_error("adjacent heavy value regression");
    }

    using namespace eviltransform::detail;
    for (size_t i = 0; i < 568; ++i) {
        const double lat = 18.125 + i / 16.0;
        auto check = [&](Span span) {
            const double start = 72 + span.lo / 1024.0;
            const double end = 72 + (span.hi + 1) / 1024.0;
            if (!InChina(lat, start) || !InChina(std::nextafter(lat + 0.0625, lat), std::nextafter(end, start))) {
                throw std::runtime_error("band boundary excluded");
            }
        };
        for (auto span : BAND_SPANS[i]) check(span);
        const unsigned meta = OVERFLOW_META[i];
        for (unsigned j = 0; j < (meta & 7); ++j) check(OVERFLOW_SPANS[(meta >> 3) + j]);
    }

    // Check SIMD pair transform parity against single-point transforms, including NaNs and boundaries.
    const TransformKind kinds[] = {
        TransformKind::Wgs2Gcj, TransformKind::Gcj2Wgs, TransformKind::Gcj2Bd,
        TransformKind::Bd2Gcj,  TransformKind::Wgs2Bd,  TransformKind::Bd2Wgs,
    };
    auto check_pair = [&](double x0, double y0, double x1, double y1) {
        for (TransformKind k : kinds) {
            double sx0 = x0, sy0 = y0, sx1 = x1, sy1 = y1;
            if (InChina(sy0, sx0)) ApplyInsideKind(sx0, sy0, k);
            if (InChina(sy1, sx1)) ApplyInsideKind(sx1, sy1, k);

            double px0 = x0, py0 = y0, px1 = x1, py1 = y1;
            const bool in0 = InChina(py0, px0), in1 = InChina(py1, px1);
            if (in0 && in1) {
                switch (k) {
                case TransformKind::Wgs2Gcj: ApplyInsidePair<TransformKind::Wgs2Gcj>(px0, py0, px1, py1); break;
                case TransformKind::Gcj2Wgs: ApplyInsidePair<TransformKind::Gcj2Wgs>(px0, py0, px1, py1); break;
                case TransformKind::Gcj2Bd: ApplyInsidePair<TransformKind::Gcj2Bd>(px0, py0, px1, py1); break;
                case TransformKind::Bd2Gcj: ApplyInsidePair<TransformKind::Bd2Gcj>(px0, py0, px1, py1); break;
                case TransformKind::Wgs2Bd: ApplyInsidePair<TransformKind::Wgs2Bd>(px0, py0, px1, py1); break;
                case TransformKind::Bd2Wgs: ApplyInsidePair<TransformKind::Bd2Wgs>(px0, py0, px1, py1); break;
                }
            } else {
                if (in0) ApplyInsideKind(px0, py0, k);
                if (in1) ApplyInsideKind(px1, py1, k);
            }
            auto eq = [](double a, double b) {
                return (std::isnan(a) && std::isnan(b)) || a == b;
            };
            if (!eq(sx0, px0) || !eq(sy0, py0) || !eq(sx1, px1) || !eq(sy1, py1)) {
                throw std::runtime_error("SIMD pair mismatch");
            }
        }
    };
    check_pair(116.404, 39.915, 121.4737, 31.2304);
    check_pair(116.404, 39.915, 126.9780, 37.5665);
    check_pair(126.9780, 37.5665, 114.1589, 22.2819);
    check_pair(std::numeric_limits<double>::quiet_NaN(), 30.0, 116.404, 39.915);
    check_pair(120.0, std::numeric_limits<double>::quiet_NaN(), 121.5654, 25.033);

    // Check SinCosPiX2 across all 16 quadrant combinations and large arguments.
    {
        const double samples[] = {
            0.07, 0.41, 0.9503333333333334, 1.43,
            -0.07, -0.41, -0.95, -1.43,
            39.915 * X_PI_OVER_PI, 116.404 * X_PI_OVER_PI,
            39.91533699351021 * X_PI_OVER_PI, 116.40386949371029 * X_PI_OVER_PI,
        };
        for (double a : samples) {
            for (double b : samples) {
                const auto [sv, cv] = SinCosPiX2(F64x2::New(a, b));
                const double got_s[2] = {sv.Lo(), sv.Hi()};
                const double got_c[2] = {cv.Lo(), cv.Hi()};
                const double ts[2] = {a, b};
                for (int lane = 0; lane < 2; ++lane) {
                    const double es = std::sin(ts[lane] * PI);
                    const double ec = std::cos(ts[lane] * PI);
                    if (std::abs(got_s[lane] - es) > 1e-11 || std::abs(got_c[lane] - ec) > 1e-11) {
                        std::ostringstream os;
                        os << std::setprecision(17) << "SinCosPiX2 mismatch lane=" << lane
                           << " a=" << a << " b=" << b << " got=(" << got_s[lane] << ", " << got_c[lane]
                           << ") want=(" << es << ", " << ec << ")";
                        throw std::runtime_error(os.str());
                    }
                }
            }
        }
    }

    // Check all six custom transforms against golden Beijing fixtures (single and paired paths).
    {
        struct Case {
            TransformKind kind;
            double x, y, ex, ey, tol;
        };
        const Case cases[] = {
            {TransformKind::Wgs2Gcj, 116.404, 39.915, 116.41024449916938, 39.91640428150164, 1e-6},
            {TransformKind::Gcj2Wgs, 116.41024449916938, 39.91640428150164, 116.404, 39.915, 3e-5},
            {TransformKind::Gcj2Bd, 116.404, 39.915, 116.41036949371029, 39.92133699351021, 1e-6},
            {TransformKind::Bd2Gcj, 116.41036949371029, 39.92133699351021, 116.404, 39.915, 1e-6},
            {TransformKind::Wgs2Bd, 116.404, 39.915, 116.41662724378733, 39.922699552216216, 3e-5},
            {TransformKind::Bd2Wgs, 116.41662724378733, 39.922699552216216, 116.404, 39.915, 3e-5},
        };
        for (size_t idx = 0; idx < sizeof(cases) / sizeof(cases[0]); ++idx) {
            const auto &c = cases[idx];
            double x = c.x, y = c.y;
            ApplyInsideKind(x, y, c.kind);
            if (std::abs(x - c.ex) > c.tol || std::abs(y - c.ey) > c.tol) {
                std::ostringstream os;
                os << std::setprecision(17) << "Transform golden mismatch case=" << idx
                   << " got=(" << x << ", " << y << ") want=(" << c.ex << ", " << c.ey << ")";
                throw std::runtime_error(os.str());
            }
        }
    }

    // Check Counts (AddNoGrow, Grow, Merge, -0.0) and single-pass RadixSort across sizes.
    {
        Counts a, b;
        std::vector<uint64_t> direct;
        for (int i = -400; i <= 400; ++i) {
            const double v = i == 0 ? -0.0 : static_cast<double>(i) * 0.25;
            if (!a.AddNoGrow(v)) a.Add(v);
            if (i % 2 == 0) {
                if (!b.AddNoGrow(v)) b.Add(v);
                direct.push_back(Key(v));
            }
            direct.push_back(Key(v));
        }
        if (!a.AddNoGrow(0.0)) a.Add(0.0);
        direct.push_back(Key(0.0));
        a.Merge(b);
        const auto from_counts = a.Sorted();
        const auto from_direct = SortedKeys(direct);
        if (from_counts != from_direct) {
            throw std::runtime_error("Counts vs SortedKeys mismatch");
        }
        for (size_t sz : {size_t{0}, size_t{1}, size_t{256}, size_t{257}, size_t{1500}}) {
            std::vector<uint64_t> keys;
            keys.reserve(sz);
            for (size_t i = 0; i < sz; ++i) {
                const double val = (i % 7 == 0) ? -1e308 / (i + 1)
                                   : (i % 5 == 0) ? 1e308 / (i + 1)
                                                  : static_cast<double>(static_cast<int>(random() % 10000) - 5000) * 1e-3;
                keys.push_back(Key(val));
            }
            auto copy = keys;
            RadixSort(keys, [](uint64_t k) { return k; });
            std::sort(copy.begin(), copy.end());
            if (keys != copy) throw std::runtime_error("RadixSort mismatch");
        }
    }

    // Check multi-vertex WKB parity (odd count, mixed inside/outside China).
    {
        std::string wkb(9 + 5 * 16, '\0');
        wkb[0] = 1;
        const std::uint32_t type = 2, npts = 5;
        std::memcpy(wkb.data() + 1, &type, 4);
        std::memcpy(wkb.data() + 5, &npts, 4);
        const double coords[5][2] = {
            {116.404, 39.915}, {126.978, 37.5665}, {121.4737, 31.2304}, {114.1589, 22.2819}, {105.8342, 21.0278},
        };
        for (int i = 0; i < 5; ++i) {
            StoreDouble<true>(wkb.data() + 9 + i * 16, coords[i][0]);
            StoreDouble<true>(wkb.data() + 9 + i * 16 + 8, coords[i][1]);
        }
        const auto out = eviltransform::TransformWKB(wkb.data(), wkb.size(), eviltransform::Crs::Wgs84, eviltransform::Crs::Bd09);
        for (int i = 0; i < 5; ++i) {
            double ex = coords[i][0], ey = coords[i][1];
            eviltransform::TransformXY(ex, ey, eviltransform::Crs::Wgs84, eviltransform::Crs::Bd09);
            const double ax = LoadDouble<true>(out.data() + 9 + i * 16);
            const double ay = LoadDouble<true>(out.data() + 9 + i * 16 + 8);
            if (std::abs(ax - ex) > 1e-13 || std::abs(ay - ey) > 1e-13) {
                throw std::runtime_error("WKB multi-vertex mismatch");
            }
        }
    }
}
