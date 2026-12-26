#pragma once

#include "china_bounds.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <tuple>
#include <utility>

#if defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define EVILTRANSFORM_SIMD_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#ifdef __FMA__
#include <immintrin.h>
#endif
#define EVILTRANSFORM_SIMD_SSE2 1
#endif

namespace eviltransform {

enum class Crs { Wgs84, Gcj02, Bd09 };

namespace detail {

constexpr double PI = 3.141592653589793238462643383279502884;
constexpr double FRAC_1_SQRT_2 = 0.707106781186547524400844362104849039;
constexpr double EARTH_R = 6378137.0;
constexpr double EE = 0.00669342162296594323;
constexpr double X_PI_OVER_PI = 3000.0 / 180.0;
constexpr double DEG_TO_RAD = PI / 180.0;
constexpr double LAT_SCALE = 180.0 / (EARTH_R * (1.0 - EE) * PI);
constexpr double LNG_SCALE = 180.0 / (EARTH_R * PI);
constexpr double ROUND_MAGIC = 6755399441055744.0;

constexpr double S1 = -1.0 / 6.0;
constexpr double S2 = 1.0 / 120.0;
constexpr double S3 = -1.0 / 5040.0;
constexpr double S4 = 1.0 / 362880.0;
constexpr double S5 = -1.0 / 39916800.0;
constexpr double S6 = 1.0 / 6227020800.0;
constexpr double S7 = -1.0 / 1307674368000.0;

constexpr double C1 = -0.5;
constexpr double C2 = 1.0 / 24.0;
constexpr double C3 = -1.0 / 720.0;
constexpr double C4 = 1.0 / 40320.0;
constexpr double C5 = -1.0 / 3628800.0;
constexpr double C6 = 1.0 / 479001600.0;
constexpr double C7 = -1.0 / 87178291200.0;
constexpr double C8 = 1.0 / 20922789888000.0;

enum class TransformKind {
    Wgs2Gcj,
    Gcj2Wgs,
    Gcj2Bd,
    Bd2Gcj,
    Wgs2Bd,
    Bd2Wgs,
};

inline bool IsValidCrs(Crs crs) {
    return crs == Crs::Wgs84 || crs == Crs::Gcj02 || crs == Crs::Bd09;
}

inline TransformKind MakeTransformKind(Crs from, Crs to) {
    if (from == Crs::Wgs84 && to == Crs::Gcj02) return TransformKind::Wgs2Gcj;
    if (from == Crs::Gcj02 && to == Crs::Wgs84) return TransformKind::Gcj2Wgs;
    if (from == Crs::Gcj02 && to == Crs::Bd09) return TransformKind::Gcj2Bd;
    if (from == Crs::Bd09 && to == Crs::Gcj02) return TransformKind::Bd2Gcj;
    if (from == Crs::Wgs84 && to == Crs::Bd09) return TransformKind::Wgs2Bd;
    if (from == Crs::Bd09 && to == Crs::Wgs84) return TransformKind::Bd2Wgs;
    throw std::invalid_argument("Unsupported coordinate reference system");
}

EVILTRANSFORM_FORCE_INLINE double ScalarFma(double a, double b, double c) {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__FMA__)
    return std::fma(a, b, c);
#else
    return a * b + c;
#endif
}

#if defined(EVILTRANSFORM_SIMD_NEON)
struct F64x2 {
    float64x2_t v;

