#include "jenks.hpp"
#include "jenks_core.hpp"

#include "duckdb_extension.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

DUCKDB_EXTENSION_EXTERN

namespace eviltransform {
namespace {

using jenks::Breaks;
using jenks::Counts;

EVILTRANSFORM_FORCE_INLINE bool Valid(const uint64_t *mask, idx_t row) {
    return !mask || (mask[row >> 6] & (uint64_t{1} << (row & 63))) != 0;
}

bool HasAnyNull(const uint64_t *mask, idx_t count) {
    if (!mask || count == 0) return false;
    const idx_t full_words = count >> 6;
    for (idx_t i = 0; i < full_words; ++i) {
        if (mask[i] != ~uint64_t{0}) return true;
    }
    const idx_t rem = count & 63;
    if (rem != 0) {
        const uint64_t tail_mask = (uint64_t{1} << rem) - 1;
        if ((mask[full_words] & tail_mask) != tail_mask) return true;
    }
    return false;
}

void WriteList(duckdb_vector output, idx_t row, const std::vector<double> &values) {
    auto entries = static_cast<duckdb_list_entry *>(duckdb_vector_get_data(output));
    const idx_t offset = duckdb_list_vector_get_size(output);
    entries[row].offset = offset;
    entries[row].length = 0;
    if (values.empty()) {
        duckdb_vector_ensure_validity_writable(output);
        duckdb_validity_set_row_invalid(duckdb_vector_get_validity(output), row);
        return;
    }
    if (values.size() > std::numeric_limits<idx_t>::max() - offset) {
        throw std::overflow_error("Jenks result list is too large");
    }
    const idx_t size = offset + static_cast<idx_t>(values.size());
    if (duckdb_list_vector_reserve(output, size) != DuckDBSuccess) {
        throw std::runtime_error("could not reserve Jenks result list");
    }
    const auto child = duckdb_list_vector_get_child(output);
    auto data = static_cast<double *>(duckdb_vector_get_data(child));
    std::copy(values.begin(), values.end(), data + offset);
    // Child vectors may be reused; explicitly mark newly appended values valid.
    duckdb_vector_ensure_validity_writable(child);
    auto validity = duckdb_vector_get_validity(child);
    for (idx_t i = offset; i < size; ++i) {
        duckdb_validity_set_row_valid(validity, i);
    }
    if (duckdb_list_vector_set_size(output, size) != DuckDBSuccess) {
        throw std::runtime_error("could not resize Jenks result list");
    }
    entries[row].length = values.size();
    duckdb_vector_ensure_validity_writable(output);
    duckdb_validity_set_row_valid(duckdb_vector_get_validity(output), row);
}

void Scalar(duckdb_function_info info, duckdb_data_chunk input, duckdb_vector output) noexcept {
    try {
        const auto lists = duckdb_data_chunk_get_vector(input, 0);
        const auto classes = duckdb_data_chunk_get_vector(input, 1);
        const bool has_invert = duckdb_data_chunk_get_column_count(input) == 3;
        const auto inverted = has_invert ? duckdb_data_chunk_get_vector(input, 2) : nullptr;
        auto list_validity = duckdb_vector_get_validity(lists);
        auto class_validity = duckdb_vector_get_validity(classes);
        auto invert_validity = has_invert ? duckdb_vector_get_validity(inverted) : nullptr;
        auto entries = static_cast<const duckdb_list_entry *>(duckdb_vector_get_data(lists));
        auto k = static_cast<const int32_t *>(duckdb_vector_get_data(classes));
        auto invert = has_invert ? static_cast<const bool *>(duckdb_vector_get_data(inverted)) : nullptr;
        const auto child = duckdb_list_vector_get_child(lists);
        auto child_validity = duckdb_vector_get_validity(child);
        auto data = static_cast<const double *>(duckdb_vector_get_data(child));
        const idx_t rows = duckdb_data_chunk_get_size(input);
        for (idx_t row = 0; row < rows; ++row) {
            if (!Valid(list_validity, row) || !Valid(class_validity, row) ||
                (has_invert && !Valid(invert_validity, row))) {
                WriteList(output, row, {});
                continue;
            }
            if (k[row] < 1) {
                throw std::invalid_argument("Jenks breaks must be greater than or equal to 1");
            }
            const auto &entry = entries[row];
            const bool lower = has_invert && invert[row];
            if (entry.length <= jenks::DIRECT_SORT_THRESHOLD) {
                std::vector<uint64_t> keys;
                const idx_t end = entry.offset + entry.length;
                if (!child_validity) {
                    keys.resize(static_cast<size_t>(entry.length));
                    uint64_t *dst = keys.data();
                    for (idx_t i = 0; i < entry.length; ++i) {
                        dst[i] = jenks::Key(data[entry.offset + i]);
                    }
                } else {
                    keys.reserve(static_cast<size_t>(entry.length));
                    for (idx_t i = entry.offset; i < end; ++i) {
                        if (Valid(child_validity, i)) keys.push_back(jenks::Key(data[i]));
                    }
                }
                WriteList(output, row, Breaks(jenks::SortedKeys(keys), k[row], lower));
            } else {
                Counts counts(static_cast<size_t>(std::min<idx_t>(entry.length, 4096)));
                const idx_t end = entry.offset + entry.length;
                if (!child_validity) {
                    for (idx_t i = entry.offset; i < end; ++i) {
                        if (!counts.AddNoGrow(data[i])) counts.Add(data[i]);
                    }
                } else {
                    for (idx_t i = entry.offset; i < end; ++i) {
                        if (Valid(child_validity, i) && !counts.AddNoGrow(data[i])) counts.Add(data[i]);
                    }
                }
                WriteList(output, row, Breaks(counts.Sorted(), k[row], lower));
            }
        }
    } catch (const std::exception &error) {
        duckdb_scalar_function_set_error(info, error.what());
    } catch (...) {
        duckdb_scalar_function_set_error(info, "unknown error computing Jenks breaks");
    }
}

struct AggregateState {
    std::shared_ptr<Counts> counts;
    int32_t classes = 0;
    bool invert = false;
    bool configured = false;
    bool null_parameters = false;

