// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

#include <core/os/os.hpp>
#include <editor/ui_animation_editing.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_style_editing.hpp>
#include <rendering_engine/ui/document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace ui = rendering_engine::ui;
    using core::math::easing;

    ui::style_values one(float value)
    {
        return ui::style_values{value, 0.0f, 0.0f, 0.0f};
    }

    ui::document menu()
    {
        std::string error;
        std::optional<ui::document> doc = ui::parse_document(R"({ "format": "alphaengine.ui", "version": 2,
            "widgets": [ { "name": "menu", "type": "panel", "size": [200, 100] },
                         { "name": "title", "type": "label", "text": "Menu" } ] })",
                                                             error);
        INFO(error);
        REQUIRE(doc.has_value());
        return std::move(*doc);
    }
} // namespace

TEST_CASE("ui animation editing: keys kept in time order, replaced at the same time, moved into place")
{
    ui::ui_animation animation;
    animation.name = "open";
    std::string error;
    CHECK(editor::ensure_track(animation, "menu", "width-of-nothing", error) == nullptr);
    CHECK_FALSE(error.empty());
    ui::ui_animation_track* track = editor::ensure_track(animation, "menu", "opacity", error);
    REQUIRE(track != nullptr);
    CHECK(editor::ensure_track(animation, "menu", "opacity", error) == track);

    CHECK(editor::set_key(*track, 0.4f, one(1.0f), easing::out_cubic) == 0);
    CHECK(editor::set_key(*track, 0.0f, one(0.0f), easing::linear) == 0);
    CHECK(editor::set_key(*track, 0.2f, one(0.5f), easing::linear) == 1);
    REQUIRE(track->keys.size() == 3);
    CHECK(track->keys[2].curve == easing::out_cubic);
    // The same time replaces the key there.
    CHECK(editor::set_key(*track, 0.2f, one(0.6f), easing::in_quad) == 1);
    CHECK(track->keys.size() == 3);
    CHECK(track->keys[1].value[0] == doctest::Approx(0.6f));
    // Moved past the last, it goes last; a negative time is the start.
    CHECK(editor::move_key(*track, 1, 0.9f) == 2);
    CHECK(track->keys[2].value[0] == doctest::Approx(0.6f));
    // Moved onto another key's time (a negative time is the start), it takes that key's place.
    CHECK(editor::move_key(*track, 2, -1.0f) == 0);
    CHECK(track->keys.size() == 2);
    CHECK(track->keys[0].value[0] == doctest::Approx(0.6f));

    CHECK(editor::add_event(animation, 0.4f, "shown") == 0);
    CHECK(editor::add_event(animation, 0.1f, "started") == 0);
    CHECK(animation.events[1].name == "shown");
    CHECK(editor::animation_length(animation) == doctest::Approx(0.4f));
    animation.duration = 2.0f;
    CHECK(editor::animation_length(animation) == doctest::Approx(2.0f));

    CHECK(editor::property_components("background-color") == 4);
    CHECK(editor::property_components("translate") == 2);
    CHECK(editor::property_components("opacity") == 1);
    CHECK(editor::easing_curves().size() == 19);
}

TEST_CASE("ui animation editing: names unique in the document, tracks following a renamed widget")
{
    ui::document doc = menu();
    doc.animations.push_back(ui::ui_animation{"open", 0.0f, false, {}, {}});
    CHECK(editor::unique_animation_name(doc, "open") == "open2");
    CHECK(editor::unique_animation_name(doc, "close") == "close");
    doc.animations.push_back(ui::ui_animation{"close", 0.0f, false, {}, {}});
    std::string error;
    CHECK_FALSE(editor::rename_animation(doc, "open", "close", error));
    CHECK_FALSE(editor::rename_animation(doc, "open", "", error));
    CHECK_FALSE(editor::rename_animation(doc, "nowhere", "x", error));
    CHECK(editor::rename_animation(doc, "open", "show", error));
    CHECK(editor::find_animation(doc, "show") != nullptr);

    // The designer renames a widget and its tracks follow, one undo step.
    editor::ui_designer design;
    design.reset();
    ui::document& edited = design.modify();
    edited = menu();
    ui::ui_animation animation{"open", 0.4f, false, {}, {}};
    editor::set_key(*editor::ensure_track(animation, "menu", "opacity", error), 0.0f, one(0.0f), easing::linear);
    edited.animations.push_back(animation);
    design.settle();
    design.select({0});
    REQUIRE(design.rename_selected("window", error));
    CHECK(design.doc().animations[0].tracks[0].widget == "window");
    design.undo();
    CHECK(design.doc().animations[0].tracks[0].widget == "menu");
}

