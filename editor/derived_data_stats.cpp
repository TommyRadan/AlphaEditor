// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/derived_data_stats.hpp>

#include <array>
#include <cstdio>

#include <assets/derived_data_cache.hpp>

namespace editor
{
    derived_data_counts read_counts(const assets::derived_data_cache& cache)
    {
        return derived_data_counts{
            .hits = cache.hits(),
            .shared_hits = cache.shared_hits(),
            .misses = cache.misses(),
        };
    }

    derived_data_counts counts_since(const derived_data_counts& now, const derived_data_counts& baseline)
    {
        const auto since = [](std::size_t value, std::size_t from) { return value >= from ? value - from : value; };
        // The three counters are read one after another, not at once, so a shared hit counted between the reads
        // can show without its hit; the shared hits are held to the hits.
        derived_data_counts counts{
            .hits = since(now.hits, baseline.hits),
            .shared_hits = since(now.shared_hits, baseline.shared_hits),
            .misses = since(now.misses, baseline.misses),
        };
        if (counts.shared_hits > counts.hits)
        {
            counts.shared_hits = counts.hits;
        }
        return counts;
    }

    std::size_t local_hits(const derived_data_counts& counts)
    {
        return counts.hits >= counts.shared_hits ? counts.hits - counts.shared_hits : 0;
    }

    std::size_t lookups(const derived_data_counts& counts)
    {
        return counts.hits + counts.misses;
    }

    std::optional<double> hit_rate(const derived_data_counts& counts)
    {
        const std::size_t total = lookups(counts);
        if (total == 0)
        {
            return std::nullopt;
        }
        return static_cast<double>(counts.hits) / static_cast<double>(total);
    }

    std::string format_bytes(std::uint64_t bytes)
    {
        constexpr std::array<const char*, 3> units{"KiB", "MiB", "GiB"};
        if (bytes < 1024)
        {
            return std::to_string(bytes) + " bytes";
        }
        double value = static_cast<double>(bytes) / 1024.0;
        std::size_t unit = 0;
        while (value >= 1024.0 && unit + 1 < units.size())
        {
            value /= 1024.0;
            ++unit;
        }
        std::array<char, 32> text{};
        std::snprintf(text.data(), text.size(), "%.2f %s", value, units[unit]);
        return text.data();
    }
} // namespace editor
