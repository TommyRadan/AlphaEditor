// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <assets/visual_script.hpp>
#include <core/os/os.hpp>
#include <editor/visual_script_document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;

    // A switch built through the document's edits: a node entering the trigger emits the event.
    void build_switch(editor::visual_script_document& document)
    {
        document.reset();
        const std::string enter = document.add_node("on_trigger_enter", {0.0f, 0.0f});
        const std::string emit = document.add_node("emit_event", {220.0f, 0.0f});
        REQUIRE(document.connect_flow(enter, "out", emit));
        REQUIRE(document.set_field(emit, "event", std::string{"door_toggle"}));
        document.settle();
    }
} // namespace

TEST_CASE("visual script document: nodes are added with their fields, connected by flow and data, and generate")
{
    editor::visual_script_document document;
    document.reset();
    CHECK(document.add_node("teleport", {0.0f, 0.0f}).empty());
    const std::string flag = document.add_variable("bool");
    CHECK(flag == "value");
    CHECK(document.add_variable("number") == "value_2");
    CHECK(document.add_variable("colour").empty());

    const std::string start = document.add_node("on_start", {10.0f, 20.0f});
    CHECK(document.selection() == start);
    CHECK(document.position(start).x == 10.0f);
    const std::string set = document.add_node("set_variable", {200.0f, 0.0f});
    CHECK(document.node(set)->value("variable", std::string{}) == flag);
    const std::string listen = document.add_node("on_event", {0.0f, 200.0f});
    CHECK(document.node(listen)->value("event", std::string{}) == listen);

    CHECK(document.connect_flow(start, "out", set));
    CHECK(document.flow_target(start, "out") == set);
    CHECK_FALSE(document.connect_flow(start, "later", set));
    CHECK_FALSE(document.connect_flow(set, "out", start));
    CHECK(document.set_input_literal(set, "value", true));
    CHECK_FALSE(document.set_input_literal(set, "value", "text"));

    // A data connection names the source's first output by its id alone, and another by its name.
    const std::string get = document.add_node("get_variable", {0.0f, 100.0f});
    const std::string negate = document.add_node("not", {100.0f, 100.0f});
    CHECK(document.connect_input(negate, "x", get, "value"));
    CHECK(document.input(negate, "x") == json("get_variable"));
    const std::string flip = document.add_node("flip_flop", {300.0f, 100.0f});
    CHECK(document.connect_input(set, "value", flip, "is_a"));
    CHECK(document.input(set, "value") == json("flip_flop.is_a"));
    CHECK_FALSE(document.connect_input(negate, "x", get, "nothing"));
    CHECK_FALSE(document.connect_input(negate, "x", negate, "value"));
    // A cycle is refused.
    const std::string other = document.add_node("not", {0.0f, 0.0f});
    CHECK(document.connect_input(other, "x", negate, "value"));
    CHECK_FALSE(document.connect_input(negate, "x", other, "value"));

    editor::visual_script_diagnostic diagnostic;
    const std::optional<assets::visual_script_program> program = document.generate("test.vscript.json", diagnostic);
    REQUIRE_MESSAGE(program.has_value(), diagnostic.message);
    CHECK(program->variables.size() == 2);
    CHECK(program->source.find("function vs_script:on_start()") != std::string::npos);
}

TEST_CASE("visual script document: renaming and removing keep every reference in step")
{
    editor::visual_script_document document;
    build_switch(document);
    const std::string get = document.add_node("get_variable", {0.0f, 0.0f});
    const std::string name = document.add_variable("string");
    REQUIRE(document.set_field(get, "variable", name));
    const std::string node_name = document.add_node("node_name", {0.0f, 0.0f});
    REQUIRE(document.connect_input(node_name, "node", "on_trigger_enter", "other"));

    std::string error;
    CHECK(document.rename_node("on_trigger_enter", "enter", error));
    CHECK(document.flow_target("enter", "out") == "emit_event");
    CHECK(document.input(node_name, "node") == json("enter.other"));
    CHECK_FALSE(document.rename_node("enter", "emit_event", error));
    CHECK_FALSE(document.rename_node("enter", "1st", error));

    CHECK(document.rename_variable(name, "who", error));
    CHECK(document.node(get)->value("variable", std::string{}) == "who");
    CHECK_FALSE(document.rename_variable("who", "node", error));
    CHECK_FALSE(document.rename_variable("who", "__trace", error));

    CHECK(document.set_variable_type("who", "vec3"));
    CHECK(document.variable("who")->at("default") == json::array({0, 0, 0}));
    CHECK(document.set_variable_default("who", json::array({1, 2, 3})));
    CHECK_FALSE(document.set_variable_default("who", true));

    CHECK(document.remove_node("emit_event"));
    CHECK(document.flow_target("enter", "out").empty());
    CHECK(document.remove_node("enter"));
    CHECK(document.input(node_name, "node").is_null());
    CHECK(document.remove_variable("who"));
    CHECK(document.variable("who") == nullptr);
}

