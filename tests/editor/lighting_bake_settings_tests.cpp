// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <assets/irradiance_volume.hpp>
#include <core/math/math.hpp>
#include <core/math/trs.hpp>
#include <editor/lighting_bake_settings.hpp>

namespace
{
    constexpr float k_epsilon = 1.0e-4f;

    bool near(const core::math::vec3& a, const core::math::vec3& b)
    {
        return std::abs(a.x - b.x) < k_epsilon && std::abs(a.y - b.y) < k_epsilon && std::abs(a.z - b.z) < k_epsilon;
    }

    core::math::vec3 transform_point(const core::math::mat4& m, const core::math::vec3& p)
    {
        const core::math::vec4 r = m * core::math::vec4{p.x, p.y, p.z, 1.0f};
        return core::math::vec3{r.x, r.y, r.z};
    }

    // A node turned a quarter about y, scaled and moved: the pose a volume's box ignores the scale of.
    core::math::mat4 turned_node()
    {
        core::math::trs pose;
        pose.translation = core::math::vec3{4.0f, 1.0f, -2.0f};
        pose.rotation = core::math::quat_from_euler(core::math::vec3{0.0f, core::math::half_pi, 0.0f});
        pose.scale = core::math::vec3{3.0f, 3.0f, 3.0f};
        return core::math::to_mat4(pose);
    }
} // namespace

TEST_CASE("lighting bake settings: the options name the scene's file under the content root and carry the trace")
{
    editor::lighting_bake_settings settings;
    settings.resolution = 256;
    settings.texels_per_unit = 8.0f;
    settings.samples = 32;
    settings.bounces = 3;
    settings.seed = 7;
    settings.directory = "baked";
    const runtime::lighting_bake_options options =
        editor::make_lighting_bake_options(settings, std::filesystem::path{"content"}, "scenes/room.scene.json");
    CHECK(options.directory == "baked");
    CHECK(options.name.empty());
    CHECK(options.resolution == 256);
    CHECK(options.texels_per_unit == 8.0f);
    CHECK(options.trace.samples == 32);
    CHECK(options.trace.bounces == 3);
    CHECK(options.trace.seed == 7);
    CHECK_FALSE(options.sky.has_value());
    CHECK(options.scene_file == std::filesystem::path{"content"} / "scenes/room.scene.json");
    CHECK_FALSE(static_cast<bool>(options.progress));

    const std::vector<uint32_t> resolutions = editor::lighting_bake_resolutions();
    REQUIRE(resolutions.size() == 7);
    CHECK(resolutions.front() == 64);
    CHECK(resolutions.back() == 4096);
    for (const uint32_t side : resolutions)
    {
        CHECK((side & (side - 1)) == 0);
    }
}

TEST_CASE("lighting bake settings: a volume's box is its node's place and turn at its size, and splits back")
{
    const core::math::mat4 node = turned_node();
    const core::math::vec3 size{10.0f, 4.0f, 6.0f};
    const core::math::mat4 box = editor::volume_box_matrix(node, size);

    // The unit cube's corners are the box's, the node's scale dropped: x runs along the node's -z after the turn.
    CHECK(near(transform_point(box, core::math::vec3{0.0f, 0.0f, 0.0f}), core::math::vec3{4.0f, 1.0f, -2.0f}));
    CHECK(near(transform_point(box, core::math::vec3{0.5f, 0.0f, 0.0f}), core::math::vec3{4.0f, 1.0f, -7.0f}));
    CHECK(near(transform_point(box, core::math::vec3{0.0f, 0.5f, 0.0f}), core::math::vec3{4.0f, 3.0f, -2.0f}));

    const editor::volume_box split = editor::volume_box_from_matrix(box);
    CHECK(near(split.center, core::math::vec3{4.0f, 1.0f, -2.0f}));
    CHECK(near(split.size, size));
    const core::math::vec3 along_x =
        transform_point(core::math::to_mat4(split.rotation), core::math::vec3{1.0f, 0.0f, 0.0f});
    CHECK(near(along_x, core::math::vec3{0.0f, 0.0f, -1.0f}));

    // The gizmo drags the +x face out by 2: the box grows by 2 and its centre moves by 1 along the face's normal.
    const core::math::mat4 dragged = box * core::math::translate(core::math::vec3{0.1f, 0.0f, 0.0f}) *
                                     core::math::scale(core::math::vec3{1.2f, 1.0f, 1.0f});
    const editor::volume_box grown = editor::volume_box_from_matrix(dragged);
    CHECK(near(grown.size, core::math::vec3{12.0f, 4.0f, 6.0f}));
    CHECK(near(grown.center, core::math::vec3{4.0f, 1.0f, -3.0f}));
}

TEST_CASE("lighting bake settings: the probes stand where the engine places them, in the node's place and turn")
{
    const core::math::mat4 node = turned_node();
    const core::math::vec3 size{4.0f, 2.0f, 2.0f};
    const std::array<uint32_t, 3> counts = assets::irradiance_probe_counts(size, 1.0f);
    const std::vector<core::math::vec3> probes = editor::volume_probe_positions(node, counts, size);
    REQUIRE(probes.size() == static_cast<std::size_t>(counts[0]) * counts[1] * counts[2]);
    const core::math::mat4 box = editor::volume_box_matrix(node, core::math::vec3{1.0f, 1.0f, 1.0f});
    for (uint32_t index = 0; index < probes.size(); ++index)
    {
        const core::math::vec3 local = assets::irradiance_probe_position(counts, size, index);
        CHECK(near(probes[index], transform_point(box, local)));
    }
    // The first probe is the box's lowest corner, the last its highest.
    CHECK(near(probes.front(), transform_point(box, core::math::vec3{-2.0f, -1.0f, -1.0f})));
    CHECK(near(probes.back(), transform_point(box, core::math::vec3{2.0f, 1.0f, 1.0f})));
}
