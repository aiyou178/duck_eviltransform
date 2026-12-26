#include "duckdb_extension.h"
#include "coord.hpp"
#include "wkb.hpp"
#include "jenks.hpp"
#include "sql.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

DUCKDB_EXTENSION_EXTERN

namespace eviltransform {

static constexpr uint32_t DUCKDB_INLINE_STRING_LIMIT = 12;

EVILTRANSFORM_FORCE_INLINE std::string_view StringView(const duckdb_string_t &s) {
    const uint32_t len = s.value.inlined.length;
    const char *ptr = len <= DUCKDB_INLINE_STRING_LIMIT ? s.value.inlined.inlined : s.value.pointer.ptr;
    return std::string_view(ptr, len);
}

EVILTRANSFORM_FORCE_INLINE bool RowValid(const uint64_t *validity, idx_t row) {
    return !validity || (validity[row >> 6] & (uint64_t{1} << (row & 63))) != 0;
}

static bool HasAnyNull(const uint64_t *validity, idx_t count) {
    if (!validity || count == 0) return false;
    const idx_t full_words = count >> 6;
    for (idx_t i = 0; i < full_words; ++i) {
        if (validity[i] != ~uint64_t{0}) return true;
    }
    const idx_t rem = count & 63;
    if (rem != 0) {
        const uint64_t tail_mask = (uint64_t{1} << rem) - 1;
        if ((validity[full_words] & tail_mask) != tail_mask) return true;
    }
    return false;
}

EVILTRANSFORM_FORCE_INLINE bool SameDuckString(const duckdb_string_t &a, const duckdb_string_t &b) {
    if (std::memcmp(&a, &b, sizeof(duckdb_string_t)) == 0) return true;
    const uint32_t len = a.value.inlined.length;
    if (len != b.value.inlined.length) return false;
    if (len <= DUCKDB_INLINE_STRING_LIMIT) {
        return std::memcmp(a.value.inlined.inlined, b.value.inlined.inlined, len) == 0;
    }
    return a.value.pointer.ptr == b.value.pointer.ptr ||
           std::memcmp(a.value.pointer.ptr, b.value.pointer.ptr, len) == 0;
}

EVILTRANSFORM_FORCE_INLINE bool IsPoint2DLE(const duckdb_string_t &s) {
    if (s.value.pointer.length != 21) return false;
    uint32_t prefix;
    std::memcpy(&prefix, s.value.pointer.prefix, 4);
    constexpr uint32_t EXPECTED = detail::HostLittleEndian() ? 0x00000101U : 0x01010000U;
    return prefix == EXPECTED && s.value.pointer.ptr[4] == 0;
}

// Returns empty string for empty/whitespace-only inputs so the flat SQL macro
// can safely evaluate CRS predicates before checking non-NULL rows.
static std::string NormalizeCrs(std::string_view input) {
    auto first = input.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    input = input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1);
    char stack_buf[64];
    std::string heap_upper;
    std::string_view upper_view;
    if (input.size() <= sizeof(stack_buf)) {
        for (std::size_t i = 0; i < input.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(input[i]);
            stack_buf[i] = static_cast<char>(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
        }
        upper_view = std::string_view(stack_buf, input.size());
    } else {
        heap_upper.assign(input);
        for (char &ch : heap_upper) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (c >= 'a' && c <= 'z') ch = static_cast<char>(c - ('a' - 'A'));
        }
        upper_view = heap_upper;
    }
    if (upper_view == "GCJ02" || upper_view == "GCJ-02" || upper_view == "990001" || upper_view == "EPSG:990001") {
        return "GCJ02";
    }
    if (upper_view == "BD09" || upper_view == "BD-09" || upper_view == "990002" || upper_view == "EPSG:990002") {
        return "BD09";
    }
    if (upper_view == "WGS84" || upper_view == "WGS-84" || upper_view == "4326" || upper_view == "EPSG:4326") {
        return "EPSG:4326";
    }
    if (upper_view == "CGCS2000" || upper_view == "CGCS-2000" || upper_view == "4490" || upper_view == "EPSG:4490") {
        return "EPSG:4490";
    }
    bool all_digits = true;
    for (char ch : input) {
        if (ch < '0' || ch > '9') {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        std::string out;
        out.reserve(5 + input.size());
        out.append("EPSG:");
        out.append(input);
        return out;
    }
    if (upper_view.size() >= 5 && std::memcmp(upper_view.data(), "EPSG:", 5) == 0) {
        return std::string(upper_view);
    }
    return std::string(input); // PROJ strings and authority identifiers are interpreted by spatial.
}

static Crs CustomCrs(std::string_view input) {
    // The geometry macro has already normalized these.
    if (input == "EPSG:4326" || input == "WGS84") return Crs::Wgs84;
    if (input == "GCJ02") return Crs::Gcj02;
    if (input == "BD09") return Crs::Bd09;
    const auto crs = NormalizeCrs(input);
    if (crs.empty()) throw std::invalid_argument("CRS must not be empty");
    if (crs == "EPSG:4326") return Crs::Wgs84;
    if (crs == "GCJ02") return Crs::Gcj02;
    if (crs == "BD09") return Crs::Bd09;
    throw std::invalid_argument("EvilTransformWKB supports WGS84, GCJ02 and BD09; use ST_EvilTransform for other CRSs");
}

static void NormalizeFunction(duckdb_function_info info, duckdb_data_chunk input, duckdb_vector output) {
    try {
        const auto count = duckdb_data_chunk_get_size(input);
        const auto source = duckdb_data_chunk_get_vector(input, 0);
        const auto *strings = static_cast<const duckdb_string_t *>(duckdb_vector_get_data(source));
        const auto *validity = duckdb_vector_get_validity(source);
        uint64_t *out_validity = nullptr;
        bool have_cached = false;
        duckdb_string_t cached_in{};
        std::string cached_out;
        for (idx_t row = 0; row < count; row++) {
            if (!RowValid(validity, row)) {
                if (!out_validity) {
                    duckdb_vector_ensure_validity_writable(output);
                    out_validity = duckdb_vector_get_validity(output);
                }
                duckdb_validity_set_row_invalid(out_validity, row);
                continue;
            }
            if (!have_cached || !SameDuckString(strings[row], cached_in)) {
                cached_in = strings[row];
                cached_out = NormalizeCrs(StringView(cached_in));
                have_cached = true;
            }
            duckdb_vector_assign_string_element_len(output, row, cached_out.data(), cached_out.size());
        }
    } catch (const std::exception &error) { duckdb_scalar_function_set_error(info, error.what()); }
    catch (...) { duckdb_scalar_function_set_error(info, "CRS normalization failed"); }
}

static void TransformGeneralWkb(std::string_view bytes, Crs src, Crs dst, duckdb_vector output,
                                idx_t row, std::vector<char> &scratch) {
    char local[48];
    if (bytes.size() <= sizeof(local)) {
        if (!bytes.empty()) std::memcpy(local, bytes.data(), bytes.size());
        detail::WKBTransformer(local, bytes.size(), src, dst).Run();
        duckdb_vector_assign_string_element_len(output, row, local, bytes.size());
        return;
    }
    scratch.resize(bytes.size());
    std::memcpy(scratch.data(), bytes.data(), bytes.size());
    detail::WKBTransformer(scratch.data(), bytes.size(), src, dst).Run();
    duckdb_vector_assign_string_element_len(output, row, scratch.data(), bytes.size());
}

template <detail::TransformKind Kind>
static void ProcessWkbRunKind(const duckdb_string_t *blobs, duckdb_vector output,
                              idx_t start, idx_t end, Crs src, Crs dst, std::vector<char> &scratch) {
    alignas(8) char out0[21] = {1, 1, 0, 0, 0};
    alignas(8) char out1[21] = {1, 1, 0, 0, 0};
    idx_t row = start;
    while (row < end) {
        if (IsPoint2DLE(blobs[row])) {
            const char *const p0 = blobs[row].value.pointer.ptr;
            if (row + 1 < end && IsPoint2DLE(blobs[row + 1])) {
                const char *const p1 = blobs[row + 1].value.pointer.ptr;
                double x0 = detail::LoadDouble<true>(p0 + 5);
                double y0 = detail::LoadDouble<true>(p0 + 13);
                double x1 = detail::LoadDouble<true>(p1 + 5);
                double y1 = detail::LoadDouble<true>(p1 + 13);
                const bool in0 = detail::InChina(y0, x0);
                const bool in1 = detail::InChina(y1, x1);
                if (in0 && in1) {
                    detail::ApplyInsidePair<Kind>(x0, y0, x1, y1);
                    detail::StoreDouble<true>(out0 + 5, x0);
                    detail::StoreDouble<true>(out0 + 13, y0);
                    detail::StoreDouble<true>(out1 + 5, x1);
                    detail::StoreDouble<true>(out1 + 13, y1);
                    duckdb_vector_assign_string_element_len(output, row, out0, 21);
                    duckdb_vector_assign_string_element_len(output, row + 1, out1, 21);
                } else {
                    if (in0) {
                        detail::ApplyInside<Kind>(x0, y0);
                        detail::StoreDouble<true>(out0 + 5, x0);
                        detail::StoreDouble<true>(out0 + 13, y0);
                        duckdb_vector_assign_string_element_len(output, row, out0, 21);
                    } else {
                        duckdb_vector_assign_string_element_len(output, row, p0, 21);
                    }
                    if (in1) {
                        detail::ApplyInside<Kind>(x1, y1);
                        detail::StoreDouble<true>(out1 + 5, x1);
                        detail::StoreDouble<true>(out1 + 13, y1);
                        duckdb_vector_assign_string_element_len(output, row + 1, out1, 21);
                    } else {
                        duckdb_vector_assign_string_element_len(output, row + 1, p1, 21);
                    }
                }
                row += 2;
                continue;
            }
            double x0 = detail::LoadDouble<true>(p0 + 5);
            double y0 = detail::LoadDouble<true>(p0 + 13);
            if (detail::InChina(y0, x0)) {
                detail::ApplyInside<Kind>(x0, y0);
                detail::StoreDouble<true>(out0 + 5, x0);
                detail::StoreDouble<true>(out0 + 13, y0);
                duckdb_vector_assign_string_element_len(output, row, out0, 21);
            } else {
                duckdb_vector_assign_string_element_len(output, row, p0, 21);
            }
            ++row;
            continue;
        }
        TransformGeneralWkb(StringView(blobs[row]), src, dst, output, row, scratch);
        ++row;
    }
}

static void ProcessWkbRun(const duckdb_string_t *blobs, duckdb_vector output,
                          idx_t start, idx_t end, Crs src, Crs dst, std::vector<char> &scratch) {
    if (src == dst) {
        for (idx_t row = start; row < end; ++row) {
            if (IsPoint2DLE(blobs[row])) {
                duckdb_vector_assign_string_element_len(output, row, blobs[row].value.pointer.ptr, 21);
            } else {
                TransformGeneralWkb(StringView(blobs[row]), src, dst, output, row, scratch);
            }
        }
        return;
    }
    switch (detail::MakeTransformKind(src, dst)) {
    case detail::TransformKind::Wgs2Gcj:
        ProcessWkbRunKind<detail::TransformKind::Wgs2Gcj>(blobs, output, start, end, src, dst, scratch);
        return;
    case detail::TransformKind::Gcj2Wgs:
        ProcessWkbRunKind<detail::TransformKind::Gcj2Wgs>(blobs, output, start, end, src, dst, scratch);
        return;
    case detail::TransformKind::Gcj2Bd:
        ProcessWkbRunKind<detail::TransformKind::Gcj2Bd>(blobs, output, start, end, src, dst, scratch);
        return;
    case detail::TransformKind::Bd2Gcj:
        ProcessWkbRunKind<detail::TransformKind::Bd2Gcj>(blobs, output, start, end, src, dst, scratch);
        return;
    case detail::TransformKind::Wgs2Bd:
        ProcessWkbRunKind<detail::TransformKind::Wgs2Bd>(blobs, output, start, end, src, dst, scratch);
        return;
    case detail::TransformKind::Bd2Wgs:
        ProcessWkbRunKind<detail::TransformKind::Bd2Wgs>(blobs, output, start, end, src, dst, scratch);
        return;
    }
}

static void WkbFunction(duckdb_function_info info, duckdb_data_chunk input, duckdb_vector output) {
    try {
        const auto count = duckdb_data_chunk_get_size(input);
        if (count == 0) return;
        const auto blob = duckdb_data_chunk_get_vector(input, 0);
        const auto from = duckdb_data_chunk_get_vector(input, 1);
        const auto to = duckdb_data_chunk_get_vector(input, 2);
        const auto *blobs = static_cast<const duckdb_string_t *>(duckdb_vector_get_data(blob));
        const auto *froms = static_cast<const duckdb_string_t *>(duckdb_vector_get_data(from));
        const auto *tos = static_cast<const duckdb_string_t *>(duckdb_vector_get_data(to));
        const auto *blob_v = duckdb_vector_get_validity(blob);
        const auto *from_v = duckdb_vector_get_validity(from);
        const auto *to_v = duckdb_vector_get_validity(to);

        std::vector<char> scratch;
        if (!HasAnyNull(blob_v, count) && !HasAnyNull(from_v, count) && !HasAnyNull(to_v, count)) {
            idx_t row = 0;
            while (row < count) {
                const auto &from_ref = froms[row];
                const auto &to_ref = tos[row];
                const Crs src = CustomCrs(StringView(from_ref));
                const Crs dst = CustomCrs(StringView(to_ref));
                idx_t run_end = row + 1;
                while (run_end < count &&
                       SameDuckString(froms[run_end], from_ref) &&
                       SameDuckString(tos[run_end], to_ref)) {
                    ++run_end;
                }
                ProcessWkbRun(blobs, output, row, run_end, src, dst, scratch);
                row = run_end;
            }
            return;
        }

        uint64_t *out_validity = nullptr;
        bool have_cached = false;
        duckdb_string_t cached_from{};
        duckdb_string_t cached_to{};
        Crs cached_src = Crs::Wgs84;
        Crs cached_dst = Crs::Wgs84;
        idx_t row = 0;
        while (row < count) {
            if (!RowValid(blob_v, row) || !RowValid(from_v, row) || !RowValid(to_v, row)) {
                if (!out_validity) {
                    duckdb_vector_ensure_validity_writable(output);
                    out_validity = duckdb_vector_get_validity(output);
                }
                duckdb_validity_set_row_invalid(out_validity, row);
                ++row;
                continue;
            }
            if (!have_cached || !SameDuckString(froms[row], cached_from) || !SameDuckString(tos[row], cached_to)) {
                cached_from = froms[row];
                cached_to = tos[row];
                cached_src = CustomCrs(StringView(cached_from));
                cached_dst = CustomCrs(StringView(cached_to));
                have_cached = true;
            }
            idx_t run_end = row + 1;
            while (run_end < count &&
                   RowValid(blob_v, run_end) && RowValid(from_v, run_end) && RowValid(to_v, run_end) &&
                   SameDuckString(froms[run_end], cached_from) &&
                   SameDuckString(tos[run_end], cached_to)) {
                ++run_end;
            }
            ProcessWkbRun(blobs, output, row, run_end, cached_src, cached_dst, scratch);
            row = run_end;
        }
    } catch (const std::exception &error) { duckdb_scalar_function_set_error(info, error.what()); }
    catch (...) { duckdb_scalar_function_set_error(info, "WKB coordinate transformation failed"); }
}

static bool RegisterFunction(duckdb_connection connection, const char *name,
                             duckdb_scalar_function_t callback, bool wkb) {
    auto function = duckdb_create_scalar_function();
    duckdb_scalar_function_set_name(function, name);
    auto varchar_type = duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR);
    auto blob_type = duckdb_create_logical_type(DUCKDB_TYPE_BLOB);
    duckdb_scalar_function_add_parameter(function, wkb ? blob_type : varchar_type);
    if (wkb) {
        duckdb_scalar_function_add_parameter(function, varchar_type);
        duckdb_scalar_function_add_parameter(function, varchar_type);
    }
    duckdb_scalar_function_set_return_type(function, wkb ? blob_type : varchar_type);
    duckdb_scalar_function_set_function(function, callback);
    const auto status = duckdb_register_scalar_function(connection, function);
    duckdb_destroy_scalar_function(&function);
    duckdb_destroy_logical_type(&varchar_type);
    duckdb_destroy_logical_type(&blob_type);
    return status == DuckDBSuccess;
}

