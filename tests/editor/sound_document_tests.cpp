// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

#include <assets/sound_container.hpp>
#include <core/os/os.hpp>
#include <editor/sound_document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using type = assets::sound_node_type;
    using editor::sound_path;

    // A footsteps sound built through the document's edits, one step each, as the panel builds one: a switch on
    // the surface, playing a random pick of two clips on stone and one clip on grass, varied in pitch, and an
    // engine blend beside it under a sequence root. The document's text after each step, the new one's first.
    std::vector<std::string> build_sound(editor::sound_document& document)
    {
        std::vector<std::string> texts{document.text()};
        const auto step = [&]
        {
            document.settle();
            texts.push_back(document.text());
        };
        REQUIRE(document.set_type({}, type::sequence));
        step();
        REQUIRE(document.remove({0}));
        step();
        REQUIRE(document.add_child({}, type::switched) == sound_path{0});
        step();
        assets::sound_node* surface = document.edit({0});
        REQUIRE(surface != nullptr);
        surface->switch_name = "surface";
        surface->default_case = "stone";
        surface->pitch = {0.95f, 1.05f};
        surface->concurrency = "footsteps";
        surface->priority = 120;
        step();
        REQUIRE(document.add_child({0}, type::random) == sound_path{0, 0});
        step();
        document.edit({0, 0})->case_value = "stone";
        document.edit({0, 0})->avoid_repeat = 1;
        step();
        REQUIRE(document.add_child({0, 0}, type::clip).has_value());
        document.edit({0, 0, 0})->clip = "audio/footsteps/stone_1.ogg";
        step();
        REQUIRE(document.add_child({0, 0}, type::clip).has_value());
        assets::sound_node* second = document.edit({0, 0, 1});
        second->clip = "audio/footsteps/stone_2.ogg";
        second->weight = 2.0f;
        step();
        REQUIRE(document.add_child({0}, type::clip) == sound_path{0, 1});
        document.edit({0, 1})->case_value = "grass";
        document.edit({0, 1})->clip = "audio/footsteps/grass_1.ogg";
        document.edit({0, 1})->gain = {0.7f, 0.8f};
        step();
        REQUIRE(document.add_child({}, type::blend) == sound_path{1});
        document.edit({1})->parameter = "speed";
        step();
        REQUIRE(document.add_child({1}, type::clip).has_value());
        assets::sound_node* idle = document.edit({1, 0});
        idle->clip = "audio/engine/idle.ogg";
        idle->loop = true;
        idle->range = {0.0f, 14.0f};
        idle->fade = {0.0f, 8.0f};
        step();
        REQUIRE(document.add_child({1}, type::clip).has_value());
        assets::sound_node* drive = document.edit({1, 1});
        drive->clip = "audio/engine/drive.ogg";
        drive->loop = true;
        drive->range = {6.0f, 40.0f};
        drive->fade = {8.0f, 0.0f};
        drive->start_offset = {0.0f, 0.5f};
        drive->delay = 0.25f;
        step();
        return texts;
    }

    assets::sound_container parsed(const editor::sound_document& document)
    {
        std::string error;
        std::optional<assets::sound_container> container = document.parse("test.sound.json", error);
        REQUIRE_MESSAGE(container.has_value(), error);
        return *container;
    }
} // namespace

TEST_CASE("sound document: a new sound needs its clip before it reads back")
{
    editor::sound_document document;
    document.reset();
    CHECK(document.container().root.type == type::random);
    REQUIRE(document.node({0}) != nullptr);
    CHECK(document.node({0})->type == type::clip);
    std::string error;
    CHECK_FALSE(document.parse("new.sound.json", error).has_value());
    CHECK_FALSE(error.empty());
    document.edit({0})->clip = "audio/footstep.ogg";
    document.settle();
    parsed(document);
    CHECK(document.is_dirty());
}

