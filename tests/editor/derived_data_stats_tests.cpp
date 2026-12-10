// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <assets/derived_data_cache.hpp>
#include <editor/derived_data_stats.hpp>

#include <tests/support/test_support.hpp>

TEST_CASE("derived data counts: counted from a baseline")
{
    const editor::derived_data_counts baseline{.hits = 4, .shared_hits = 1, .misses = 2};
    const editor::derived_data_counts now{.hits = 10, .shared_hits = 3, .misses = 7};
    CHECK(editor::counts_since(now, baseline) == editor::derived_data_counts{.hits = 6, .shared_hits = 2, .misses = 5});
    CHECK(editor::counts_since(now, editor::derived_data_counts{}) == now);
    CHECK(editor::counts_since(now, now) == editor::derived_data_counts{});

    // A baseline above the reading, another cache's, counts from zero.
    const editor::derived_data_counts other{.hits = 2, .shared_hits = 0, .misses = 1};
    CHECK(editor::counts_since(other, now) == other);

    // A shared hit read before its hit is held to the hits.
    CHECK(editor::counts_since(editor::derived_data_counts{.hits = 5, .shared_hits = 6, .misses = 0},
                               editor::derived_data_counts{})
              .shared_hits == 5);
}

TEST_CASE("derived data counts: local hits, lookups and the hit rate")
{
    const editor::derived_data_counts counts{.hits = 3, .shared_hits = 1, .misses = 1};
    CHECK(editor::local_hits(counts) == 2);
    CHECK(editor::lookups(counts) == 4);
    REQUIRE(editor::hit_rate(counts).has_value());
    CHECK(*editor::hit_rate(counts) == doctest::Approx(0.75));

    CHECK_FALSE(editor::hit_rate(editor::derived_data_counts{}).has_value());
    CHECK(*editor::hit_rate(editor::derived_data_counts{.hits = 0, .shared_hits = 0, .misses = 2}) == 0.0);
}

TEST_CASE("derived data counts: read from a cache")
{
    const tests::temporary_directory root;
    assets::derived_data_cache cache{root.path() / "local"};

    CHECK(editor::read_counts(cache) == editor::derived_data_counts{});
    const std::vector<std::byte> payload{std::byte{1}, std::byte{2}, std::byte{3}};
    const std::string key(64, 'a');
    CHECK_FALSE(cache.get(key).has_value());
    REQUIRE(cache.put(key, payload));
    CHECK(cache.get(key).has_value());
    CHECK(cache.get(key).has_value());

    const editor::derived_data_counts counts = editor::read_counts(cache);
    CHECK(counts == editor::derived_data_counts{.hits = 2, .shared_hits = 0, .misses = 1});
    CHECK(editor::local_hits(counts) == 2);
    CHECK(cache.local_size() > 0);
}

TEST_CASE("derived data counts: sizes for a reader")
{
    CHECK(editor::format_bytes(0) == "0 bytes");
    CHECK(editor::format_bytes(1023) == "1023 bytes");
    CHECK(editor::format_bytes(1024) == "1.00 KiB");
    CHECK(editor::format_bytes(1536) == "1.50 KiB");
    CHECK(editor::format_bytes(5ull << 20) == "5.00 MiB");
    CHECK(editor::format_bytes(10ull << 30) == "10.00 GiB");
    CHECK(editor::format_bytes(3ull << 40) == "3072.00 GiB");
}