    Counts &MutableCounts() {
        if (!counts) {
            counts = std::make_shared<Counts>();
        } else if (counts.use_count() > 1) {
            counts = std::make_shared<Counts>(*counts);
        }
        return *counts;
    }

    void Configure(int32_t requested_classes, bool requested_invert) {
        if (requested_classes < 1) {
            throw std::invalid_argument("Jenks breaks must be greater than or equal to 1");
        }
        if (configured && (classes != requested_classes || invert != requested_invert)) {
            throw std::invalid_argument("ST_JenksBinsAgg requires identical breaks and invert parameters within each group");
        }
        classes = requested_classes;
        invert = requested_invert;
        configured = true;
    }
};

struct AggregateSlot {
    AggregateState *state;
};

AggregateState &GetState(duckdb_aggregate_state slot) {
    auto state = reinterpret_cast<AggregateSlot *>(slot)->state;
    if (!state) {
        throw std::runtime_error("could not initialize Jenks aggregate state");
    }
    return *state;
}

idx_t StateSize(duckdb_function_info) noexcept {
    return sizeof(AggregateSlot);
}

void Initialize(duckdb_function_info info, duckdb_aggregate_state slot) noexcept {
    auto state = reinterpret_cast<AggregateSlot *>(slot);
    state->state = nullptr;
    try {
        state->state = new AggregateState();
    } catch (const std::exception &error) {
        duckdb_aggregate_function_set_error(info, error.what());
    } catch (...) {
        duckdb_aggregate_function_set_error(info, "could not initialize Jenks aggregate state");
    }
}

void Destroy(duckdb_aggregate_state *states, idx_t count) noexcept {
    for (idx_t i = 0; i < count; ++i) {
        auto slot = reinterpret_cast<AggregateSlot *>(states[i]);
        delete slot->state;
        slot->state = nullptr;
    }
}

void Update(duckdb_function_info info, duckdb_data_chunk input, duckdb_aggregate_state *states) noexcept {
    try {
        const auto values = duckdb_data_chunk_get_vector(input, 0);
        const auto classes = duckdb_data_chunk_get_vector(input, 1);
        const bool has_invert = duckdb_data_chunk_get_column_count(input) == 3;
        const auto inverted = has_invert ? duckdb_data_chunk_get_vector(input, 2) : nullptr;
        auto value_validity = duckdb_vector_get_validity(values);
        auto class_validity = duckdb_vector_get_validity(classes);
        auto invert_validity = has_invert ? duckdb_vector_get_validity(inverted) : nullptr;
        auto value = static_cast<const double *>(duckdb_vector_get_data(values));
        auto k = static_cast<const int32_t *>(duckdb_vector_get_data(classes));
        auto invert = has_invert ? static_cast<const bool *>(duckdb_vector_get_data(inverted)) : nullptr;
        const idx_t rows = duckdb_data_chunk_get_size(input);
        if (rows == 0) return;
        // Fast path for ungrouped aggregates and uniform-group chunks with valid parameters.
        if (!HasAnyNull(class_validity, rows) && (!has_invert || !HasAnyNull(invert_validity, rows))) {
            const auto first_slot = states[0];
            const int32_t k0 = k[0];
            const bool inv0 = has_invert && invert[0];
            bool uniform = true;
            for (idx_t row = 1; row < rows; ++row) {
                if (states[row] != first_slot || k[row] != k0 || (has_invert && invert[row] != inv0)) {
                    uniform = false;
                    break;
                }
            }
            if (uniform) {
                auto &state = GetState(first_slot);
                state.Configure(k0, inv0);
                if (!HasAnyNull(value_validity, rows)) {
                    auto &counts = state.MutableCounts();
                    for (idx_t row = 0; row < rows; ++row) {
                        if (!counts.AddNoGrow(value[row])) counts.Add(value[row]);
                    }
                } else {
                    Counts *counts = nullptr;
                    for (idx_t row = 0; row < rows; ++row) {
                        if (Valid(value_validity, row)) {
                            if (!counts) counts = &state.MutableCounts();
                            if (!counts->AddNoGrow(value[row])) counts->Add(value[row]);
                        }
                    }
                }
                return;
            }
        }
        for (idx_t row = 0; row < rows; ++row) {
            auto &state = GetState(states[row]);
            // A NULL parameter poisons this group's final result. Non-NULL
            // parameters are still checked on every row, including NULL values.
            if (!Valid(class_validity, row) || (has_invert && !Valid(invert_validity, row))) {
                state.null_parameters = true;
                continue;
            }
            state.Configure(k[row], has_invert && invert[row]);
            if (Valid(value_validity, row)) {
                auto &counts = state.MutableCounts();
                if (!counts.AddNoGrow(value[row])) counts.Add(value[row]);
            }
        }
    } catch (const std::exception &error) {
        duckdb_aggregate_function_set_error(info, error.what());
    } catch (...) {
        duckdb_aggregate_function_set_error(info, "unknown error updating Jenks aggregate");
    }
}

void Combine(duckdb_function_info info, duckdb_aggregate_state *source, duckdb_aggregate_state *target,
             idx_t count) noexcept {
    try {
        for (idx_t i = 0; i < count; ++i) {
            auto &from = GetState(source[i]);
            auto &to = GetState(target[i]);
            if (&from == &to) {
                continue;
            }
            if (from.configured) {
                to.Configure(from.classes, from.invert);
            }
            to.null_parameters = to.null_parameters || from.null_parameters;
            if (from.counts && !from.counts->Empty()) {
                if (!to.counts || to.counts->Empty()) {
                    to.counts = from.counts;
                } else {
                    to.MutableCounts().Merge(*from.counts);
                }
            }
        }
    } catch (const std::exception &error) {
        duckdb_aggregate_function_set_error(info, error.what());
    } catch (...) {
        duckdb_aggregate_function_set_error(info, "unknown error combining Jenks aggregates");
    }
}

void Finalize(duckdb_function_info info, duckdb_aggregate_state *source, duckdb_vector output,
              idx_t count, idx_t offset) noexcept {
    try {
        for (idx_t i = 0; i < count; ++i) {
            const auto &state = GetState(source[i]);
            WriteList(output, offset + i,
                      !state.configured || state.null_parameters || !state.counts || state.counts->Empty()
                          ? std::vector<double>()
                          : Breaks(state.counts->Sorted(), state.classes, state.invert));
        }
    } catch (const std::exception &error) {
        duckdb_aggregate_function_set_error(info, error.what());
    } catch (...) {
        duckdb_aggregate_function_set_error(info, "unknown error finalizing Jenks aggregate");
    }
}

struct LogicalType {
    duckdb_logical_type value;
    explicit LogicalType(duckdb_type type) : value(duckdb_create_logical_type(type)) {
    }
    explicit LogicalType(duckdb_logical_type type) : value(type) {
    }
    ~LogicalType() {
        duckdb_destroy_logical_type(&value);
    }
};

bool RegisterScalar(duckdb_connection connection, duckdb_logical_type list, duckdb_logical_type integer,
                    duckdb_logical_type boolean) {
    auto functions = duckdb_create_scalar_function_set("ST_JenksBins");
    bool success = true;
    for (int arguments = 2; arguments <= 3; ++arguments) {
        auto function = duckdb_create_scalar_function();
        duckdb_scalar_function_set_name(function, "ST_JenksBins");
        duckdb_scalar_function_add_parameter(function, list);
        duckdb_scalar_function_add_parameter(function, integer);
        if (arguments == 3) {
            duckdb_scalar_function_add_parameter(function, boolean);
        }
        duckdb_scalar_function_set_return_type(function, list);
        duckdb_scalar_function_set_special_handling(function);
        duckdb_scalar_function_set_function(function, Scalar);
        success = duckdb_add_scalar_function_to_set(functions, function) == DuckDBSuccess && success;
        duckdb_destroy_scalar_function(&function);
    }
    if (success) {
        success = duckdb_register_scalar_function_set(connection, functions) == DuckDBSuccess;
    }
    duckdb_destroy_scalar_function_set(&functions);
    return success;
}

bool RegisterAggregate(duckdb_connection connection, duckdb_logical_type number, duckdb_logical_type list,
                       duckdb_logical_type integer, duckdb_logical_type boolean) {
    auto functions = duckdb_create_aggregate_function_set("ST_JenksBinsAgg");
    bool success = true;
    for (int arguments = 2; arguments <= 3; ++arguments) {
        auto function = duckdb_create_aggregate_function();
        duckdb_aggregate_function_set_name(function, "ST_JenksBinsAgg");
        duckdb_aggregate_function_add_parameter(function, number);
        duckdb_aggregate_function_add_parameter(function, integer);
        if (arguments == 3) {
            duckdb_aggregate_function_add_parameter(function, boolean);
        }
        duckdb_aggregate_function_set_return_type(function, list);
        duckdb_aggregate_function_set_special_handling(function);
        duckdb_aggregate_function_set_functions(function, StateSize, Initialize, Update, Combine, Finalize);
        duckdb_aggregate_function_set_destructor(function, Destroy);
        success = duckdb_add_aggregate_function_to_set(functions, function) == DuckDBSuccess && success;
        duckdb_destroy_aggregate_function(&function);
    }
    if (success) {
        success = duckdb_register_aggregate_function_set(connection, functions) == DuckDBSuccess;
    }
    duckdb_destroy_aggregate_function_set(&functions);
    return success;
}

} // namespace

bool RegisterJenks(duckdb_connection connection) {
    try {
        LogicalType number(DUCKDB_TYPE_DOUBLE);
        LogicalType integer(DUCKDB_TYPE_INTEGER);
        LogicalType boolean(DUCKDB_TYPE_BOOLEAN);
        LogicalType list(duckdb_create_list_type(number.value));
        return RegisterScalar(connection, list.value, integer.value, boolean.value) &&
               RegisterAggregate(connection, number.value, list.value, integer.value, boolean.value);
    } catch (...) {
        return false;
    }
}

} // namespace eviltransform