TEST_CASE("sound document: a sound built step by step reads back as the tree edited, each step undone and redone")
{
    editor::sound_document document;
    document.reset();
    const std::vector<std::string> texts = build_sound(document);

    const assets::sound_container container = parsed(document);
    CHECK(container == document.container());
    const assets::sound_node& root = container.root;
    REQUIRE(root.type == type::sequence);
    REQUIRE(root.children.size() == 2);
    const assets::sound_node& surface = root.children[0];
    CHECK(surface.type == type::switched);
    CHECK(surface.switch_name == "surface");
    CHECK(surface.priority == std::optional<std::uint8_t>{120});
    CHECK(surface.pitch == assets::sound_range{0.95f, 1.05f});
    REQUIRE(surface.children.size() == 2);
    CHECK(surface.children[0].children[1].weight == 2.0f);
    CHECK(root.children[1].children[1].fade == assets::sound_range{8.0f, 0.0f});

    for (std::size_t step = texts.size() - 1; step > 0; --step)
    {
        REQUIRE(document.can_undo());
        document.undo();
        CHECK(document.text() == texts[step - 1]);
    }
    CHECK_FALSE(document.can_undo());
    CHECK_FALSE(document.is_dirty());
    for (std::size_t step = 1; step < texts.size(); ++step)
    {
        REQUIRE(document.can_redo());
        document.redo();
        CHECK(document.text() == texts[step]);
    }
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("sound document: the tree's layout, and the parameters and switches it offers to audition")
{
    editor::sound_document document;
    document.reset();
    build_sound(document);

    const std::vector<editor::sound_row> rows = document.rows();
    REQUIRE(rows.size() == 9);
    CHECK(rows[0].path.empty());
    CHECK(rows[0].depth == 0);
    CHECK(rows[0].label == "sequence step (2)");
    CHECK(rows[1].label == "switch surface (2)");
    CHECK(rows[2].path == sound_path{0, 0});
    CHECK(rows[2].depth == 2);
    CHECK(rows[2].role == "case stone");
    CHECK(rows[3].label == "clip stone_1.ogg");
    CHECK(rows[3].role.empty());
    CHECK(rows[4].role == "weight 2");
    CHECK(rows[5].role == "case grass");
    CHECK(rows[6].label == "blend speed (2)");
    CHECK(rows[7].role == "speed 0-14");
    CHECK(rows[8].label == "clip drive.ogg (loop)");
    CHECK(rows[8].role == "speed 6-40");

    const std::vector<editor::sound_parameter> parameters = document.parameters();
    REQUIRE(parameters.size() == 1);
    CHECK(parameters[0].name == "speed");
    CHECK(parameters[0].min == 0.0f);
    CHECK(parameters[0].max == 40.0f);
    const std::vector<editor::sound_switch> switches = document.switches();
    REQUIRE(switches.size() == 1);
    CHECK(switches[0].name == "surface");
    CHECK(switches[0].cases == std::vector<std::string>{"stone", "grass"});
}

TEST_CASE("sound document: nodes added, moved, retyped and removed")
{
    editor::sound_document document;
    document.reset();
    build_sound(document);

    // A clip takes no children; a branch with children does not become a clip.
    CHECK_FALSE(document.add_child({0, 1}, type::clip).has_value());
    CHECK_FALSE(document.set_type({0}, type::clip));
    CHECK_FALSE(document.set_type({0}, type::switched));

    // A new case of a switch is one no sibling has; a new child of a blend starts where the last one ends.
    const std::optional<sound_path> metal = document.add_child({0}, type::clip);
    REQUIRE(metal.has_value());
    CHECK(document.node(*metal)->case_value == "case");
    CHECK(document.selection() == *metal);
    const std::optional<sound_path> another = document.add_child({0}, type::clip);
    CHECK(document.node(*another)->case_value == "case2");
    const std::optional<sound_path> fast = document.add_child({1}, type::clip);
    CHECK(document.node(*fast)->range == assets::sound_range{40.0f, 41.0f});
    document.settle();

    // Moved among its siblings, then removed with the selection kept nearby.
    const std::optional<sound_path> moved = document.move({0, 3}, 0);
    REQUIRE(moved == sound_path{0, 0});
    CHECK(document.node({0, 0})->case_value == "case2");
    CHECK(document.node({0, 1})->case_value == "stone");
    CHECK_FALSE(document.move({}, 0).has_value());
    CHECK_FALSE(document.move({0, 0}, 9).has_value());
    document.settle();
    REQUIRE(document.remove({0, 0}));
    CHECK(document.selection() == sound_path{0, 0});
    CHECK_FALSE(document.remove({}));
    CHECK_FALSE(document.remove({7}));
    document.settle();

    // A leaf retyped into a branch, and the edits as one undo step each.
    REQUIRE(document.set_type({0, 2}, type::random));
    CHECK(document.node({0, 2})->type == type::random);
    document.settle();
    document.undo();
    CHECK(document.node({0, 2})->type == type::clip);
    document.undo();
    CHECK(document.node({0, 0})->case_value == "case2");
    CHECK(document.edit({9}) == nullptr);
}

TEST_CASE("sound document: saved and opened again, round-tripping through the engine's reader unchanged")
{
    const tests::temporary_directory directory;
    editor::sound_document document;
    document.reset();
    build_sound(document);
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "steps.json"), error));
    CHECK(error.find(".sound.json") != std::string::npos);
    const std::string path = core::os::path_to_utf8(directory.path() / "steps.sound.json");
    REQUIRE_MESSAGE(document.save_as(path, error), error);
    CHECK_FALSE(document.is_dirty());
    document.edit({1})->parameter = "rpm";
    CHECK(document.is_dirty());
    document.settle();
    document.undo();
    CHECK_FALSE(document.is_dirty());

    // The saved file reads back as the tree edited, and reopened writes the same text.
    const std::string text = tests::read_file(directory.path() / "steps.sound.json");
    const std::optional<assets::sound_container> read = assets::parse_sound_container(text, path, error);
    REQUIRE_MESSAGE(read.has_value(), error);
    CHECK(*read == document.container());
    editor::sound_document reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.path() == path);
    CHECK(reopened.container() == document.container());
    CHECK(reopened.text() == text);
    CHECK_FALSE(reopened.can_undo());
    CHECK_FALSE(reopened.is_dirty());

    const std::filesystem::path broken =
        directory.write_file("broken.sound.json", "{\"format\": \"alphaengine.sound\"}");
    CHECK_FALSE(reopened.open(core::os::path_to_utf8(broken), error));
    CHECK(error.find("not a sound container") != std::string::npos);
    CHECK(reopened.path() == path);
}

TEST_CASE("sound document: AlphaSamples' containers open and write back as the trees they are")
{
    for (const char* name : {"footsteps", "engine", "impacts"})
    {
        const std::string path = std::string{ALPHAEDITOR_TEST_SAMPLES_DIR} + "/content/audio/" + name + ".sound.json";
        editor::sound_document document;
        std::string error;
        REQUIRE_MESSAGE(document.open(path, error), error);
        const std::optional<assets::sound_container> read = document.parse(path, error);
        REQUIRE_MESSAGE(read.has_value(), error);
        CHECK_MESSAGE(*read == document.container(), name);
        CHECK_FALSE(document.rows().empty());
    }
}
