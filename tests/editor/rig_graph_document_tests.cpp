// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

#include <core/os/os.hpp>
#include <editor/rig_graph_document.hpp>
#include <nlohmann/json.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;

    // A head that looks at a point and an arm that points at it by how near it is, built through the document's
    // edits, one step each, as the panel builds one. The document's text after each step, the new one's first.
    std::vector<std::string> build_pointer(editor::rig_graph_document& document)
    {
        std::vector<std::string> texts{document.text()};
        const auto step = [&]
        {
            document.settle();
            texts.push_back(document.text());
        };
        REQUIRE(document.add_input("target", "point") == std::optional<std::size_t>{0});
        step();
        REQUIRE(document.add_input("reach", "scalar") == std::optional<std::size_t>{1});
        step();
        REQUIRE(document.set_input_default(1, 4.0));
        step();
        REQUIRE(document.add_node("get_position") == std::optional<std::size_t>{0});
        REQUIRE(document.set_node_field(0, "joint", "upper_arm_r"));
        REQUIRE(document.set_node_field(0, "output", "shoulder"));
        step();
        REQUIRE(document.add_node("math") == std::optional<std::size_t>{1});
        CHECK(document.node(1)->at("output") == "math");
        REQUIRE(document.set_node_field(1, "op", "distance"));
        REQUIRE(document.set_node_field(1, "a", "$target"));
        REQUIRE(document.set_node_field(1, "b", "$shoulder"));
        REQUIRE(document.set_node_field(1, "output", "distance"));
        step();
        REQUIRE(document.add_node("aim") == std::optional<std::size_t>{2});
        REQUIRE(document.set_node_field(2, "joint", "upper_arm_r"));
        REQUIRE(document.set_node_field(2, "target", "$target"));
        REQUIRE(document.set_node_field(2, "forward", json::array({0, -1, 0})));
        step();
        REQUIRE(document.add_node("look_at") == std::optional<std::size_t>{3});
        REQUIRE(document.set_node_field(3, "joint", "head"));
        REQUIRE(document.set_node_field(3, "target", "$target"));
        REQUIRE(document.set_node_field(3, "forward", json::array({1, 0, 0})));
        REQUIRE(document.set_node_field(3, "max_angle", 70));
        step();
        return texts;
    }
} // namespace

TEST_CASE("rig graph document: a rig built through the edits parses, and undoes and redoes step by step")
{
    editor::rig_graph_document document;
    document.reset();
    CHECK_FALSE(document.is_dirty());
    const std::vector<std::string> texts = build_pointer(document);
    CHECK(document.is_dirty());

    editor::rig_graph_diagnostic diagnostic;
    const auto graph = document.parse(diagnostic);
    INFO(diagnostic.message);
    REQUIRE(graph != nullptr);
    CHECK(graph->inputs.size() == 2);
    CHECK(graph->nodes.size() == 4);
    CHECK(document.selection() == std::optional<std::size_t>{3});
    CHECK(editor::describe_rig_node(*document.node(3)) == "look_at head > $target");
    CHECK(editor::describe_rig_node(*document.node(1)) == "math distance $target $shoulder > distance");
    CHECK(document.slots_before(1) == std::vector<std::string>{"target", "reach", "shoulder"});

    for (std::size_t i = texts.size() - 1; i > 0; --i)
    {
        REQUIRE(document.can_undo());
        document.undo();
        CHECK(document.text() == texts[i - 1]);
    }
    CHECK_FALSE(document.can_undo());
    CHECK_FALSE(document.is_dirty());
    for (std::size_t i = 1; i < texts.size(); ++i)
    {
        REQUIRE(document.can_redo());
        document.redo();
        CHECK(document.text() == texts[i]);
    }
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("rig graph document: renaming an input renames every operand that reads it, effectors' included")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    REQUIRE(document.add_node("full_body").has_value());
    REQUIRE(document.set_node_field(4, "effectors", json::array({json{{"joint", "hand_r"}, {"target", "$target"}}})));
    document.settle();

    CHECK_FALSE(document.rename_input(0, "shoulder"));
    CHECK_FALSE(document.rename_input(0, ""));
    CHECK_FALSE(document.rename_input(0, "target"));
    REQUIRE(document.rename_input(0, "look"));
    CHECK(document.input(0)->at("name") == "look");
    CHECK(document.node(1)->at("a") == "$look");
    CHECK(document.node(2)->at("target") == "$look");
    CHECK(document.node(3)->at("target") == "$look");
    CHECK(document.node(4)->at("effectors")[0].at("target") == "$look");
    editor::rig_graph_diagnostic diagnostic;
    CHECK(document.parse(diagnostic) != nullptr);

    // A new input or output takes a name none has.
    CHECK(document.unique_slot_name("look") == "look2");
    REQUIRE(document.add_input("look", "vector") == std::optional<std::size_t>{2});
    CHECK(document.input(2)->at("name") == "look2");
    REQUIRE(document.set_input_default(2, json::array({0, 1, 0})));
    REQUIRE(document.set_input_type(2, "scalar"));
    CHECK_FALSE(document.input(2)->contains("default"));
    REQUIRE(document.remove_input(2));
    CHECK(document.input_count() == 2);
}