static void Query(duckdb_connection connection, const char *sql) {
    duckdb_result result;
    if (duckdb_query(connection, sql, &result) == DuckDBError) {
        const std::string message = duckdb_result_error(&result);
        duckdb_destroy_result(&result);
        throw std::runtime_error(message);
    }
    duckdb_destroy_result(&result);
}

} // namespace eviltransform

DUCKDB_EXTENSION_ENTRYPOINT(duckdb_connection connection, duckdb_extension_info info, struct duckdb_extension_access *access) {
    try {
        // Check dependencies before registering anything, so a failed load can be retried.
        eviltransform::Query(connection, "SELECT ST_AsWKB(ST_Point(0, 0)), ST_Transform(ST_Point(0, 0), 'EPSG:4326', 'EPSG:4326', always_xy := true)");
        if (!eviltransform::RegisterFunction(connection, "__eviltransform_crs", eviltransform::NormalizeFunction, false) ||
            !eviltransform::RegisterFunction(connection, "EvilTransformWKB", eviltransform::WkbFunction, true) ||
            !eviltransform::RegisterJenks(connection)) {
            throw std::runtime_error("Failed to register eviltransform functions");
        }
        eviltransform::Query(connection, EVILTRANSFORM_SQL);
        return true;
    } catch (const std::exception &error) {
        const std::string message = std::string("eviltransform initialization failed; run INSTALL spatial; LOAD spatial first. ") + error.what();
        access->set_error(info, message.c_str());
        return false;
    } catch (...) {
        access->set_error(info, "eviltransform initialization failed");
        return false;
    }
}
