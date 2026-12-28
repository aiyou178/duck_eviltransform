#pragma once

#include "coord.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include <stdexcept>
#include <string>

namespace eviltransform {
namespace detail {

inline constexpr bool HostLittleEndian() {
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return false;
#else
    return true;
#endif
}

EVILTRANSFORM_FORCE_INLINE std::uint32_t ByteSwap32(std::uint32_t v) {
#if defined(_MSC_VER)
    return _byteswap_ulong(v);
#elif defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap32(v);
#else
    return ((v & 0x000000FFU) << 24) | ((v & 0x0000FF00U) << 8) |
           ((v & 0x00FF0000U) >> 8) | ((v & 0xFF000000U) >> 24);
#endif
}

EVILTRANSFORM_FORCE_INLINE std::uint64_t ByteSwap64(std::uint64_t v) {
#if defined(_MSC_VER)
    return _byteswap_uint64(v);
#elif defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap64(v);
#else
    return ((v & 0x00000000000000FFULL) << 56) | ((v & 0x000000000000FF00ULL) << 40) |
           ((v & 0x0000000000FF0000ULL) << 24) | ((v & 0x00000000FF000000ULL) << 8) |
           ((v & 0x000000FF00000000ULL) >> 8) | ((v & 0x0000FF0000000000ULL) >> 24) |
           ((v & 0x00FF000000000000ULL) >> 40) | ((v & 0xFF00000000000000ULL) >> 56);
#endif
}

template <bool Little>
EVILTRANSFORM_FORCE_INLINE double LoadDouble(const char *p) {
    std::uint64_t bits;
    static_assert(sizeof(double) == sizeof(bits), "WKB requires 64-bit doubles");
    std::memcpy(&bits, p, sizeof(bits));
    if constexpr (Little != HostLittleEndian()) bits = ByteSwap64(bits);
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

template <bool Little>
EVILTRANSFORM_FORCE_INLINE void StoreDouble(char *p, double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    if constexpr (Little != HostLittleEndian()) bits = ByteSwap64(bits);
    std::memcpy(p, &bits, sizeof(bits));
}

class WKBTransformer {
public:
    WKBTransformer(char *data, std::size_t size, Crs from, Crs to) : output(data), size(size), from(from), to(to) {
        if (!IsValidCrs(from) || !IsValidCrs(to)) {
            throw std::invalid_argument("Unsupported coordinate reference system");
        }
        if (data == nullptr || size < 5) {
            Fail("Truncated WKB geometry header");
        }
        if (from != to) {
            kind = MakeTransformKind(from, to);
        }
    }

    void Run() {
        Geometry(1, 0, 0);
        if (position != size) {
            Fail("Unexpected trailing bytes after WKB geometry");
        }
    }

private:
    struct GeometryType {
        std::uint32_t base;
        unsigned dimensions;
        unsigned dimension_flags;
        bool has_srid;
    };

    char *output;
    std::size_t size;
    std::size_t position = 0;
    Crs from;
    Crs to;
    TransformKind kind = TransformKind::Wgs2Gcj;

    [[noreturn]] static void Fail(const char *message) {
        throw std::invalid_argument(message);
    }

    void Require(std::size_t count) const {
        if (count > size - position) {
            Fail("Truncated WKB geometry payload");
        }
    }

    std::uint8_t ReadByte() {
        Require(1);
        return static_cast<std::uint8_t>(output[position++]);
    }

    std::uint32_t ReadUInt32(bool little_endian) {
        Require(4);
        std::uint32_t value;
        std::memcpy(&value, output + position, sizeof(value));
        if (little_endian != HostLittleEndian()) value = ByteSwap32(value);
        position += 4;
        return value;
    }

    void WriteUInt32(std::size_t offset, std::uint32_t value, bool little_endian) {
        if (little_endian != HostLittleEndian()) value = ByteSwap32(value);
        std::memcpy(output + offset, &value, sizeof(value));
    }

    static GeometryType DecodeType(std::uint32_t raw_type) {
        constexpr std::uint32_t EWKB_Z = 0x80000000U;
        constexpr std::uint32_t EWKB_M = 0x40000000U;
        constexpr std::uint32_t EWKB_SRID = 0x20000000U;
        const auto numeric_type = raw_type & ~(EWKB_Z | EWKB_M | EWKB_SRID);
        const auto iso_dimensions = numeric_type / 1000U;
        const auto base = numeric_type % 1000U;
        if (iso_dimensions > 3 ||
            (!(base >= 1 && base <= 12) && !(base >= 15 && base <= 17) && base != 21)) {
            Fail("Unsupported or invalid WKB geometry type");
        }

        // Flags use bit 0 for Z and bit 1 for M, matching ISO offsets.
        const unsigned ewkb_dimensions = ((raw_type & EWKB_Z) ? 1U : 0U) | ((raw_type & EWKB_M) ? 2U : 0U);
        if (iso_dimensions != 0 && ewkb_dimensions != 0 && iso_dimensions != ewkb_dimensions) {
            Fail("Conflicting ISO WKB and EWKB dimensionality");
        }
        const unsigned dimension_flags = iso_dimensions != 0 ? iso_dimensions : ewkb_dimensions;
        const unsigned dimensions = 2 + ((dimension_flags & 1U) ? 1U : 0U) +
                                    ((dimension_flags & 2U) ? 1U : 0U);
        return {base, dimensions, dimension_flags, (raw_type & EWKB_SRID) != 0};
    }

    std::uint32_t TargetSrid() const {
        switch (to) {
        case Crs::Wgs84:
            return 4326;
        case Crs::Gcj02:
            return 990001;
        case Crs::Bd09:
            return 990002;
        }
        Fail("Unsupported coordinate reference system");
    }

    template <bool Little, TransformKind Kind>
    static void TransformCoordinatesLoop(char *ptr, std::size_t count, std::size_t stride) {
        char *const end = ptr + count * stride;
        char *const pair_end = ptr + (count & ~std::size_t{1}) * stride;
        const std::size_t pair_stride = stride * 2;
        for (char *p0 = ptr; p0 < pair_end; p0 += pair_stride) {
            char *const p1 = p0 + stride;
            double x0 = LoadDouble<Little>(p0);
            double y0 = LoadDouble<Little>(p0 + 8);
            double x1 = LoadDouble<Little>(p1);
            double y1 = LoadDouble<Little>(p1 + 8);
            const bool in0 = InChina(y0, x0);
            const bool in1 = InChina(y1, x1);
            if (in0 && in1) {
                ApplyInsidePair<Kind>(x0, y0, x1, y1);
                StoreDouble<Little>(p0, x0);
                StoreDouble<Little>(p0 + 8, y0);
                StoreDouble<Little>(p1, x1);
                StoreDouble<Little>(p1 + 8, y1);
            } else {
                if (in0) {
                    ApplyInside<Kind>(x0, y0);
                    StoreDouble<Little>(p0, x0);
                    StoreDouble<Little>(p0 + 8, y0);
                }
                if (in1) {
                    ApplyInside<Kind>(x1, y1);
                    StoreDouble<Little>(p1, x1);
                    StoreDouble<Little>(p1 + 8, y1);
                }
            }
        }
        if (pair_end < end) {
            double x0 = LoadDouble<Little>(pair_end);
            double y0 = LoadDouble<Little>(pair_end + 8);
            if (InChina(y0, x0)) {
                ApplyInside<Kind>(x0, y0);
                StoreDouble<Little>(pair_end, x0);
                StoreDouble<Little>(pair_end + 8, y0);
            }
        }
    }

    template <bool Little>
    static void DispatchCoordinates(char *ptr, std::size_t count, std::size_t stride, TransformKind k) {
        switch (k) {
        case TransformKind::Wgs2Gcj: TransformCoordinatesLoop<Little, TransformKind::Wgs2Gcj>(ptr, count, stride); return;
        case TransformKind::Gcj2Wgs: TransformCoordinatesLoop<Little, TransformKind::Gcj2Wgs>(ptr, count, stride); return;
        case TransformKind::Gcj2Bd: TransformCoordinatesLoop<Little, TransformKind::Gcj2Bd>(ptr, count, stride); return;
        case TransformKind::Bd2Gcj: TransformCoordinatesLoop<Little, TransformKind::Bd2Gcj>(ptr, count, stride); return;
        case TransformKind::Wgs2Bd: TransformCoordinatesLoop<Little, TransformKind::Wgs2Bd>(ptr, count, stride); return;
        case TransformKind::Bd2Wgs: TransformCoordinatesLoop<Little, TransformKind::Bd2Wgs>(ptr, count, stride); return;
        }
    }

    void Coordinates(unsigned dimensions, bool little, std::size_t count) {
        const std::size_t stride = dimensions * 8;
        if (count > (size - position) / stride) {
            Fail("WKB coordinate count exceeds the available payload");
        }
        char *const start = output + position;
        position += count * stride;
        if (from == to || count == 0) {
            return;
        }
        if (count == 1) {
            double x = little ? LoadDouble<true>(start) : LoadDouble<false>(start);
            double y = little ? LoadDouble<true>(start + 8) : LoadDouble<false>(start + 8);
            if (InChina(y, x)) {
                ApplyInsideKind(x, y, kind);
                if (little) {
                    StoreDouble<true>(start, x);
                    StoreDouble<true>(start + 8, y);
                } else {
                    StoreDouble<false>(start, x);
                    StoreDouble<false>(start + 8, y);
                }
            }
            return;
        }
        if (little) DispatchCoordinates<true>(start, count, stride, kind);
        else DispatchCoordinates<false>(start, count, stride, kind);
    }

    bool ByteOrder() {
        const auto byte_order = ReadByte();
        if (byte_order > 1) {
            Fail("Invalid WKB byte-order marker");
        }
        return byte_order == 1;
    }

    void NurbsCurve(unsigned dimensions, bool little) {
        ReadUInt32(little); // Degree
        const auto count = ReadUInt32(little);
        if (count > (size - position) / (dimensions * 8 + 2)) {
            Fail("WKB control point count exceeds the available payload");
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            Coordinates(dimensions, ByteOrder(), 1);
            if (ReadByte()) { // Optional weight
                Require(8);
                position += 8;
            }
        }
        const auto knots = ReadUInt32(little);
        if (knots > (size - position) / 8) Fail("WKB knot count exceeds the available payload");
        position += static_cast<std::size_t>(knots) * 8;
    }

    static bool ValidMember(std::uint32_t parent, std::uint32_t child) {
        switch (parent) {
        case 4: case 5: case 6: return child == parent - 3;
        case 9: return child == 2 || child == 8 || child == 21; // CompoundCurve
        case 10: case 11: return child == 2 || child == 8 || child == 9 || child == 21;
        case 12: return child == 3 || child == 10; // MultiSurface
        case 15: return child == 3; // PolyhedralSurface
        case 16: return child == 17; // TIN
        default: return true; // Root or GeometryCollection
        }
    }

    void Geometry(unsigned depth, std::uint32_t parent, unsigned expected_dimension_flags) {
        if (depth > 128) {
            Fail("WKB nesting depth exceeds 128 geometries");
        }
        const bool little_endian = ByteOrder();
        const auto type = DecodeType(ReadUInt32(little_endian));
        if (!ValidMember(parent, type.base)) {
            Fail("Invalid WKB multi-geometry member type");
        }
        if (parent != 0 && parent != 7 && type.dimension_flags != expected_dimension_flags) {
            Fail("Inconsistent WKB multi-geometry member dimensionality");
        }
        if (type.has_srid) {
            const auto srid_position = position;
            ReadUInt32(little_endian);
            WriteUInt32(srid_position, TargetSrid(), little_endian);
        }

        switch (type.base) {
        case 1: // Point
            Coordinates(type.dimensions, little_endian, 1);
            return;
        case 21: // NURBSCurve
            NurbsCurve(type.dimensions, little_endian);
            return;
        case 2: // LineString
        case 8: // CircularString
            Coordinates(type.dimensions, little_endian, ReadUInt32(little_endian));
            return;
        case 3: // Polygon
        case 17: { // Triangle
            const auto ring_count = ReadUInt32(little_endian);
            if (ring_count > (size - position) / 4) {
                Fail("WKB ring count exceeds the available payload");
            }
            for (std::uint32_t i = 0; i < ring_count; ++i) {
                Coordinates(type.dimensions, little_endian, ReadUInt32(little_endian));
            }
            return;
        }
        default: { // Collections of nested geometries
            const auto member_count = ReadUInt32(little_endian);
            if (member_count > (size - position) / 5) {
                Fail("WKB geometry count exceeds the available payload");
            }
            for (std::uint32_t i = 0; i < member_count; ++i) {
                Geometry(depth + 1, type.base, type.dimension_flags);
            }
            return;
        }
        }
    }
};

} // namespace detail

inline std::string TransformWKB(const char *data, std::size_t size, Crs from, Crs to) {
    if (!data || size < 5) throw std::invalid_argument("Truncated WKB geometry header");
    std::string output(data, size);
    detail::WKBTransformer(output.data(), size, from, to).Run();
    return output;
}

} // namespace eviltransform