TEST_CASE("rig graph document: nodes move and go with the selection, and a field set to null goes")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    document.select(2);
    REQUIRE(document.move_node(2, 0));
    CHECK(document.selection() == std::optional<std::size_t>{0});
    CHECK(document.node(0)->at("type") == "aim");
    CHECK_FALSE(document.move_node(0, 9));
    CHECK_FALSE(document.set_node_field(0, "type", "limit"));
    CHECK_FALSE(document.set_node_field(0, "joint", "upper_arm_r"));
    REQUIRE(document.set_node_field(0, "weight", 0.5));
    REQUIRE(document.set_node_field(0, "weight", json{}));
    CHECK_FALSE(document.node(0)->contains("weight"));
    REQUIRE(document.add_node("limit", 1) == std::optional<std::size_t>{1});
    CHECK(document.node_count() == 5);
    REQUIRE(document.remove_node(4));
    CHECK(document.selection() == std::optional<std::size_t>{1});
    REQUIRE(document.remove_node(1));
    CHECK_FALSE(document.selection().has_value());
    CHECK_FALSE(document.add_node("teleport").has_value());

    CHECK(editor::rig_number(50.0f).dump() == "50");
    CHECK(editor::rig_number(0.1f).dump() == "0.1");
    CHECK(editor::rig_number(-2.5f).dump() == "-2.5");

    for (const std::string& type : editor::rig_node_types())
    {
        const json made = editor::make_rig_node(type, "out");
        CHECK(made.at("type") == type);
    }
}

TEST_CASE("rig graph document: a rig saves, reopens unchanged and keeps the fields the editor does not know")
{
    tests::temporary_directory directory;
    const auto source = directory.write_file("pointer.rig.json", R"({
    "version": 1,
    "note": "kept",
    "inputs": [ { "name": "target", "type": "point" } ],
    "nodes": [
        { "type": "look_at", "joint": "head", "target": "$target", "forward": [1, 0, 0], "max_angle": 70, "comment": "the head" }
    ]
})");
    editor::rig_graph_document document;
    std::string error;
    REQUIRE(document.open(core::os::path_to_utf8(source), error));
    CHECK_FALSE(document.is_dirty());
    const json opened = document.content();

    REQUIRE(document.set_node_field(0, "max_angle", 50));
    document.settle();
    CHECK(document.is_dirty());
    document.undo();
    CHECK_FALSE(document.is_dirty());
    document.redo();

    const std::string copy = core::os::path_to_utf8(directory.path() / "copy.rig.json");
    REQUIRE(document.save_as(copy, error));
    CHECK_FALSE(document.is_dirty());
    CHECK(document.path() == copy);

    editor::rig_graph_document reopened;
    REQUIRE(reopened.open(copy, error));
    CHECK(reopened.content() == document.content());
    CHECK(reopened.text() == document.text());
    CHECK(reopened.content().at("note") == "kept");
    CHECK(reopened.node(0)->at("comment") == "the head");
    CHECK(reopened.node(0)->at("max_angle") == 50);
    json expected = opened;
    expected["nodes"][0]["max_angle"] = 50;
    CHECK(reopened.content() == expected);

    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "copy.json"), error));
    const auto not_rig = directory.write_file("other.rig.json", R"({ "version": 1 })");
    CHECK_FALSE(reopened.open(core::os::path_to_utf8(not_rig), error));
    CHECK(reopened.path() == copy);
}

TEST_CASE("rig graph document: the parser's errors name the node or the input they are about")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    REQUIRE(document.set_node_field(1, "op", "pow"));
    editor::rig_graph_diagnostic diagnostic;
    CHECK(document.parse(diagnostic) == nullptr);
    CHECK(diagnostic.node == std::optional<std::size_t>{1});
    REQUIRE(document.set_node_field(1, "op", "distance"));
    CHECK(document.parse(diagnostic) != nullptr);
    CHECK_FALSE(diagnostic.node.has_value());

    REQUIRE(document.set_input_default(1, json::array({1, 2, 3})));
    CHECK(document.parse(diagnostic) == nullptr);
    CHECK(diagnostic.input == std::optional<std::string>{"reach"});
    CHECK_FALSE(diagnostic.node.has_value());
}