TEST_CASE("ui animation editing: the styles a document shows at a time of an animation, and its file round trip")
{
    ui::document doc = menu();
    ui::ui_animation animation{"open", 0.4f, false, {}, {}};
    std::string error;
    ui::ui_animation_track* fade = editor::ensure_track(animation, "menu", "opacity", error);
    editor::set_key(*fade, 0.0f, one(0.0f), easing::linear);
    editor::set_key(*fade, 0.4f, one(1.0f), easing::linear);
    ui::ui_animation_track* slide = editor::ensure_track(animation, "title", "translate", error);
    editor::set_key(*slide, 0.0f, ui::style_values{0.0f, 40.0f, 0.0f, 0.0f}, easing::linear);
    editor::set_key(*slide, 0.4f, ui::style_values{0.0f, 0.0f, 0.0f, 0.0f}, easing::out_back);
    // A track of a widget the document lacks is left out.
    editor::set_key(*editor::ensure_track(animation, "gone", "opacity", error), 0.0f, one(0.0f), easing::linear);
    doc.animations.push_back(animation);

    const std::vector<ui::computed_style> styles = editor::preview_styles(doc, {}, {}, 0);
    const std::vector<ui::computed_style> start = editor::animated_styles(doc, styles, animation, 0.0f);
    const std::vector<ui::computed_style> middle = editor::animated_styles(doc, styles, animation, 0.2f);
    CHECK(start[0].opacity == doctest::Approx(0.0f));
    CHECK(middle[0].opacity == doctest::Approx(0.5f));
    CHECK(start[1].translate_y == doctest::Approx(40.0f));
    CHECK(styles[0].opacity == doctest::Approx(1.0f));

    // Written and read back by the engine, the animation is the same.
    const std::optional<ui::document> read = ui::parse_document(ui::serialize_document(doc), error);
    INFO(error);
    REQUIRE(read.has_value());
    REQUIRE(read->animations.size() == 1);
    CHECK(read->animations[0] == doc.animations[0]);
}

TEST_CASE("ui animation editing: keys removed with their emptied track, and times kept within the length")
{
    ui::ui_animation animation{"intro", 1.0f, false, {}, {}};
    std::string error;
    editor::set_key(*editor::ensure_track(animation, "menu", "opacity", error), 0.0f, one(0.0f), easing::linear);
    editor::set_key(*editor::ensure_track(animation, "menu", "opacity", error), 0.5f, one(1.0f), easing::linear);
    editor::set_key(*editor::ensure_track(animation, "title", "scale", error), 0.25f, one(2.0f), easing::linear);
    editor::add_event(animation, 0.75f, "shown");
    REQUIRE(animation.tracks.size() == 2);

    CHECK_FALSE(editor::remove_key(animation, 0, 2));
    CHECK_FALSE(editor::remove_key(animation, 5, 0));
    CHECK_FALSE(editor::remove_key(animation, 0, 0));
    REQUIRE(animation.tracks[0].keys.size() == 1);
    CHECK(animation.tracks[0].keys[0].time == doctest::Approx(0.5f));
    // The last key of a track takes the track with it.
    CHECK(editor::remove_key(animation, 1, 0));
    REQUIRE(animation.tracks.size() == 1);
    CHECK(animation.tracks[0].widget == "menu");

    // The length never ends before the last key or event; a key's time never runs past it.
    CHECK(editor::last_key_time(animation) == doctest::Approx(0.75f));
    CHECK(editor::set_animation_length(animation, 0.25f) == doctest::Approx(0.75f));
    CHECK(editor::set_animation_length(animation, 2.0f) == doctest::Approx(2.0f));
    CHECK(editor::clamp_to_animation(animation, 5.0f) == doctest::Approx(2.0f));
    CHECK(editor::clamp_to_animation(animation, -1.0f) == doctest::Approx(0.0f));
    animation.duration = 0.0f;
    CHECK(editor::clamp_to_animation(animation, 5.0f) == doctest::Approx(5.0f));
}

TEST_CASE("ui animation editing: a key moved from where its move began keeps the keys it passes over")
{
    ui::ui_animation_track track{"menu", "opacity", {}};
    editor::set_key(track, 0.0f, one(0.0f), easing::linear);
    editor::set_key(track, 0.5f, one(0.5f), easing::linear);
    editor::set_key(track, 1.0f, one(1.0f), easing::linear);
    // Each step of a drag places the key in the track as the drag found it, so crossing 0.5 keeps that key.
    const ui::ui_animation_track found = track;
    std::size_t at = 0;
    for (const float time : {0.25f, 0.5f, 0.75f})
    {
        track = found;
        at = editor::move_key(track, 0, time);
    }
    REQUIRE(track.keys.size() == 3);
    CHECK(at == 1);
    CHECK(track.keys[0].time == doctest::Approx(0.5f));
    CHECK(track.keys[1].time == doctest::Approx(0.75f));
    CHECK(track.keys[1].value[0] == doctest::Approx(0.0f));
}

TEST_CASE("ui animation editing: a document the engine would not read is not saved")
{
    const tests::temporary_directory directory;
    const std::string path = core::os::path_to_utf8(directory.path() / "menu.ui.json");
    editor::ui_designer design;
    design.modify() = menu();
    design.modify().animations.push_back(ui::ui_animation{"intro", 1.0f, false, {}, {}});
    std::string error;
    editor::set_key(*editor::ensure_track(design.modify().animations[0], "menu", "opacity", error),
                    0.5f,
                    one(1.0f),
                    easing::linear);
    design.settle();
    REQUIRE(design.save_as(path, error));

    // A track left with no keys, then a duration ending before a key: both refused, and the file kept.
    design.modify().animations[0].tracks[0].keys.clear();
    design.settle();
    CHECK_FALSE(design.save(error));
    CHECK(error.find("would not read it") != std::string::npos);
    design.undo();
    design.modify().animations[0].duration = 0.25f;
    design.settle();
    CHECK_FALSE(design.save(error));
    design.undo();
    CHECK(design.save(error));
    std::string text;
    REQUIRE(core::os::read_text_file(directory.path() / "menu.ui.json", text));
    std::optional<ui::document> read = ui::parse_document(text, error);
    REQUIRE(read.has_value());
    CHECK(read->animations == design.doc().animations);
}
