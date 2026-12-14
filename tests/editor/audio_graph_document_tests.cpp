// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <alpha/config.hpp>
#include <assets/audio_graph.hpp>
#include <core/os/os.hpp>
#include <editor/audio_graph_document.hpp>
#include <tests/support/test_support.hpp>

// The engine reads and compiles audio graphs only with its audio.
#if ALPHA_WITH_AUDIO

namespace
{
    using json = nlohmann::ordered_json;

    // AlphaSamples' click, the graph the editor's rehearsal rebuilds.
    std::filesystem::path sample_click_path()
    {
        return std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" / "audio" / "graphs" /
               "click.audiograph.json";
    }

    assets::audio_graph parsed(const std::string& text)
    {
        std::string error;
        std::optional<assets::audio_graph> graph = assets::parse_audio_graph(text, "test.audiograph.json", error);
        REQUIRE_MESSAGE(graph.has_value(), error);
        return *graph;
    }
} // namespace

TEST_CASE("audio graph document: the node types are the engine's, with their inputs, outputs and settings")
{
    CHECK(editor::audio_graph_node_types().size() == 22);
    const editor::audio_graph_node_type* clip = editor::find_audio_graph_node_type("clip");
    REQUIRE(clip != nullptr);
    CHECK(clip->outputs.size() == 2);
    CHECK(clip->settings.size() == 3);
    const editor::audio_graph_node_type* output = editor::find_audio_graph_node_type("output");
    REQUIRE(output != nullptr);
    CHECK(output->outputs.empty());
    CHECK(editor::find_audio_graph_node_type("teleport") == nullptr);

    // Every type, added with each of its inputs set to its default and its first output feeding the graph's
    // output, is one the engine reads and compiles.
    for (const editor::audio_graph_node_type& type : editor::audio_graph_node_types())
    {
        editor::audio_graph_document document;
        document.reset();
        const std::string id = document.add_node(type.name, {0.0f, 0.0f}, "audio/probe.ogg");
        REQUIRE(!id.empty());
        for (const editor::audio_graph_input_spec& input : type.inputs)
        {
            CHECK(document.set_constant(id, input.name, input.fallback));
        }
        std::string error;
        CHECK_MESSAGE(assets::parse_audio_graph(document.text(), "probe.audiograph.json", error).has_value(),
                      std::string{type.name},
                      ": ",
                      error);
        if (type.outputs.empty())
        {
            continue;
        }
        const std::string output = type.outputs.size() == 1 ? std::string{} : std::string{type.outputs.front()};
        CHECK_MESSAGE(document.connect("out", "in", {id, output}), std::string{type.name});
        editor::audio_graph_diagnostic diagnostic;
        CHECK_MESSAGE(document.compile("probe.audiograph.json", diagnostic).has_value(),
                      std::string{type.name},
                      ": ",
                      diagnostic.message);
    }
}

