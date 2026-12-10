// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file derived_data_stats.hpp
 * @brief The Derived Data panel's model: the derived data cache's counters
 *        (assets/derived_data_cache.hpp) as the panel shows them, counted
 *        from a baseline the panel's Reset takes, and the rates and sizes
 *        it prints.
 *
 * The cache counts its gets from its construction, the engine's start;
 * the panel shows them since the last Reset by subtracting the counts it
 * read then. Device-free and ImGui-free, so the unit tests check it with
 * no engine; the Derived Data panel (@c derived_data_panel.cpp) draws it.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace assets
{
    class derived_data_cache;
} // namespace assets

namespace editor
{
    /** @brief The gets a derived data cache answered and missed. */
    struct derived_data_counts
    {
        /** @brief Gets answered from either store. */
        std::size_t hits{0};
        /** @brief Of those, the gets answered from the shared store. */
        std::size_t shared_hits{0};
        /** @brief Gets neither store could answer. */
        std::size_t misses{0};

        bool operator==(const derived_data_counts&) const = default;
    };

    /** @brief The counts @p cache holds now. */
    derived_data_counts read_counts(const assets::derived_data_cache& cache);

    /**
     * @brief @p now counted from @p baseline, an earlier reading of the same
     *        cache; a count below its baseline (a reading of another cache)
     *        counts from zero.
     */
    derived_data_counts counts_since(const derived_data_counts& now, const derived_data_counts& baseline);

    /** @brief The gets answered from the local store. */
    std::size_t local_hits(const derived_data_counts& counts);

    /** @brief Every get, hit or missed. */
    std::size_t lookups(const derived_data_counts& counts);

    /** @brief The share of the gets that hit, from 0 to 1; none before the first get. */
    std::optional<double> hit_rate(const derived_data_counts& counts);

    /** @brief @p bytes for a reader: bytes, KiB, MiB or GiB, the larger units with two decimals. */
    std::string format_bytes(std::uint64_t bytes);
} // namespace editor
