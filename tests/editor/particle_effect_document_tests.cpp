// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

#include <assets/particle_effect.hpp>
#include <core/os/os.hpp>
#include <editor/particle_effect_document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;
    using property = assets::particle_property;

    std::string read_file(const std::filesystem::path& path)
    {
        std::ifstream in{path, std::ios::binary};
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }

    std::optional<assets::particle_effect> parse_document(const editor::particle_effect_document& document)
    {
        editor::particle_effect_diagnostic diagnostic;
        std::optional<assets::particle_effect> effect = document.parse("test.particles.json", diagnostic);
        INFO(diagnostic.message);
        CHECK(effect.has_value());
        return effect;
    }

    // An effect built through the document's edits: a parameter, a fire emitter with curves, a burst and an
    // attractor bound to a vector parameter.
    void build_fire(editor::particle_effect_document& document)
    {
        document.reset();
        REQUIRE(document.add_parameter("intensity", assets::particle_parameter_kind::number, {1.0f, 0, 0, 0}));
        REQUIRE(document.add_parameter("target", assets::particle_parameter_kind::vector, {0, 0, 2, 0}));
        const std::optional<std::size_t> fire = document.add_emitter("flames");
        REQUIRE(fire.has_value());
        CHECK(document.set_emitter_number(*fire, "rate", 250.0f));
        CHECK(document.set_emitter_value(*fire, "shape.type", "disc"));
        CHECK(document.set_emitter_number(*fire, "shape.radius", 0.4f));
        CHECK(document.set_emitter_range(*fire, "lifetime", {0.6f, 1.2f}));
        CHECK(document.set_emitter_color(*fire, {2, 1, 0.5f, 1}, {3, 1.5f, 0.5f, 1}));
        CHECK(document.add_curve_key(*fire, editor::particle_curve::color, 1.0f, {0, 0, 0, 0}) == 0u);
        CHECK(document.add_curve_key(*fire, editor::particle_curve::color, 0.0f, {1, 1, 1, 1}) == 0u);
        CHECK(document.add_curve_key(*fire, editor::particle_curve::size, 0.5f, {2, 0, 0, 0}) == 0u);
        CHECK(document.add_emitter_item(*fire, "bursts", json{{"time", 0.0}, {"count", 40}}) == 0u);
        CHECK(document.add_emitter_item(*fire, "forces.attractors", json{{"strength", 3.0}}) == 0u);
        CHECK(document.set_emitter_vec3(*fire, "forces.gravity", {0, 0, 1.5f}));
        CHECK(document.set_binding(*fire, property::rate, "intensity"));
        CHECK(document.set_binding(*fire, property::attractor_position, "target"));
        document.settle();
    }

    void check_rebuilt(const std::string& file)
    {
        const std::filesystem::path path =
            std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" / "particles" / file;
        INFO(path.string());
        std::string error;
        const std::optional<assets::particle_effect> sample =
            assets::parse_particle_effect(read_file(path), file, &error);
        REQUIRE_MESSAGE(sample.has_value(), error);

        editor::particle_effect_document document;
        editor::rebuild_particle_effect(document, *sample);
        const std::optional<assets::particle_effect> rebuilt = parse_document(document);
        REQUIRE(rebuilt.has_value());
        CHECK(*rebuilt == *sample);

        // The saved text reads back as the same effect, and as the same JSON as the document holds.
        const std::optional<assets::particle_effect> reread = assets::parse_particle_effect(document.text(), file);
        REQUIRE(reread.has_value());
        CHECK(*reread == *sample);
        CHECK(json::parse(document.text()) == document.content());

        // Undo goes back to the empty effect it started from.
        REQUIRE(document.can_undo());
        document.undo();
        CHECK(document.emitter_count() == 0);
        CHECK(document.parameter_count() == 0);
    }
} // namespace

TEST_CASE("particle effect document: an effect built through the edits reads back as the engine reads it")
{
    editor::particle_effect_document document;
    build_fire(document);
    const std::optional<assets::particle_effect> effect = parse_document(document);
    REQUIRE(effect.has_value());
    REQUIRE(effect->parameters.size() == 2);
    REQUIRE(effect->emitters.size() == 1);
    const assets::particle_emitter& fire = effect->emitters[0];
    CHECK(fire.name == "flames");
    CHECK(fire.rate == 250.0f);
    CHECK(fire.shape.type == assets::particle_shape::disc);
    CHECK(fire.shape.radius == 0.4f);
    CHECK(fire.lifetime == assets::particle_range{0.6f, 1.2f});
    CHECK(fire.color_max.y == 1.5f);
    REQUIRE(fire.color_over_life.size() == 2);
    CHECK(fire.color_over_life[0].time == 0.0f);
    CHECK(fire.color_over_life[1].value.w == 0.0f);
    REQUIRE(fire.size_over_life.size() == 1);
    CHECK(fire.size_over_life[0].value == 2.0f);
    REQUIRE(fire.bursts.size() == 1);
    CHECK(fire.bursts[0].count == 40u);
    REQUIRE(fire.attractors.size() == 1);
    CHECK(fire.attractors[0].strength == 3.0f);
    CHECK(fire.gravity.z == 1.5f);
    CHECK(fire.bindings.size() == 2);

    // A number is written as the shortest decimal that reads back as the float.
    CHECK(document.text().find("\"radius\": 0.4\n") != std::string::npos);
    CHECK(editor::stored_particle_number(0.45f) == 0.45);
}