TEST_CASE("audio graph document: nodes are added, connected, renamed and removed with their connections")
{
    editor::audio_graph_document document;
    document.reset();
    CHECK(document.node_ids() == std::vector<std::string>{"out"});
    CHECK(document.node_type("out") == "output");
    const std::string tone = document.add_node("sine", {10.0f, 20.0f});
    CHECK(tone == "sine");
    CHECK(document.selection() == tone);
    CHECK(document.position(tone).x == 10.0f);
    CHECK(document.position(tone).y == 20.0f);
    CHECK(document.add_node("sine", {0.0f, 0.0f}) == "sine_2");
    CHECK(document.add_node("bogus", {0.0f, 0.0f}).empty());
    const std::string speed = document.add_node("parameter", {0.0f, 0.0f});
    CHECK(document.node(speed)->at("name") == "parameter");

    CHECK(document.connect("out", "in", {tone, {}}));
    CHECK(document.connect(tone, "frequency", {speed, {}}));
    CHECK(document.input("out", "in") == json{{"from", "sine"}});
    CHECK_FALSE(document.connect(tone, "cutoff", {speed, {}}));
    CHECK_FALSE(document.connect(tone, "frequency", {"nobody", {}}));
    CHECK_FALSE(document.connect(tone, "frequency", {"out", {}}));

    // A clip has two outputs, which an input names.
    const std::string player = document.add_node("clip", {0.0f, 0.0f}, "audio/engine/idle.ogg");
    CHECK(document.node(player)->at("clip") == "audio/engine/idle.ogg");
    CHECK_FALSE(document.connect("out", "left", {player, {}}));
    CHECK_FALSE(document.connect("out", "left", {player, "middle"}));
    CHECK(document.connect("out", "left", {player, "left"}));
    CHECK(document.input("out", "left") == json{{"from", "clip"}, {"output", "left"}});

    // Constants are written as the numbers they are.
    CHECK(document.set_constant(tone, "amplitude", 0.002f));
    CHECK(document.input(tone, "amplitude").dump() == "0.002");
    CHECK(document.clear_input(tone, "amplitude"));
    CHECK(document.input(tone, "amplitude").is_null());

    std::string error;
    CHECK(document.rename_node(tone, "voice", error));
    CHECK(document.input("out", "in") == json{{"from", "voice"}});
    CHECK(document.selection() == player);
    CHECK_FALSE(document.rename_node("voice", "out", error));
    CHECK_FALSE(document.rename_node("voice", "", error));

    CHECK(document.set_setting(speed, "name", "speed"));
    CHECK(document.set_setting(speed, "max", 30));
    CHECK_FALSE(document.set_setting(speed, "max", "fast"));
    CHECK_FALSE(document.set_setting(speed, "clip", "a.ogg"));
    CHECK(document.set_setting(player, "loop", true));
    CHECK_FALSE(document.set_setting(player, "loop", 1));
    CHECK(document.clear_setting(player, "loop"));
    CHECK_FALSE(document.clear_setting(player, "type"));

    // Removed, a node takes every connection from it along.
    CHECK(document.remove_node(speed));
    CHECK(document.input("voice", "frequency").is_null());
    CHECK(document.node(speed) == nullptr);

    const std::vector<editor::audio_graph_parameter_info> none = document.parameters();
    CHECK(none.empty());
    document.add_node("trigger", {0.0f, 0.0f});
    CHECK(document.triggers() == std::vector<std::string>{"trigger"});
}

TEST_CASE("audio graph document: a cycle is refused unless a delay is on it")
{
    editor::audio_graph_document document;
    document.reset();
    const std::string a = document.add_node("gain", {0.0f, 0.0f});
    const std::string b = document.add_node("gain", {0.0f, 0.0f});
    CHECK(document.connect(b, "in", {a, {}}));
    CHECK_FALSE(document.connect(a, "in", {b, {}}));
    CHECK_FALSE(document.connect(a, "gain", {a, {}}));
    // A refusal says why.
    std::string refusal;
    CHECK_FALSE(document.connect(a, "in", {b, {}}, &refusal));
    CHECK(refusal.find("cycle") != std::string::npos);
    CHECK_FALSE(document.connect(a, "volume", {b, {}}, &refusal));
    CHECK(refusal.find("has no input 'volume'") != std::string::npos);
    CHECK_FALSE(document.connect(a, "in", {"out", {}}, &refusal));
    CHECK(refusal.find("has no output") != std::string::npos);

    // An echo: a delay fed from the mix it feeds.
    const std::string echo = document.add_node("delay", {0.0f, 0.0f});
    const std::string sum = document.add_node("mix", {0.0f, 0.0f});
    CHECK(document.connect(sum, "in1", {echo, {}}));
    CHECK(document.connect(echo, "in", {sum, {}}));
    CHECK(document.connect("out", "in", {sum, {}}));
    editor::audio_graph_diagnostic diagnostic;
    CHECK(document.compile("echo.audiograph.json", diagnostic).has_value());
    CHECK(diagnostic.message.empty());

    // A delay's time is read with the delay, so the mix it feeds cannot set it: the engine refuses that cycle too.
    CHECK_FALSE(document.connect(echo, "time", {sum, {}}));
    json looped = json::parse(document.text());
    for (json& entry : looped["nodes"])
    {
        if (entry["id"] == echo)
        {
            entry["inputs"]["time"] = json{{"from", sum}};
        }
    }
    std::string error;
    const std::optional<assets::audio_graph> graph =
        assets::parse_audio_graph(looped.dump(), "looped.audiograph.json", error);
    REQUIRE_MESSAGE(graph.has_value(), error);
    CHECK_FALSE(assets::compile_audio_graph(*graph, error).has_value());
    CHECK(error.find("cycle") != std::string::npos);
}

