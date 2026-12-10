// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>

#include <assets/sequence.hpp>
#include <core/math/quat.hpp>
#include <core/math/vec3.hpp>
#include <core/os/os.hpp>
#include <editor/sequence_document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;
    using kind = assets::sequence_track_kind;

    // A cutscene built through the document's edits: a camera cut, a node keyed twice, a light shown, an event.
    void build_cutscene(editor::sequence_document& document)
    {
        document.reset();
        REQUIRE(document.set_length(4.0f));
        const std::size_t camera = document.add_track(kind::camera, "ignored");
        REQUIRE(document.add_key(camera, 0.0f, json{{"camera", "shot_a"}}).has_value());
        REQUIRE(document.add_key(camera, 2.0f, json{{"camera", "shot_b"}}).has_value());
        const std::size_t move = document.add_track(kind::transform, "robot");
        REQUIRE(document.set_transform_key(move, 0.0f, {0, 0, 0}, core::math::quat{}, {1, 1, 1}).has_value());
        REQUIRE(document.set_transform_key(move, 4.0f, {4, 0, 0}, core::math::quat{}, {1, 1, 1}).has_value());
        const std::size_t light = document.add_track(kind::active, "lamp");
        REQUIRE(document.add_key(light, 1.0f).has_value());
        const std::size_t events = document.add_track(kind::event, "");
        REQUIRE(document.add_key(events, 4.0f, json{{"event", "done"}}).has_value());
        document.settle();
    }
} // namespace

TEST_CASE("sequence document: tracks and keys are added in time order, and the engine reads the sequence")
{
    editor::sequence_document document;
    build_cutscene(document);
    REQUIRE(document.track_count() == 4);
    CHECK(document.track_kind(0) == kind::camera);
    CHECK(document.track_target(0).empty());
    CHECK(document.track_label(1) == "transform: robot");
    CHECK(document.track_label(3) == "event");

    editor::sequence_diagnostic diagnostic;
    const std::optional<assets::sequence> parsed = document.parse("cutscene.sequence.json", diagnostic);
    REQUIRE_MESSAGE(parsed.has_value(), diagnostic.message);
    CHECK(parsed->length == doctest::Approx(4.0f));
    REQUIRE(parsed->tracks.size() == 4);
    CHECK(parsed->tracks[0].keys[1].name == "shot_b");
    CHECK(parsed->tracks[2].keys[0].flag);
    CHECK(parsed->tracks[3].keys[0].name == "done");
    const assets::sequence_transform middle = assets::sample_sequence_transform(parsed->tracks[1], 2.0f);
    REQUIRE(middle.position.has_value());
    CHECK(middle.position->x == doctest::Approx(2.0f));

    // A key added before the others goes first and is selected; a key moved past another changes places.
    const std::optional<std::size_t> early = document.add_key(0, 1.0f, json{{"camera", "shot_c"}});
    REQUIRE(early.has_value());
    CHECK(*early == 1);
    CHECK(document.selection().track == 0);
    CHECK(document.selection().key == 1);
    CHECK(document.move_key(0, 1, 3.0f) == 2);
    CHECK(document.selection().key == 2);
    CHECK(document.key_time(0, 2) == doctest::Approx(3.0f));
    // Times are clamped to the sequence and kept to the millisecond.
    CHECK(document.move_key(0, 2, 9.0f) == 2);
    CHECK(document.key_time(0, 2) == doctest::Approx(4.0f));
    CHECK(document.move_key(0, 2, 1.23456f) == 1);
    CHECK((*document.key(0, 1))["time"].get<double>() == doctest::Approx(1.235));

    // The length cannot leave a key behind.
    CHECK_FALSE(document.set_length(3.0f));
    CHECK_FALSE(document.set_length(0.0f));
    CHECK(document.last_key_time() == doctest::Approx(4.0f));
    CHECK(document.set_length(6.0f));
}

TEST_CASE("sequence document: recording a node's transform replaces the key at the same time")
{
    editor::sequence_document document;
    document.reset();
    const std::size_t move = document.add_track(kind::transform, "door");
    CHECK(document.transform_track_of("door") == move);
    CHECK_FALSE(document.transform_track_of("window").has_value());
    REQUIRE(document.set_transform_key(move, 1.0f, {1, 2, 3}, core::math::quat{}, {1, 1, 1}) == 0);
    REQUIRE(document.set_transform_key(move, 1.004f, {5, 6, 7}, core::math::quat{}, {2, 2, 2}) == 0);
    REQUIRE(document.key_count(move) == 1);
    const json& key = *document.key(move, 0);
    CHECK(key["position"][0].get<float>() == doctest::Approx(5.0f));
    CHECK(key["scale"][2].get<float>() == doctest::Approx(2.0f));
    CHECK(key["rotation"][0].get<float>() == doctest::Approx(1.0f));
    REQUIRE(document.set_transform_key(move, 2.0f, {0, 0, 0}, core::math::quat{}, {1, 1, 1}) == 1);
    CHECK(document.key_count(move) == 2);
    // Only a transform track records a transform.
    const std::size_t events = document.add_track(kind::event, "");
    CHECK_FALSE(document.set_transform_key(events, 0.0f, {0, 0, 0}, core::math::quat{}, {1, 1, 1}).has_value());
}