TEST_CASE("visual script document: every edit undoes and redoes, and a drag is one step")
{
    editor::visual_script_document document;
    build_switch(document);
    const std::size_t opened = document.revision();
    for (int frame = 1; frame <= 8; ++frame)
    {
        CHECK(document.move_node("emit_event", {220.0f + static_cast<float>(frame), 0.0f}));
    }
    document.settle();
    CHECK(document.revision() != opened);
    CHECK(document.position("emit_event").x == 228.0f);
    document.undo();
    CHECK(document.position("emit_event").x == 220.0f);
    document.redo();
    CHECK(document.position("emit_event").x == 228.0f);
    CHECK(document.can_undo());
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("visual script document: the generator's errors name the node or the variable at fault")
{
    const editor::visual_script_diagnostic node =
        editor::diagnose_visual_script_error("node 'is_box' has no input 'condition'");
    CHECK(node.node == "is_box");
    CHECK(node.variable.empty());
    const editor::visual_script_diagnostic variable =
        editor::diagnose_visual_script_error("variable 'speed' has no default of its type");
    CHECK(variable.variable == "speed");
    CHECK(variable.node.empty());

    editor::visual_script_document document;
    document.reset();
    const std::string branch = document.add_node("branch", {0.0f, 0.0f});
    editor::visual_script_diagnostic diagnostic;
    CHECK_FALSE(document.generate("broken.vscript.json", diagnostic).has_value());
    CHECK(diagnostic.node == branch);
    CHECK(document.set_input_literal(branch, "condition", true));
    CHECK(document.generate("broken.vscript.json", diagnostic).has_value());
    CHECK(diagnostic.message.empty());
}

TEST_CASE("visual script document: a running instance's record says which nodes ran, and how recently")
{
    editor::visual_script_activity earlier{3, {{"enter", 1}, {"branch", 2}, {"emit", 3}}};
    editor::visual_script_activity now{6, {{"enter", 4}, {"branch", 5}, {"emit", 3}, {"count", 6}}};
    CHECK(now.age("count") == std::optional<std::uint64_t>{0});
    CHECK(now.age("enter") == std::optional<std::uint64_t>{2});
    CHECK_FALSE(now.age("missing").has_value());
    CHECK(now.since(earlier) == std::vector<std::string>{"enter", "branch", "count"});
    CHECK(now.since(now).empty());
}

TEST_CASE("visual script document: a graph saves, reopens as it was, keeps what it does not know, and is clean")
{
    const tests::temporary_directory directory;
    const std::string path = core::os::path_to_utf8(directory.path() / "switch.vscript.json");
    editor::visual_script_document document;
    build_switch(document);
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "switch.json"), error));
    document.modify()["editor"] = json{{"zoom", 2}};
    document.settle();
    REQUIRE(document.save_as(path, error));
    CHECK_FALSE(document.is_dirty());

    editor::visual_script_document reopened;
    REQUIRE(reopened.open(path, error));
    CHECK(reopened.text() == document.text());
    CHECK(reopened.graph()["editor"]["zoom"] == 2);
    CHECK(reopened.position("emit_event").x == 220.0f);
    CHECK_FALSE(reopened.is_dirty());

    // The engine reads the saved file as it is, the editor's fields and all.
    CHECK_MESSAGE(assets::generate_visual_script(tests::read_file(path), "switch.vscript.json", error).has_value(),
                  error);
    const std::string other = core::os::path_to_utf8(directory.path() / "other.json");
    CHECK(directory.write_file("other.json", R"({"format": "alphaengine.project"})").string().size() > 0);
    CHECK_FALSE(reopened.open(other, error));
    CHECK(error.find("not a visual script") != std::string::npos);
}

TEST_CASE("visual script document: the samples' door-and-switch graphs open and generate")
{
    for (const char* name : {"plate", "door", "lamp"})
    {
        CAPTURE(name);
        const std::filesystem::path path = std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" / "scripts" /
                                           "door_switch" / (std::string{name} + ".vscript.json");
        editor::visual_script_document document;
        std::string error;
        REQUIRE_MESSAGE(document.open(core::os::path_to_utf8(path), error), error);
        CHECK_FALSE(document.node_ids().empty());
        editor::visual_script_diagnostic diagnostic;
        CHECK_MESSAGE(document.generate(name, diagnostic).has_value(), diagnostic.message);
        // Every node has its place on the canvas.
        for (const std::string& id : document.node_ids())
        {
            const core::math::vec2 place = document.position(id);
            CHECK((place.x != 0.0f || place.y != 0.0f || id == document.node_ids().front()));
        }
    }
}