    EVILTRANSFORM_FORCE_INLINE static F64x2 Splat(double val) { return {vdupq_n_f64(val)}; }
    EVILTRANSFORM_FORCE_INLINE static F64x2 New(double lo, double hi) {
        return {vsetq_lane_f64(hi, vdupq_n_f64(lo), 1)};
    }
    EVILTRANSFORM_FORCE_INLINE double Lo() const { return vgetq_lane_f64(v, 0); }
    EVILTRANSFORM_FORCE_INLINE double Hi() const { return vgetq_lane_f64(v, 1); }
    EVILTRANSFORM_FORCE_INLINE F64x2 Add(F64x2 rhs) const { return {vaddq_f64(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sub(F64x2 rhs) const { return {vsubq_f64(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Mul(F64x2 rhs) const { return {vmulq_f64(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Div(F64x2 rhs) const { return {vdivq_f64(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fma(F64x2 mul_rhs, F64x2 add_rhs) const {
        return {vfmaq_f64(add_rhs.v, v, mul_rhs.v)};
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fnma(F64x2 mul_rhs, F64x2 add_rhs) const {
        return {vfmsq_f64(add_rhs.v, v, mul_rhs.v)};
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sqrt() const { return {vsqrtq_f64(v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Abs() const { return {vabsq_f64(v)}; }

    EVILTRANSFORM_FORCE_INLINE static std::pair<F64x2, F64x2> SinCosPiSelect(
        F64x2 s, F64x2 c, F64x2 rounded_magic) {
        const uint64x2_t bits = vreinterpretq_u64_f64(rounded_magic.v);
        const uint64x2_t one = vdupq_n_u64(1);
        const uint64x2_t two = vdupq_n_u64(2);
        const uint64x2_t swap_mask = vtstq_u64(bits, one);
        const uint64x2_t sin_sign = vshlq_n_u64(vandq_u64(bits, two), 62);
        const uint64x2_t cos_sign = vshlq_n_u64(vandq_u64(vaddq_u64(bits, one), two), 62);
        const float64x2_t s_sel = vbslq_f64(swap_mask, c.v, s.v);
        const float64x2_t c_sel = vbslq_f64(swap_mask, s.v, c.v);
        const float64x2_t sin_out = vreinterpretq_f64_u64(veorq_u64(vreinterpretq_u64_f64(s_sel), sin_sign));
        const float64x2_t cos_out = vreinterpretq_f64_u64(veorq_u64(vreinterpretq_u64_f64(c_sel), cos_sign));
        return {{sin_out}, {cos_out}};
    }
};
#elif defined(EVILTRANSFORM_SIMD_SSE2)
struct F64x2 {
    __m128d v;

    EVILTRANSFORM_FORCE_INLINE static F64x2 Splat(double val) { return {_mm_set1_pd(val)}; }
    EVILTRANSFORM_FORCE_INLINE static F64x2 New(double lo, double hi) { return {_mm_set_pd(hi, lo)}; }
    EVILTRANSFORM_FORCE_INLINE double Lo() const { return _mm_cvtsd_f64(v); }
    EVILTRANSFORM_FORCE_INLINE double Hi() const { return _mm_cvtsd_f64(_mm_unpackhi_pd(v, v)); }
    EVILTRANSFORM_FORCE_INLINE F64x2 Add(F64x2 rhs) const { return {_mm_add_pd(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sub(F64x2 rhs) const { return {_mm_sub_pd(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Mul(F64x2 rhs) const { return {_mm_mul_pd(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Div(F64x2 rhs) const { return {_mm_div_pd(v, rhs.v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fma(F64x2 mul_rhs, F64x2 add_rhs) const {
#ifdef __FMA__
        return {_mm_fmadd_pd(v, mul_rhs.v, add_rhs.v)};
#else
        return {_mm_add_pd(_mm_mul_pd(v, mul_rhs.v), add_rhs.v)};
#endif
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fnma(F64x2 mul_rhs, F64x2 add_rhs) const {
#ifdef __FMA__
        return {_mm_fnmadd_pd(v, mul_rhs.v, add_rhs.v)};
#else
        return {_mm_sub_pd(add_rhs.v, _mm_mul_pd(v, mul_rhs.v))};
#endif
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sqrt() const { return {_mm_sqrt_pd(v)}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Abs() const {
        const __m128d mask = _mm_castsi128_pd(_mm_set1_epi64x(0x7FFFFFFFFFFFFFFFLL));
        return {_mm_and_pd(v, mask)};
    }

    EVILTRANSFORM_FORCE_INLINE static std::pair<F64x2, F64x2> SinCosPiSelect(
        F64x2 s, F64x2 c, F64x2 rounded_magic) {
        const __m128i bits = _mm_castpd_si128(rounded_magic.v);
        const __m128i one = _mm_set1_epi64x(1);
        const __m128i two = _mm_set1_epi64x(2);
        const __m128i zero = _mm_setzero_si128();
        const __m128i swap_bit = _mm_and_si128(bits, one);
        const __m128i swap_mask_i = _mm_sub_epi64(zero, swap_bit);
        const __m128d swap_mask = _mm_castsi128_pd(swap_mask_i);
        const __m128d sin_sign = _mm_castsi128_pd(_mm_slli_epi64(_mm_and_si128(bits, two), 62));
        const __m128d cos_sign =
            _mm_castsi128_pd(_mm_slli_epi64(_mm_and_si128(_mm_add_epi64(bits, one), two), 62));
        const __m128d s_sel = _mm_or_pd(_mm_and_pd(swap_mask, c.v), _mm_andnot_pd(swap_mask, s.v));
        const __m128d c_sel = _mm_or_pd(_mm_and_pd(swap_mask, s.v), _mm_andnot_pd(swap_mask, c.v));
        return {{_mm_xor_pd(s_sel, sin_sign)}, {_mm_xor_pd(c_sel, cos_sign)}};
    }
};
#else
struct F64x2 {
    double v[2];

    EVILTRANSFORM_FORCE_INLINE static F64x2 Splat(double val) { return {{val, val}}; }
    EVILTRANSFORM_FORCE_INLINE static F64x2 New(double lo, double hi) { return {{lo, hi}}; }
    EVILTRANSFORM_FORCE_INLINE double Lo() const { return v[0]; }
    EVILTRANSFORM_FORCE_INLINE double Hi() const { return v[1]; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Add(F64x2 rhs) const { return {{v[0] + rhs.v[0], v[1] + rhs.v[1]}}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sub(F64x2 rhs) const { return {{v[0] - rhs.v[0], v[1] - rhs.v[1]}}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Mul(F64x2 rhs) const { return {{v[0] * rhs.v[0], v[1] * rhs.v[1]}}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Div(F64x2 rhs) const { return {{v[0] / rhs.v[0], v[1] / rhs.v[1]}}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fma(F64x2 mul_rhs, F64x2 add_rhs) const {
        return {{ScalarFma(v[0], mul_rhs.v[0], add_rhs.v[0]),
                 ScalarFma(v[1], mul_rhs.v[1], add_rhs.v[1])}};
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Fnma(F64x2 mul_rhs, F64x2 add_rhs) const {
        return {{ScalarFma(-v[0], mul_rhs.v[0], add_rhs.v[0]),
                 ScalarFma(-v[1], mul_rhs.v[1], add_rhs.v[1])}};
    }
    EVILTRANSFORM_FORCE_INLINE F64x2 Sqrt() const { return {{std::sqrt(v[0]), std::sqrt(v[1])}}; }
    EVILTRANSFORM_FORCE_INLINE F64x2 Abs() const { return {{std::abs(v[0]), std::abs(v[1])}}; }

    EVILTRANSFORM_FORCE_INLINE static std::pair<F64x2, F64x2> SinCosPiSelect(
        F64x2 s, F64x2 c, F64x2 rounded_magic) {
        F64x2 sin_out{}, cos_out{};
        for (int i = 0; i < 2; ++i) {
            std::uint64_t bits;
            std::memcpy(&bits, &rounded_magic.v[i], sizeof(bits));
            switch (bits & 3U) {
            case 0: sin_out.v[i] = s.v[i]; cos_out.v[i] = c.v[i]; break;
            case 1: sin_out.v[i] = c.v[i]; cos_out.v[i] = -s.v[i]; break;
            case 2: sin_out.v[i] = -s.v[i]; cos_out.v[i] = -c.v[i]; break;
            default: sin_out.v[i] = -c.v[i]; cos_out.v[i] = s.v[i]; break;
            }
        }
        return {sin_out, cos_out};
    }
};
#endif

// Evaluate both series on [-pi/4, pi/4], grouping powers as in pg_eviltransform.
EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> SinCosPolyX2(F64x2 a) {
    const F64x2 a2 = a.Mul(a);
    const F64x2 a4 = a2.Mul(a2);
    const F64x2 a8 = a4.Mul(a4);

    const F64x2 s_lo = a2.Fma(F64x2::Splat(S3), F64x2::Splat(S2))
                           .Fma(a4, a2.Fma(F64x2::Splat(S1), F64x2::Splat(1.0)));
    const F64x2 s_hi = a2.Fma(F64x2::Splat(S7), F64x2::Splat(S6))
                           .Fma(a4, a2.Fma(F64x2::Splat(S5), F64x2::Splat(S4)));
    const F64x2 sin_val = a.Mul(s_hi.Fma(a8, s_lo));

    const F64x2 c_lo = a2.Fma(F64x2::Splat(C3), F64x2::Splat(C2))
                           .Fma(a4, a2.Fma(F64x2::Splat(C1), F64x2::Splat(1.0)));
    const F64x2 c_hi = a2.Fma(F64x2::Splat(C7), F64x2::Splat(C6))
                           .Fma(a4, a2.Fma(F64x2::Splat(C5), F64x2::Splat(C4)));
    const F64x2 cos_val = a8.Mul(a8).Fma(F64x2::Splat(C8), c_hi.Fma(a8, c_lo));
    return {sin_val, cos_val};
}

EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> SinCosPiX2(F64x2 t) {
    const F64x2 magic = F64x2::Splat(ROUND_MAGIC);
    const F64x2 u = t.Add(t);
    const F64x2 rounded_magic = u.Add(magic);
    const F64x2 k2 = rounded_magic.Sub(magic);
    const F64x2 frac = F64x2::Splat(-0.5).Fma(k2, t);
    const F64x2 angle = frac.Mul(F64x2::Splat(PI));
    const auto [s, c] = SinCosPolyX2(angle);
    return F64x2::SinCosPiSelect(s, c, rounded_magic);
}

EVILTRANSFORM_FORCE_INLINE std::pair<double, double> SinCosLatChinaScalar(double lat) {
    const double angle = (lat - 45.0) * DEG_TO_RAD;
    const double a2 = angle * angle;
    const double a4 = a2 * a2;
    const double a8 = a4 * a4;
    const double s_lo = ScalarFma(ScalarFma(a2, S3, S2), a4, ScalarFma(a2, S1, 1.0));
    const double s_hi = ScalarFma(ScalarFma(a2, S7, S6), a4, ScalarFma(a2, S5, S4));
    const double sa = angle * ScalarFma(s_hi, a8, s_lo);

    const double c_lo = ScalarFma(ScalarFma(a2, C3, C2), a4, ScalarFma(a2, C1, 1.0));
    const double c_hi = ScalarFma(ScalarFma(a2, C7, C6), a4, ScalarFma(a2, C5, C4));
    const double ca = ScalarFma(a8 * a8, C8, ScalarFma(c_hi, a8, c_lo));
    return {(ca + sa) * FRAC_1_SQRT_2, (ca - sa) * FRAC_1_SQRT_2};
}

EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> SinCosLatChinaX2(F64x2 lat) {
    const F64x2 angle = lat.Sub(F64x2::Splat(45.0)).Mul(F64x2::Splat(DEG_TO_RAD));
    const auto [sa, ca] = SinCosPolyX2(angle);
    const F64x2 k = F64x2::Splat(FRAC_1_SQRT_2);
    return {ca.Add(sa).Mul(k), ca.Sub(sa).Mul(k)};
}

EVILTRANSFORM_FORCE_INLINE std::pair<double, double> DeltaInChina(double lat, double lng) {
    const double x = lng - 105.0;
    const double y = lat - 35.0;

    // Pack [x/12, y/12] and [x/30, y/30] into 2-lane SIMD evaluations.
    const F64x2 xy = F64x2::New(x, y);
    const auto [s12_v, c12_v] = SinCosPiX2(xy.Mul(F64x2::Splat(1.0 / 12.0)));
    const auto [s30_v, unused_c30] = SinCosPiX2(xy.Mul(F64x2::Splat(1.0 / 30.0)));
    (void)unused_c30;

    const F64x2 s2_v = s12_v.Add(s12_v).Mul(c12_v);
    const F64x2 c2_v = c12_v.Add(c12_v).Fma(c12_v, F64x2::Splat(-1.0));
    const F64x2 s4_v = s2_v.Add(s2_v).Mul(c2_v);
    const F64x2 c4_v = c2_v.Add(c2_v).Fma(c2_v, F64x2::Splat(-1.0));
    const F64x2 s12_full = s4_v.Mul(F64x2::Splat(-4.0).Fma(s4_v.Mul(s4_v), F64x2::Splat(3.0)));

    const double sx_12 = s12_v.Lo(), sy_12 = s12_v.Hi();
    const double sx_30 = s30_v.Lo(), sy_30 = s30_v.Hi();
    const double sx_3 = s4_v.Lo(), sy_3 = s4_v.Hi();
    const double sx_1 = s12_full.Lo(), sy_1 = s12_full.Hi();
    const double cx_4 = c4_v.Lo();

    const double cx_1 = cx_4 * ScalarFma(4.0, cx_4 * cx_4, -3.0);
    const double sx_2 = (sx_1 + sx_1) * cx_1;
    const double sx_6 = sx_2 * ScalarFma(-4.0, sx_2 * sx_2, 3.0);

    const double shared_trig = 20.0 * (sx_6 + sx_2);
    const double trig_lat =
        ScalarFma(320.0, sy_30, ScalarFma(160.0, sy_12, ScalarFma(40.0, sy_3, ScalarFma(20.0, sy_1, shared_trig))));
    const double trig_lng =
        ScalarFma(300.0, sx_30, ScalarFma(150.0, sx_12, ScalarFma(40.0, sx_3, ScalarFma(20.0, sx_1, shared_trig))));

    const double xy_prod = x * y;
    const double abs_x = std::sqrt(std::abs(x));
    const double poly_lat = ScalarFma(
        0.2, abs_x,
        ScalarFma(0.1, xy_prod,
                  ScalarFma(0.2, y * y, ScalarFma(3.0, y, ScalarFma(2.0, x, -100.0)))));
    const double poly_lng = ScalarFma(
        0.1, abs_x,
        ScalarFma(0.1, xy_prod,
                  ScalarFma(0.1, x * x, ScalarFma(2.0, y, x + 300.0))));
    double d_lat = ScalarFma(trig_lat, 2.0 / 3.0, poly_lat);
    double d_lng = ScalarFma(trig_lng, 2.0 / 3.0, poly_lng);

    const auto [sin_lat, cos_lat] = SinCosLatChinaScalar(lat);
    const double magic = ScalarFma(-EE, sin_lat * sin_lat, 1.0);
    const double sqrt_magic = std::sqrt(magic);

    d_lat = d_lat * ((magic * sqrt_magic) * LAT_SCALE);
    d_lng = (d_lng * (sqrt_magic * LNG_SCALE)) / cos_lat;
    return {d_lat, d_lng};
}

EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> DeltaInChinaX2(F64x2 lat, F64x2 lng) {
    const F64x2 x = lng.Sub(F64x2::Splat(105.0));
    const F64x2 y = lat.Sub(F64x2::Splat(35.0));

    const auto [sx_12, cx_12] = SinCosPiX2(x.Mul(F64x2::Splat(1.0 / 12.0)));
    const auto [sy_12, cy_12] = SinCosPiX2(y.Mul(F64x2::Splat(1.0 / 12.0)));
    const auto [sx_30, u0] = SinCosPiX2(x.Mul(F64x2::Splat(1.0 / 30.0)));
    const auto [sy_30, u1] = SinCosPiX2(y.Mul(F64x2::Splat(1.0 / 30.0)));
    (void)u0;
    (void)u1;

    const F64x2 sx2 = sx_12.Add(sx_12).Mul(cx_12);
    const F64x2 cx2 = cx_12.Add(cx_12).Fma(cx_12, F64x2::Splat(-1.0));
    const F64x2 sx_3 = sx2.Add(sx2).Mul(cx2);
    const F64x2 cx4 = cx2.Add(cx2).Fma(cx2, F64x2::Splat(-1.0));
    const F64x2 sx_1 = sx_3.Mul(F64x2::Splat(-4.0).Fma(sx_3.Mul(sx_3), F64x2::Splat(3.0)));
    const F64x2 cx_1 = cx4.Mul(F64x2::Splat(4.0).Fma(cx4.Mul(cx4), F64x2::Splat(-3.0)));
    const F64x2 sx_2 = sx_1.Add(sx_1).Mul(cx_1);
    const F64x2 sx_6 = sx_2.Mul(F64x2::Splat(-4.0).Fma(sx_2.Mul(sx_2), F64x2::Splat(3.0)));

    const F64x2 sy2 = sy_12.Add(sy_12).Mul(cy_12);
    const F64x2 cy2 = cy_12.Add(cy_12).Fma(cy_12, F64x2::Splat(-1.0));
    const F64x2 sy_3 = sy2.Add(sy2).Mul(cy2);
    const F64x2 sy_1 = sy_3.Mul(F64x2::Splat(-4.0).Fma(sy_3.Mul(sy_3), F64x2::Splat(3.0)));

    const F64x2 shared_trig = F64x2::Splat(20.0).Mul(sx_6.Add(sx_2));
    const F64x2 two_thirds = F64x2::Splat(2.0 / 3.0);

    const F64x2 trig_lat = F64x2::Splat(320.0).Fma(
        sy_30, F64x2::Splat(160.0).Fma(
                   sy_12, F64x2::Splat(40.0).Fma(sy_3, F64x2::Splat(20.0).Fma(sy_1, shared_trig))));
    const F64x2 trig_lng = F64x2::Splat(300.0).Fma(
        sx_30, F64x2::Splat(150.0).Fma(
                   sx_12, F64x2::Splat(40.0).Fma(sx_3, F64x2::Splat(20.0).Fma(sx_1, shared_trig))));

    const F64x2 xy = x.Mul(y);
    const F64x2 abs_x = x.Abs().Sqrt();
    const F64x2 poly_lat = F64x2::Splat(0.2).Fma(
        abs_x,
        F64x2::Splat(0.1).Fma(
            xy,
            F64x2::Splat(0.2).Fma(
                y.Mul(y), F64x2::Splat(3.0).Fma(y, F64x2::Splat(2.0).Fma(x, F64x2::Splat(-100.0))))));
    const F64x2 poly_lng = F64x2::Splat(0.1).Fma(
        abs_x,
        F64x2::Splat(0.1).Fma(
            xy, F64x2::Splat(0.1).Fma(x.Mul(x), F64x2::Splat(2.0).Fma(y, x.Add(F64x2::Splat(300.0))))));
    F64x2 d_lat = trig_lat.Fma(two_thirds, poly_lat);
    F64x2 d_lng = trig_lng.Fma(two_thirds, poly_lng);

    const auto [sin_lat, cos_lat] = SinCosLatChinaX2(lat);
    const F64x2 magic = F64x2::Splat(-EE).Fma(sin_lat.Mul(sin_lat), F64x2::Splat(1.0));
    const F64x2 sqrt_magic = magic.Sqrt();

    d_lat = d_lat.Mul(magic.Mul(sqrt_magic).Mul(F64x2::Splat(LAT_SCALE)));
    d_lng = d_lng.Mul(sqrt_magic.Mul(F64x2::Splat(LNG_SCALE))).Div(cos_lat);
    return {d_lat, d_lng};
}

EVILTRANSFORM_FORCE_INLINE std::pair<double, double> Gcj2BdInChina(double lat, double lng) {
    const auto [s_v, c_v] = SinCosPiX2(F64x2::New(lat * X_PI_OVER_PI, lng * X_PI_OVER_PI));
    const double sin_y = s_v.Lo();
    const double cos_x = c_v.Hi();
    const double r = std::sqrt(ScalarFma(lng, lng, lat * lat));
    const double dz = 0.00002 * sin_y;
    const double dt = 0.000003 * cos_x;
    const double dt2 = dt * dt;
    // The perturbation is at most 3e-6 radians. Rotate directly in Cartesian space.
    const double sin_dt = dt * ScalarFma(-1.0 / 6.0, dt2, 1.0);
    const double cos_dt = ScalarFma(-0.5, dt2, 1.0);
    const double scale = 1.0 + dz / r;
    const double rot_lat = ScalarFma(lng, sin_dt, lat * cos_dt);
    const double rot_lng = ScalarFma(-lat, sin_dt, lng * cos_dt);
    return {ScalarFma(scale, rot_lat, 0.006), ScalarFma(scale, rot_lng, 0.0065)};
}

EVILTRANSFORM_FORCE_INLINE std::pair<double, double> Bd2GcjInChina(double lat, double lng) {
    const double x = lng - 0.0065;
    const double y = lat - 0.006;
    const auto [s_v, c_v] = SinCosPiX2(F64x2::New(y * X_PI_OVER_PI, x * X_PI_OVER_PI));
    const double sin_y = s_v.Lo();
    const double cos_x = c_v.Hi();
    const double r = std::sqrt(ScalarFma(x, x, y * y));
    const double dz = -0.00002 * sin_y;
    const double dt = -0.000003 * cos_x;
    const double dt2 = dt * dt;
    const double sin_dt = dt * ScalarFma(-1.0 / 6.0, dt2, 1.0);
    const double cos_dt = ScalarFma(-0.5, dt2, 1.0);
    const double scale = 1.0 + dz / r;
    const double rot_lat = ScalarFma(x, sin_dt, y * cos_dt);
    const double rot_lng = ScalarFma(-y, sin_dt, x * cos_dt);
    return {scale * rot_lat, scale * rot_lng};
}

EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> Gcj2BdInChinaX2(F64x2 lat, F64x2 lng) {
    const F64x2 k = F64x2::Splat(X_PI_OVER_PI);
    const auto [sin_y, u0] = SinCosPiX2(lat.Mul(k));
    const auto [u1, cos_x] = SinCosPiX2(lng.Mul(k));
    (void)u0;
    (void)u1;
    const F64x2 r = lng.Fma(lng, lat.Mul(lat)).Sqrt();
    const F64x2 dz = sin_y.Mul(F64x2::Splat(0.00002));
    const F64x2 dt = cos_x.Mul(F64x2::Splat(0.000003));
    const F64x2 dt2 = dt.Mul(dt);
    const F64x2 sin_dt = dt.Mul(F64x2::Splat(-1.0 / 6.0).Fma(dt2, F64x2::Splat(1.0)));
    const F64x2 cos_dt = F64x2::Splat(-0.5).Fma(dt2, F64x2::Splat(1.0));
    const F64x2 scale = F64x2::Splat(1.0).Add(dz.Div(r));
    const F64x2 rot_lat = lng.Fma(sin_dt, lat.Mul(cos_dt));
    const F64x2 rot_lng = lat.Fnma(sin_dt, lng.Mul(cos_dt));
    const F64x2 out_lat = scale.Fma(rot_lat, F64x2::Splat(0.006));
    const F64x2 out_lng = scale.Fma(rot_lng, F64x2::Splat(0.0065));
    return {out_lat, out_lng};
}

EVILTRANSFORM_FORCE_INLINE std::pair<F64x2, F64x2> Bd2GcjInChinaX2(F64x2 lat, F64x2 lng) {
    const F64x2 x = lng.Sub(F64x2::Splat(0.0065));
    const F64x2 y = lat.Sub(F64x2::Splat(0.006));
    const F64x2 k = F64x2::Splat(X_PI_OVER_PI);
    const auto [sin_y, u0] = SinCosPiX2(y.Mul(k));
    const auto [u1, cos_x] = SinCosPiX2(x.Mul(k));
    (void)u0;
    (void)u1;
    const F64x2 r = x.Fma(x, y.Mul(y)).Sqrt();
    const F64x2 dz = sin_y.Mul(F64x2::Splat(-0.00002));
    const F64x2 dt = cos_x.Mul(F64x2::Splat(-0.000003));
    const F64x2 dt2 = dt.Mul(dt);
    const F64x2 sin_dt = dt.Mul(F64x2::Splat(-1.0 / 6.0).Fma(dt2, F64x2::Splat(1.0)));
    const F64x2 cos_dt = F64x2::Splat(-0.5).Fma(dt2, F64x2::Splat(1.0));
    const F64x2 scale = F64x2::Splat(1.0).Add(dz.Div(r));
    const F64x2 rot_lat = x.Fma(sin_dt, y.Mul(cos_dt));
    const F64x2 rot_lng = y.Fnma(sin_dt, x.Mul(cos_dt));
    const F64x2 out_lat = scale.Mul(rot_lat);
    const F64x2 out_lng = scale.Mul(rot_lng);
    return {out_lat, out_lng};
}

// Check the original point once. An intermediate GCJ point can cross a band edge.
// x is longitude and y is latitude, matching WKB and DuckDB.
template <TransformKind Kind>
EVILTRANSFORM_FORCE_INLINE void ApplyInside(double &x, double &y) {
    if constexpr (Kind == TransformKind::Wgs2Gcj) {
        const auto [d_lat, d_lng] = DeltaInChina(y, x);
        y += d_lat;
        x += d_lng;
    } else if constexpr (Kind == TransformKind::Gcj2Wgs) {
        const auto [d_lat, d_lng] = DeltaInChina(y, x);
        y -= d_lat;
        x -= d_lng;
    } else if constexpr (Kind == TransformKind::Gcj2Bd) {
        const auto [out_lat, out_lng] = Gcj2BdInChina(y, x);
        y = out_lat;
        x = out_lng;
    } else if constexpr (Kind == TransformKind::Bd2Gcj) {
        const auto [out_lat, out_lng] = Bd2GcjInChina(y, x);
        y = out_lat;
        x = out_lng;
    } else if constexpr (Kind == TransformKind::Wgs2Bd) {
        const auto [d_lat, d_lng] = DeltaInChina(y, x);
        const auto [out_lat, out_lng] = Gcj2BdInChina(y + d_lat, x + d_lng);
        y = out_lat;
        x = out_lng;
    } else if constexpr (Kind == TransformKind::Bd2Wgs) {
        const auto [gcj_lat, gcj_lng] = Bd2GcjInChina(y, x);
        const auto [d_lat, d_lng] = DeltaInChina(gcj_lat, gcj_lng);
        y = gcj_lat - d_lat;
        x = gcj_lng - d_lng;
    }
}

template <TransformKind Kind>
EVILTRANSFORM_FORCE_INLINE void ApplyInsidePair(double &x0, double &y0, double &x1, double &y1) {
    const F64x2 lat = F64x2::New(y0, y1);
    const F64x2 lng = F64x2::New(x0, x1);
    F64x2 out_lat{}, out_lng{};
    if constexpr (Kind == TransformKind::Wgs2Gcj) {
        const auto [d_lat, d_lng] = DeltaInChinaX2(lat, lng);
        out_lat = lat.Add(d_lat);
        out_lng = lng.Add(d_lng);
    } else if constexpr (Kind == TransformKind::Gcj2Wgs) {
        const auto [d_lat, d_lng] = DeltaInChinaX2(lat, lng);
        out_lat = lat.Sub(d_lat);
        out_lng = lng.Sub(d_lng);
    } else if constexpr (Kind == TransformKind::Gcj2Bd) {
        std::tie(out_lat, out_lng) = Gcj2BdInChinaX2(lat, lng);
    } else if constexpr (Kind == TransformKind::Bd2Gcj) {
        std::tie(out_lat, out_lng) = Bd2GcjInChinaX2(lat, lng);
    } else if constexpr (Kind == TransformKind::Wgs2Bd) {
        const auto [d_lat, d_lng] = DeltaInChinaX2(lat, lng);
        std::tie(out_lat, out_lng) = Gcj2BdInChinaX2(lat.Add(d_lat), lng.Add(d_lng));
    } else if constexpr (Kind == TransformKind::Bd2Wgs) {
        const auto [gcj_lat, gcj_lng] = Bd2GcjInChinaX2(lat, lng);
        const auto [d_lat, d_lng] = DeltaInChinaX2(gcj_lat, gcj_lng);
        out_lat = gcj_lat.Sub(d_lat);
        out_lng = gcj_lng.Sub(d_lng);
    }
    y0 = out_lat.Lo();
    y1 = out_lat.Hi();
    x0 = out_lng.Lo();
    x1 = out_lng.Hi();
}

inline void ApplyInsideKind(double &x, double &y, TransformKind kind) {
    switch (kind) {
    case TransformKind::Wgs2Gcj: ApplyInside<TransformKind::Wgs2Gcj>(x, y); return;
    case TransformKind::Gcj2Wgs: ApplyInside<TransformKind::Gcj2Wgs>(x, y); return;
    case TransformKind::Gcj2Bd: ApplyInside<TransformKind::Gcj2Bd>(x, y); return;
    case TransformKind::Bd2Gcj: ApplyInside<TransformKind::Bd2Gcj>(x, y); return;
    case TransformKind::Wgs2Bd: ApplyInside<TransformKind::Wgs2Bd>(x, y); return;
    case TransformKind::Bd2Wgs: ApplyInside<TransformKind::Bd2Wgs>(x, y); return;
    }
}

} // namespace detail

inline void TransformXY(double &x, double &y, Crs from, Crs to) {
    if (!detail::IsValidCrs(from) || !detail::IsValidCrs(to)) {
        throw std::invalid_argument("Unsupported coordinate reference system");
    }
    if (from != to && detail::InChina(y, x)) {
        detail::ApplyInsideKind(x, y, detail::MakeTransformKind(from, to));
    }
}

} // namespace eviltransform
