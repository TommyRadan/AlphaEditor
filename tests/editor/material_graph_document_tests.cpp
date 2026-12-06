// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <assets/material_graph.hpp>
#include <core/os/os.hpp>
#include <editor/material_graph_document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;

    // The engine's reference graph of the standard material, whose spheres CI holds to the standard material's
    // pixel for pixel.
    std::string reference_standard_graph()
    {
        const std::filesystem::path path = std::filesystem::path{ALPHAEDITOR_TEST_ENGINE_DIR} / "tests" / "consumer" /
                                           "native_game" / "content" / "shaders" / "consumer" /
                                           "standard.matgraph.json";
        const std::string text = tests::read_file(path);
        REQUIRE_MESSAGE(!text.empty(), "the engine's reference graph is missing: ", path.string());
        return text;
    }

    editor::material_graph_reference ref(std::string node, std::string swizzle = {})
    {
        return editor::material_graph_reference{std::move(node), std::move(swizzle)};
    }
} // namespace

TEST_CASE("material graph document: the node types are the engine's, with their inputs and fields")
{
    CHECK(editor::material_graph_node_types().size() == 35);
    const editor::material_graph_node_type* texture = editor::find_material_graph_node_type("texture");
    REQUIRE(texture != nullptr);
    CHECK(texture->inputs.size() == 2);
    CHECK(texture->required_inputs == 0);
    CHECK(texture->fields.size() == 3);
    const editor::material_graph_node_type* lerp = editor::find_material_graph_node_type("lerp");
    REQUIRE(lerp != nullptr);
    CHECK(lerp->required_inputs == 3);
    CHECK(editor::find_material_graph_node_type("teleport") == nullptr);
    CHECK(editor::material_graph_outputs().size() == 7);

    // Every type, added alone and fed constants, is one the engine knows.
    for (const editor::material_graph_node_type& type : editor::material_graph_node_types())
    {
        editor::material_graph_document document;
        document.reset("probe");
        const std::string id = document.add_node(type.name, {0.0f, 0.0f});
        REQUIRE(!id.empty());
        editor::material_graph_diagnostic diagnostic;
        (void)document.generate("probe.matgraph.json", diagnostic);
        CHECK_MESSAGE(diagnostic.message.find("unknown type") == std::string::npos, diagnostic.message);
    }
}

TEST_CASE("material graph document: nodes are added, connected, renamed and removed with their references")
{
    editor::material_graph_document document;
    document.reset("rusty");
    CHECK(document.name() == "rusty");
    const std::string tint = document.add_node("parameter", {10.0f, 20.0f});
    CHECK(tint == "parameter");
    CHECK(document.selection() == tint);
    CHECK(document.position(tint).x == 10.0f);
    CHECK(document.position(tint).y == 20.0f);
    CHECK(document.add_node("parameter", {0.0f, 0.0f}) == "parameter_2");
    CHECK(document.add_node("bogus", {0.0f, 0.0f}).empty());

    const std::string uv = document.add_node("uv", {0.0f, 0.0f});
    const std::string scale = document.add_node("multiply", {0.0f, 0.0f});
    CHECK(document.connect(scale, "a", ref(uv, "x")));
    CHECK(document.connect(scale, "b", ref(tint)));
    CHECK_FALSE(document.connect(scale, "t", ref(uv)));
    CHECK_FALSE(document.connect(scale, "a", ref(scale)));
    CHECK_FALSE(document.connect(scale, "a", ref("missing")));
    CHECK(document.input(scale, "a") == json("uv.x"));
    CHECK(document.connect_output("roughness", ref(scale)));
    CHECK_FALSE(document.connect_output("sparkle", ref(scale)));

    // A cycle is refused.
    const std::string after = document.add_node("one_minus", {0.0f, 0.0f});
    CHECK(document.connect(after, "x", ref(scale)));
    CHECK(document.depends_on(after, uv));
    CHECK_FALSE(document.connect(scale, "a", ref(after)));

    std::string error;
    CHECK(document.rename_node(uv, "coordinates", error));
    CHECK(document.input(scale, "a") == json("coordinates.x"));
    CHECK_FALSE(document.rename_node("coordinates", "parameter", error));
    CHECK_FALSE(document.rename_node("coordinates", "1st", error));

    CHECK(document.set_input_literal(scale, "b", json::array({1, 2})));
    CHECK_FALSE(document.set_input_literal(scale, "b", json::array({1})));
    CHECK(document.clear_input(scale, "b"));
    CHECK(document.input(scale, "b").is_null());

    CHECK(document.remove_node(scale));
    CHECK(document.output("roughness").is_null());
    CHECK(document.input(after, "x").is_null());
    CHECK(document.node(scale) == nullptr);
}