TEST_CASE("particle effect document: values are set and removed by their path, and empty objects go with them")
{
    editor::particle_effect_document document;
    document.reset();
    const std::optional<std::size_t> emitter = document.add_emitter("sparks");
    REQUIRE(emitter.has_value());
    CHECK(document.set_emitter_number(*emitter, "forces.noise.strength", 2.0f));
    REQUIRE(document.emitter_value(*emitter, "forces.noise.strength") != nullptr);
    CHECK(document.emitter_value(*emitter, "forces.noise.scroll") == nullptr);
    CHECK(document.set_emitter_value(*emitter, "forces.noise.strength", json{}));
    CHECK(document.emitter_value(*emitter, "forces") == nullptr);

    // A path through a value that is not an object, or a missing array item, changes nothing.
    CHECK(document.set_emitter_number(*emitter, "rate", 5.0f));
    const std::size_t revision = document.revision();
    CHECK_FALSE(document.set_emitter_number(*emitter, "rate.inner", 1.0f));
    CHECK_FALSE(document.set_emitter_number(*emitter, "bursts.0.count", 1.0f));
    CHECK(document.revision() == revision);

    CHECK(document.add_emitter_item(*emitter, "bursts", json{{"count", 5}}) == 0u);
    CHECK(document.set_emitter_value(*emitter, "bursts.0.count", 7));
    CHECK(document.emitter_value(*emitter, "bursts.0.count")->get<int>() == 7);
    CHECK(document.remove_emitter_item(*emitter, "bursts", 0));
    CHECK(document.emitter_value(*emitter, "bursts") == nullptr);

    // An unknown key the editor does not write survives the edits.
    document.modify()["emitters"][0]["custom"] = "kept";
    document.settle();
    CHECK(document.set_emitter_number(*emitter, "rate", 6.0f));
    CHECK(document.emitter_value(*emitter, "custom") != nullptr);
}

TEST_CASE("particle effect document: curve keys stay in time order as they are added and moved")
{
    editor::particle_effect_document document;
    document.reset();
    const std::size_t emitter = document.add_emitter("smoke").value();
    using editor::particle_curve;
    CHECK(document.add_curve_key(emitter, particle_curve::size, 1.0f, {3, 0, 0, 0}) == 0u);
    CHECK(document.add_curve_key(emitter, particle_curve::size, 0.0f, {1, 0, 0, 0}) == 0u);
    CHECK(document.add_curve_key(emitter, particle_curve::size, 0.5f, {2, 0, 0, 0}) == 1u);
    CHECK(document.curve_key_count(emitter, particle_curve::size) == 3);
    CHECK(document.curve_key_value(emitter, particle_curve::size, 2).x == 3.0f);
    // Moving the first key past the second puts it second; a time outside the life is clamped.
    CHECK(document.set_curve_key(emitter, particle_curve::size, 0, 0.75f, {4, 0, 0, 0}) == 1u);
    CHECK(document.curve_key_value(emitter, particle_curve::size, 0).x == 2.0f);
    CHECK(document.curve_key_value(emitter, particle_curve::size, 1).x == 4.0f);
    CHECK(document.set_curve_key(emitter, particle_curve::size, 2, 2.0f, {3, 0, 0, 0}) == 2u);
    CHECK(document.curve_key_time(emitter, particle_curve::size, 2) == 1.0f);
    CHECK(document.remove_curve_key(emitter, particle_curve::size, 0));
    CHECK(document.remove_curve_key(emitter, particle_curve::size, 0));
    CHECK(document.remove_curve_key(emitter, particle_curve::size, 0));
    CHECK(document.emitter_value(emitter, "size_over_life") == nullptr);
}