TEST_CASE("sequence document: edits to tracks and keys keep the selection, and undo and redo restore them")
{
    editor::sequence_document document;
    build_cutscene(document);
    CHECK(document.can_undo());

    // A target, an easing and a key's fields.
    CHECK(document.set_track_target(1, "hero"));
    CHECK_FALSE(document.set_track_target(0, "camera_node"));
    CHECK_FALSE(document.set_track_target(1, ""));
    CHECK(document.set_track_smooth(1, true));
    CHECK(document.track_smooth(1));
    CHECK_FALSE(document.set_track_smooth(2, true));
    CHECK(document.set_key_field(2, 0, "active", false));
    CHECK_FALSE(document.set_key_field(2, 0, "time", 3.0));
    CHECK(document.set_key_field(1, 0, "scale", json{}));
    CHECK_FALSE(document.key(1, 0)->contains("scale"));
    document.settle();

    // Moving and removing tracks carries the selection along.
    document.select(3);
    CHECK(document.move_track(3, 0));
    CHECK(document.selection().track == 0);
    CHECK(document.track_kind(0) == kind::event);
    document.select(2, 0);
    CHECK(document.remove_track(0));
    CHECK(document.selection().track == 1);
    CHECK(document.selection().key == 0);
    CHECK(document.remove_key(1, 0));
    CHECK_FALSE(document.selection().key.has_value());
    document.settle();
    CHECK(document.track_count() == 3);

    // Undone step by step back to the built cutscene, then redone.
    document.undo();
    CHECK(document.track_count() == 4);
    CHECK(document.track_kind(0) == kind::camera);
    document.undo();
    CHECK(document.track_target(1) == "robot");
    CHECK_FALSE(document.track_smooth(1));
    CHECK(document.key(2, 0)->value("active", false));
    document.redo();
    CHECK(document.track_target(1) == "hero");
    document.redo();
    CHECK(document.track_count() == 3);
    CHECK_FALSE(document.can_redo());

    // A drag across several moves is one step.
    const float before = document.key_time(0, 0);
    document.move_key(0, 0, 0.5f);
    document.move_key(0, 0, 0.75f);
    document.move_key(0, 0, 1.0f);
    document.settle();
    document.undo();
    CHECK(document.key_time(0, 0) == doctest::Approx(before));
}

TEST_CASE("sequence document: an error names its track, and a new key of each kind parses")
{
    editor::sequence_document document;
    document.reset();
    const std::size_t move = document.add_track(kind::transform, "crate");
    REQUIRE(document.add_key(move, 1.0f).has_value());
    REQUIRE(document.set_key_field(move, 0, "position", json{}));
    editor::sequence_diagnostic diagnostic;
    CHECK_FALSE(document.parse("x.sequence.json", diagnostic).has_value());
    CHECK(diagnostic.track == 0);
    CHECK(diagnostic.message.find("sets no position") != std::string::npos);

    const editor::sequence_diagnostic named = editor::diagnose_sequence_error("x: track 12 has no keys array");
    CHECK(named.track == 11);
    CHECK_FALSE(editor::diagnose_sequence_error("x: it is not JSON").track.has_value());

    document.reset();
    for (const kind each :
         {kind::transform, kind::camera, kind::active, kind::animation, kind::audio, kind::event, kind::dialogue})
    {
        const std::size_t track = document.add_track(each, "node");
        REQUIRE(document.add_key(track, 0.5f).has_value());
    }
    CHECK_MESSAGE(document.parse("x.sequence.json", diagnostic).has_value(), diagnostic.message);
}

TEST_CASE("sequence document: saved and opened again, unknown fields kept, with the dirty state following undo")
{
    const tests::temporary_directory directory;
    editor::sequence_document document;
    build_cutscene(document);
    document.modify()["editor"] = json{{"zoom", 2}};
    document.settle();
    CHECK(document.is_dirty());
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "cutscene.json"), error));
    CHECK(error.find(".sequence.json") != std::string::npos);
    const std::string path = core::os::path_to_utf8(directory.path() / "cutscene.sequence.json");
    REQUIRE_MESSAGE(document.save_as(path, error), error);
    CHECK_FALSE(document.is_dirty());
    document.add_key(0, 1.0f, json{{"camera", "shot_c"}});
    CHECK(document.is_dirty());
    document.undo();
    CHECK_FALSE(document.is_dirty());

    editor::sequence_document reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.path() == path);
    CHECK(reopened.track_count() == 4);
    CHECK(reopened.content()["editor"]["zoom"] == 2);
    CHECK_FALSE(reopened.can_undo());
    editor::sequence_diagnostic diagnostic;
    CHECK_MESSAGE(reopened.parse(path, diagnostic).has_value(), diagnostic.message);
    // The engine reads the file as saved.
    std::string parse_error;
    CHECK(assets::parse_sequence(tests::read_file(path), path, parse_error).has_value());

    CHECK_FALSE(reopened.open(core::os::path_to_utf8(directory.write_file("other.json", R"({"format": "x"})")), error));
    CHECK(error.find("not a sequence") != std::string::npos);
    CHECK(reopened.path() == path);
}

TEST_CASE("sequence document: the samples' cutscene opens and parses")
{
    const std::filesystem::path path =
        std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" / "cutscenes" / "arrival.sequence.json";
    editor::sequence_document document;
    std::string error;
    REQUIRE_MESSAGE(document.open(core::os::path_to_utf8(path), error), error);
    CHECK(document.track_count() >= 6);
    editor::sequence_diagnostic diagnostic;
    CHECK_MESSAGE(document.parse("arrival", diagnostic).has_value(), diagnostic.message);
    CHECK(document.transform_track_of("robot").has_value());
}