TEST_CASE("audio graph document: the compile's error names the node at fault")
{
    editor::audio_graph_document document;
    document.reset();
    editor::audio_graph_diagnostic diagnostic;
    CHECK_FALSE(document.compile("silent.audiograph.json", diagnostic).has_value());
    CHECK(diagnostic.node == "out");

    const std::string first = document.add_node("parameter", {0.0f, 0.0f});
    const std::string second = document.add_node("parameter", {0.0f, 0.0f});
    CHECK(document.set_setting(second, "name", "parameter"));
    CHECK(document.connect("out", "in", {first, {}}));
    CHECK_FALSE(document.compile("twins.audiograph.json", diagnostic).has_value());
    CHECK(diagnostic.node == second);
    CHECK(diagnostic.message.find("names the parameter") != std::string::npos);

    CHECK(document.set_setting(second, "name", "other"));
    CHECK(document.compile("fixed.audiograph.json", diagnostic).has_value());

    const std::string player = document.add_node("clip", {0.0f, 0.0f});
    CHECK_FALSE(document.compile("unnamed.audiograph.json", diagnostic).has_value());
    CHECK(diagnostic.node == player);
    CHECK(diagnostic.message.find("names no clip") != std::string::npos);

    const editor::audio_graph_diagnostic pair =
        editor::diagnose_audio_graph_error("the nodes 'left' and 'right' are both outputs");
    CHECK(pair.node == "left");
}

TEST_CASE("audio graph document: every edit undoes and redoes, a held edit as one step")
{
    editor::audio_graph_document document;
    document.reset();
    CHECK_FALSE(document.can_undo());
    CHECK_FALSE(document.is_dirty());
    const std::string tone = document.add_node("sine", {0.0f, 0.0f});
    document.settle();
    const std::string before_drag = document.text();
    for (int step = 1; step <= 10; ++step)
    {
        CHECK(document.move_node(tone, {static_cast<float>(step), 0.0f}));
    }
    document.settle();
    CHECK(document.is_dirty());
    document.undo();
    CHECK(document.text() == before_drag);
    document.undo();
    CHECK(document.node(tone) == nullptr);
    CHECK(document.selection() == "");
    CHECK_FALSE(document.is_dirty());
    document.redo();
    document.redo();
    CHECK(document.position(tone).x == 10.0f);
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("audio graph document: the click built through the edits is the samples' click, and saves and reopens")
{
    editor::audio_graph_document document;
    const std::vector<std::string> texts = editor::build_click_audio_graph(document);
    REQUIRE(texts.size() == 10);
    for (std::size_t index = texts.size() - 1; index > 0; --index)
    {
        document.undo();
        CHECK(document.text() == texts[index - 1]);
    }
    for (std::size_t index = 1; index < texts.size(); ++index)
    {
        document.redo();
        CHECK(document.text() == texts[index]);
    }
    editor::audio_graph_diagnostic diagnostic;
    const std::optional<core::audio_graph_program> program = document.compile("click.audiograph.json", diagnostic);
    REQUIRE_MESSAGE(program.has_value(), diagnostic.message);
    CHECK(program->parameter_index("pitch") == 0);
    CHECK(program->trigger_index("click") == 0);
    REQUIRE(document.parameters().size() == 1);
    CHECK(document.parameters()[0].name == "pitch");
    CHECK(document.parameters()[0].initial == 1200.0f);
    CHECK(document.parameters()[0].max == 4000.0f);
    CHECK(document.triggers() == std::vector<std::string>{"click"});

    const std::string sample = tests::read_file(sample_click_path());
    REQUIRE_MESSAGE(!sample.empty(), "the samples' click is missing: ", sample_click_path().string());
    CHECK(editor::same_audio_graph(parsed(document.text()), parsed(sample)));

    tests::temporary_directory directory;
    const std::string path = core::os::path_to_utf8(directory.path() / "click.audiograph.json");
    std::string error;
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "click.json"), error));
    REQUIRE_MESSAGE(document.save_as(path, error), error);
    CHECK_FALSE(document.is_dirty());
    const assets::audio_graph saved = parsed(tests::read_file(directory.path() / "click.audiograph.json"));
    CHECK(editor::same_audio_graph(saved, parsed(document.text())));
    std::string compile_error;
    CHECK(assets::compile_audio_graph(saved, compile_error).has_value());

    editor::audio_graph_document reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.text() == document.text());
    CHECK(reopened.position("tone").x == document.position("tone").x);
    CHECK_FALSE(reopened.is_dirty());
}