TEST_CASE("particle effect document: a parameter renamed or removed takes its bindings with it")
{
    editor::particle_effect_document document;
    build_fire(document);
    CHECK_FALSE(document.add_parameter("intensity", assets::particle_parameter_kind::number, {}));
    CHECK_FALSE(document.rename_parameter(0, "target"));
    REQUIRE(document.rename_parameter(0, "heat"));
    CHECK(document.parameter_name(0) == "heat");
    CHECK(document.binding(0, property::rate) == "heat");
    CHECK(document.parameter_kind(1) == assets::particle_parameter_kind::vector);
    CHECK(document.parameter_value(1).z == 2.0f);
    REQUIRE(parse_document(document).has_value());

    REQUIRE(document.remove_parameter(0));
    CHECK(document.binding(0, property::rate).empty());
    CHECK(document.binding(0, property::attractor_position) == "target");
    REQUIRE(document.remove_parameter(0));
    CHECK(document.emitter_value(0, "bindings") == nullptr);
    CHECK(parse_document(document).has_value());
}

TEST_CASE("particle effect document: emitters are added with unique names, duplicated, moved and removed")
{
    editor::particle_effect_document document;
    document.reset();
    CHECK(document.add_emitter("sparks") == 0u);
    CHECK(document.add_emitter("sparks") == 1u);
    CHECK(document.emitter_name(1) == "sparks 2");
    CHECK(document.set_emitter_number(0, "rate", 99.0f));
    CHECK(document.duplicate_emitter(0) == 1u);
    CHECK(document.emitter_name(1) == "sparks 3");
    CHECK(document.emitter_value(1, "rate")->get<float>() == 99.0f);
    CHECK(document.selected() == 1u);
    CHECK(document.move_emitter(1, 2));
    CHECK(document.emitter_name(2) == "sparks 3");
    CHECK(document.selected() == 2u);
    CHECK(document.remove_emitter(2));
    CHECK(document.selected() == 1u);
    CHECK(document.emitter_count() == 2);
    for (std::size_t i = document.emitter_count(); i < assets::max_particle_emitters; ++i)
    {
        CHECK(document.add_emitter("more").has_value());
    }
    CHECK_FALSE(document.add_emitter("one too many").has_value());
}

TEST_CASE("particle effect document: the parser's error names its emitter, and an effect needs one")
{
    editor::particle_effect_document document;
    document.reset();
    editor::particle_effect_diagnostic diagnostic;
    CHECK_FALSE(document.parse("empty.particles.json", diagnostic).has_value());
    CHECK_FALSE(diagnostic.emitter.has_value());

    document.add_emitter("one");
    document.add_emitter("two");
    document.set_emitter_value(1, "shape.type", "cube");
    CHECK_FALSE(document.parse("bad.particles.json", diagnostic).has_value());
    REQUIRE(diagnostic.emitter.has_value());
    CHECK(*diagnostic.emitter == 1);
    CHECK(diagnostic.message.find("shape.type") != std::string::npos);

    CHECK(editor::diagnose_particle_effect_error("'emitters[12].rate' is bad").emitter == 12u);
    CHECK_FALSE(editor::diagnose_particle_effect_error("'parameters.x' is bad").emitter.has_value());
}

TEST_CASE("particle effect document: undo and redo step through the edits and keep the dirty state")
{
    editor::particle_effect_document document;
    document.reset();
    CHECK_FALSE(document.is_dirty());
    document.add_emitter("one");
    document.settle();
    // A value dragged over many frames is one step.
    for (int frame = 1; frame <= 10; ++frame)
    {
        document.set_emitter_number(0, "rate", static_cast<float>(frame));
    }
    document.settle();
    CHECK(document.is_dirty());
    document.undo();
    CHECK(document.emitter_value(0, "rate") == nullptr);
    document.redo();
    CHECK(document.emitter_value(0, "rate")->get<float>() == 10.0f);
    document.undo();
    document.undo();
    CHECK(document.emitter_count() == 0);
    CHECK_FALSE(document.selected().has_value());
    CHECK_FALSE(document.is_dirty());
}

TEST_CASE("particle effect document: an effect saves to a file and opens again")
{
    const tests::temporary_directory directory;
    editor::particle_effect_document document;
    build_fire(document);
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as((directory.path() / "fire.json").string(), error));
    const std::string path = core::os::path_to_utf8(directory.path() / "fire.particles.json");
    REQUIRE_MESSAGE(document.save_as(path, error), error);
    CHECK_FALSE(document.is_dirty());

    editor::particle_effect_document reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.content() == document.content());
    CHECK(reopened.selected() == 0u);
    CHECK_FALSE(reopened.open((directory.path() / "missing.particles.json").string(), error));
}

TEST_CASE("particle effect document: the samples' particle effects are rebuilt from empty and match")
{
    check_rebuilt("campfire.particles.json");
    check_rebuilt("spark_burst.particles.json");
    // Snow that collides with the distance field.
    check_rebuilt("field_snow.particles.json");
}