TEST_CASE("rig graph document: an undo or a redo selects the node the step was on")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    document.select(2);
    REQUIRE(document.move_node(2, 1));
    document.settle();
    CHECK(document.selection() == std::optional<std::size_t>{1});
    document.select(3);
    document.undo();
    CHECK(document.node(2)->at("type") == "aim");
    CHECK(document.selection() == std::optional<std::size_t>{2});
    document.redo();
    CHECK(document.node(1)->at("type") == "aim");
    CHECK(document.selection() == std::optional<std::size_t>{1});

    // Another node moved past the selected one: the selection follows the node it named.
    document.select(2);
    CHECK(document.node(2)->at("type") == "math");
    REQUIRE(document.move_node(1, 3));
    document.settle();
    CHECK(document.selection() == std::optional<std::size_t>{1});
    REQUIRE(document.move_node(3, 0));
    document.settle();
    CHECK(document.selection() == std::optional<std::size_t>{2});
    CHECK(document.node(2)->at("type") == "math");
    // Undone, the last move alone goes, and the selection is still on the same node.
    document.undo();
    CHECK(document.node(3)->at("type") == "aim");
    CHECK(document.selection() == std::optional<std::size_t>{1});
    CHECK(document.node(1)->at("type") == "math");

    // A removal undone selects the node again.
    REQUIRE(document.remove_node(1));
    document.settle();
    CHECK_FALSE(document.selection().has_value());
    document.undo();
    CHECK(document.selection() == std::optional<std::size_t>{1});
}

TEST_CASE("rig graph document: renaming an output renames the operands after it, and dangling reads are found")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    CHECK(document.dangling_operands().empty());

    CHECK_FALSE(document.rename_output(2, "aimed"));
    CHECK_FALSE(document.rename_output(0, "target"));
    CHECK_FALSE(document.rename_output(0, "shoulder"));
    REQUIRE(document.rename_output(0, "arm_root"));
    CHECK(document.node(0)->at("output") == "arm_root");
    CHECK(document.node(1)->at("b") == "$arm_root");
    // A node above it reading the same name is not renamed: it read nothing before either.
    REQUIRE(document.set_node_field(0, "weight", "$arm_root"));
    REQUIRE(document.rename_output(0, "shoulder"));
    CHECK(document.node(0)->at("weight") == "$arm_root");
    CHECK(document.node(1)->at("b") == "$shoulder");
    REQUIRE(document.set_node_field(0, "weight", nlohmann::ordered_json{}));
    editor::rig_graph_diagnostic diagnostic;
    CHECK(document.parse(diagnostic) != nullptr);

    // A node moved above the one whose output it reads, a step of its own.
    document.settle();
    REQUIRE(document.move_node(1, 0));
    std::vector<editor::rig_dangling_operand> dangling = document.dangling_operands();
    REQUIRE(dangling.size() == 1);
    CHECK(dangling[0].node == 0);
    CHECK(dangling[0].key == "b");
    CHECK(dangling[0].name == "shoulder");
    document.undo();
    CHECK(document.dangling_operands().empty());

    // A removed input, read by three nodes, one through an effector.
    REQUIRE(document.add_node("full_body").has_value());
    REQUIRE(document.set_node_field(4, "effectors", json::array({json{{"joint", "hand_r"}, {"target", "$target"}}})));
    REQUIRE(document.remove_input(0));
    dangling = document.dangling_operands();
    REQUIRE(dangling.size() == 4);
    CHECK(dangling[3].node == 4);
    CHECK(dangling[3].key == "effectors");
    CHECK(dangling[3].name == "target");
}

TEST_CASE("rig graph document: a JSON field's text is filled again when the field or the document changes")
{
    editor::rig_graph_document document;
    document.reset();
    build_pointer(document);
    REQUIRE(document.add_node("full_body").has_value());
    REQUIRE(document.set_node_field(4, "effectors", json::array({json{{"joint", "hand_r"}, {"target", "$target"}}})));
    document.settle();

    editor::rig_json_field_text field;
    CHECK(field.sync("4/effectors", document.revision(), document.node(4)->at("effectors")));
    CHECK(field.text.find("$target") != std::string::npos);
    // Typed into: kept while nothing changes.
    field.text = "[ { \"joint\": \"hand_l\", \"target\": \"$target\" } ]";
    CHECK_FALSE(field.sync("4/effectors", document.revision(), document.node(4)->at("effectors")));
    CHECK(field.text.find("hand_l") != std::string::npos);
    // The input renamed under it: filled again with the new name.
    REQUIRE(document.rename_input(0, "look"));
    CHECK(field.sync("4/effectors", document.revision(), document.node(4)->at("effectors")));
    CHECK(field.text.find("$look") != std::string::npos);
    CHECK(field.text.find("$target") == std::string::npos);
    // And again on undo.
    document.undo();
    CHECK(field.sync("4/effectors", document.revision(), document.node(4)->at("effectors")));
    CHECK(field.text.find("$target") != std::string::npos);
    // Long lists fit: the text grows as it needs.
    json colliders = json::array();
    for (int i = 0; i < 40; ++i)
    {
        colliders.push_back(json{{"joint", "spine"}, {"offset", json::array({0, i, 0})}, {"radius", 0.1}});
    }
    REQUIRE(document.set_node_field(4, "colliders", colliders));
    CHECK(field.sync("4/colliders", document.revision(), document.node(4)->at("colliders")));
    CHECK(json::parse(field.text) == colliders);
}