TEST_CASE("audio graph document: the revision keeps counting across a reset and the files opened in turn")
{
    tests::temporary_directory directory;
    const std::string source = tests::read_file(sample_click_path());
    REQUIRE(!source.empty());
    (void)directory.write_file("first.audiograph.json", source);
    (void)directory.write_file("second.audiograph.json", source);

    editor::audio_graph_document document;
    std::string error;
    REQUIRE_MESSAGE(document.open(core::os::path_to_utf8(directory.path() / "first.audiograph.json"), error), error);
    const std::size_t first = document.revision();
    REQUIRE_MESSAGE(document.open(core::os::path_to_utf8(directory.path() / "second.audiograph.json"), error), error);
    const std::size_t second = document.revision();
    CHECK(second > first);
    document.reset();
    CHECK(document.revision() > second);
}

TEST_CASE("audio graph document: a move to where a node already is is no edit")
{
    editor::audio_graph_document document;
    document.reset();
    const std::string tone = document.add_node("sine", {10.0f, 20.0f});
    document.settle();
    const std::size_t revision = document.revision();
    CHECK_FALSE(document.move_node(tone, {10.0f, 20.0f}));
    CHECK(document.revision() == revision);
    CHECK(document.move_node(tone, {30.0f, 20.0f}));
    document.settle();
    document.undo();
    CHECK(document.position(tone).x == 10.0f);
}

TEST_CASE("audio graph document: a graph opens with the fields the editor does not know, and saves them")
{
    tests::temporary_directory directory;
    const std::filesystem::path file = directory.path() / "wind.audiograph.json";
    const std::string source = tests::read_file(std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" /
                                                "audio" / "graphs" / "wind.audiograph.json");
    REQUIRE(!source.empty());
    json graph = json::parse(source);
    graph["editor"] = json{{"zoom", 2}};
    graph["nodes"][0]["editor"] = json{{"position", {5, 6}}, {"note", "the gust"}};
    (void)directory.write_file("wind.audiograph.json", graph.dump(2));

    editor::audio_graph_document document;
    std::string error;
    REQUIRE_MESSAGE(document.open(core::os::path_to_utf8(file), error), error);
    CHECK(document.position("strength").x == 5.0f);
    CHECK(document.parameters().size() == 1);
    CHECK(document.move_node("strength", {7.0f, 8.0f}));
    REQUIRE_MESSAGE(document.save(error), error);
    const json saved = json::parse(tests::read_file(file));
    CHECK(saved["editor"]["zoom"] == 2);
    CHECK(saved["nodes"][0]["editor"]["note"] == "the gust");
    CHECK(editor::same_audio_graph(parsed(saved.dump()), parsed(source)));

    editor::audio_graph_document other;
    CHECK_FALSE(other.open(core::os::path_to_utf8(directory.path() / "missing.audiograph.json"), error));
    (void)directory.write_file("not.audiograph.json", R"({"format": "alphaengine.sound"})");
    CHECK_FALSE(other.open(core::os::path_to_utf8(directory.path() / "not.audiograph.json"), error));
}

#endif // ALPHA_WITH_AUDIO