TEST_CASE("material graph document: every edit undoes and redoes, and a continuous one is one step")
{
    editor::material_graph_document document;
    document.reset();
    const std::size_t opened = document.revision();
    const std::string node = document.add_node("constant", {0.0f, 0.0f});
    document.settle();
    CHECK(document.revision() != opened);
    for (int frame = 1; frame <= 10; ++frame)
    {
        CHECK(document.move_node(node, {static_cast<float>(frame), 0.0f}));
    }
    document.settle();
    CHECK(document.position(node).x == 10.0f);
    document.undo();
    CHECK(document.position(node).x == 0.0f);
    document.undo();
    CHECK(document.node(node) == nullptr);
    CHECK(document.selection().empty());
    CHECK_FALSE(document.can_undo());
    document.redo();
    document.redo();
    CHECK(document.position(node).x == 10.0f);
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("material graph document: the generator's errors name the node or output at fault")
{
    const editor::material_graph_diagnostic node =
        editor::diagnose_material_graph_error("node 'rough' has no input 'b'");
    CHECK(node.node == "rough");
    CHECK(node.output.empty());
    const editor::material_graph_diagnostic output =
        editor::diagnose_material_graph_error("the output 'roughness' takes a float, not the float3 of 'tint'");
    CHECK(output.output == "roughness");
    CHECK(output.node.empty());
    CHECK(editor::diagnose_material_graph_error("its nodes are not an array").node.empty());

    editor::material_graph_document document;
    document.reset("broken");
    const std::string sum = document.add_node("add", {0.0f, 0.0f});
    CHECK(document.set_input_literal(sum, "a", 1.0));
    CHECK(document.connect_output("roughness", ref(sum)));
    editor::material_graph_diagnostic diagnostic;
    CHECK_FALSE(document.generate("broken.matgraph.json", diagnostic).has_value());
    CHECK(diagnostic.node == sum);
    CHECK(diagnostic.message.find("'b'") != std::string::npos);

    CHECK(document.set_input_literal(sum, "b", 2.0));
    CHECK(document.generate("broken.matgraph.json", diagnostic).has_value());
    CHECK(diagnostic.message.empty());
}

TEST_CASE("material graph document: a graph built from empty reproduces the engine's standard material graph")
{
    editor::material_graph_document document;
    document.reset("consumer_standard");
    editor::build_standard_material_graph(document);
    editor::material_graph_diagnostic diagnostic;
    const std::optional<assets::material_graph_shader> built =
        document.generate("consumer/standard.matgraph.json", diagnostic);
    REQUIRE_MESSAGE(built.has_value(), diagnostic.message);

    std::string error;
    const std::optional<assets::material_graph_shader> reference =
        assets::generate_material_graph(reference_standard_graph(), "consumer/standard.matgraph.json", error);
    REQUIRE_MESSAGE(reference.has_value(), error);
    CHECK(built->source == reference->source);
    CHECK(built->parameters.size() == reference->parameters.size());
    CHECK(built->textures.size() == reference->textures.size());
    CHECK(built->keywords == reference->keywords);
}

TEST_CASE("material graph document: a graph saves, reopens as it was, keeps what it does not know, and is clean")
{
    const tests::temporary_directory directory;
    const std::string path = core::os::path_to_utf8(directory.path() / "rust.matgraph.json");

    editor::material_graph_document document;
    document.reset("rust");
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "rust.json"), error));
    editor::build_standard_material_graph(document);
    // The tools' own field, which the engine leaves alone, survives the round trip.
    document.modify()["editor"] = json{{"zoom", 1.5}};
    document.settle();
    REQUIRE(document.save_as(path, error));
    CHECK_FALSE(document.is_dirty());

    editor::material_graph_document reopened;
    REQUIRE(reopened.open(path, error));
    CHECK(reopened.text() == document.text());
    CHECK(reopened.graph()["editor"]["zoom"] == 1.5);
    CHECK(reopened.position("glow").x == document.position("glow").x);
    CHECK_FALSE(reopened.is_dirty());
    CHECK_FALSE(reopened.can_undo());

    // The engine reads the saved file as it is, the editor's fields and all.
    const std::optional<assets::material_graph_shader> loaded =
        assets::generate_material_graph(tests::read_file(path), "rust.matgraph.json", error);
    CHECK_MESSAGE(loaded.has_value(), error);

    const std::string other = core::os::path_to_utf8(directory.path() / "other.json");
    CHECK(directory.write_file("other.json", R"({"format": "alphaengine.project"})").string().size() > 0);
    CHECK_FALSE(reopened.open(other, error));
    CHECK(error.find("not a material graph") != std::string::npos);
    CHECK(reopened.name() == "rust");
}
