// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <map>
#include <optional>
#include <string>
#include <vector>

#include <core/string_id.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_view_models.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/ui/document.hpp>
#include <runtime/node.hpp>
#include <runtime/reflection.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/ui_binding.hpp>
#include <runtime/ui_instance.hpp>

namespace
{
    namespace ui = rendering_engine::ui;

    // A model of fixed values by path, its objects and collections named by the paths under them, as a script's
    // table would hold: settings.volume, settings.muted, title, and a party of two members.
    class map_model final : public runtime::ui_view_model
    {
    public:
        map_model()
        {
            m_values["settings.volume"] = 0.5;
            m_values["settings.muted"] = false;
            m_values["title"] = std::string{"Inn"};
            m_values["party.1.name"] = std::string{"Knight"};
            m_values["party.1.level"] = 3.0;
            m_values["party.2.name"] = std::string{"Mage"};
            m_values["party.2.level"] = 5.0;
        }

        std::optional<runtime::ui_value> get(std::string_view path) const override
        {
            const auto found = m_values.find(std::string{path});
            return found != m_values.end() ? std::optional<runtime::ui_value>{found->second} : std::nullopt;
        }

        bool set(std::string_view /*path*/, const runtime::ui_value& /*value*/) override
        {
            return false;
        }

        std::optional<std::size_t> count(std::string_view path) const override
        {
            // As a script's table counts its elements, an object of named fields counts none.
            if (path == "settings")
            {
                return std::size_t{0};
            }
            return path == "party" ? std::optional<std::size_t>{2} : std::nullopt;
        }

        std::vector<std::string> fields(std::string_view path) const override
        {
            if (path.empty())
            {
                return {"party", "settings", "title"};
            }
            if (path == "settings")
            {
                return {"muted", "volume"};
            }
            if (path == "party")
            {
                return {"1", "2"};
            }
            if (path == "party.1" || path == "party.2")
            {
                return {"level", "name"};
            }
            return {};
        }

    private:
        std::map<std::string, runtime::ui_value> m_values;
    };

    struct sample_settings
    {
        float volume{0.25f};
        bool muted{true};
        std::string player{"Ada"};
    };

    struct material_part
    {
        float roughness{0.5f};
    };

    ui::document parse(const char* text)
    {
        std::string error;
        std::optional<ui::document> doc = ui::parse_document(text, error);
        INFO(error);
        REQUIRE(doc.has_value());
        return std::move(*doc);
    }
} // namespace

TEST_CASE("ui view models: a model's fields listed to bind, depth first, with their kinds and values")
{
    const map_model model;
    const std::vector<editor::model_field> fields = editor::list_model_fields(model);
    REQUIRE(fields.size() == 5);
    CHECK(fields[0].path == "party");
    CHECK(fields[0].kind == editor::model_value::collection);
    CHECK(fields[1].path == "settings");
    CHECK(fields[1].kind == editor::model_value::object);
    CHECK(fields[2].path == "settings.muted");
    CHECK(fields[2].kind == editor::model_value::flag);
    CHECK(fields[2].value == "false");
    CHECK(fields[2].depth == 1);
    CHECK(fields[3].path == "settings.volume");
    CHECK(fields[3].kind == editor::model_value::number);
    CHECK(fields[4].path == "title");
    CHECK(fields[4].value == "Inn");

    // A collection's rows bind into its first element.
    const std::vector<editor::model_field> row = editor::list_model_fields(model, editor::element_root("party"));
    REQUIRE(row.size() == 2);
    CHECK(row[0].path == "party.1.level");
    CHECK(row[1].path == "party.1.name");

    // Only one object deep.
    CHECK(editor::list_model_fields(model, {}, 1).size() == 3);

    CHECK(editor::property_accepts("text", editor::model_value::number));
    CHECK(editor::property_accepts("value", editor::model_value::flag));
    CHECK(editor::property_accepts("visible", editor::model_value::number));
    CHECK_FALSE(editor::property_accepts("visible", editor::model_value::text));
    CHECK(editor::property_accepts("items", editor::model_value::collection));
    CHECK_FALSE(editor::property_accepts("items", editor::model_value::object));
    CHECK_FALSE(editor::property_accepts("text", editor::model_value::object));
}

TEST_CASE("ui view models: the bindings a model would not apply, a row's checked against its first element")
{
    const map_model model;
    const ui::document doc = parse(R"({ "format": "alphaengine.ui", "version": 2, "widgets": [
        { "name": "volume", "type": "slider", "bind": { "value": "settings.volume" } },
        { "name": "title", "type": "label", "bind": { "text": "title", "visible": "title" } },
        { "name": "lost", "type": "label", "bind": { "text": "settings.missing" } },
        { "name": "party", "type": "group", "bind": { "items": "party" }, "children": [
            { "name": "member", "type": "label", "bind": { "text": "name", "visible": "rank" } } ] },
        { "name": "wrong", "type": "group", "bind": { "items": "settings" } } ] })");
    const std::vector<editor::binding_problem> problems = editor::binding_problems(doc, model);
    REQUIRE(problems.size() == 4);
    CHECK(problems[0].widget == "title");
    CHECK(problems[0].property == "visible");
    CHECK(problems[0].reason == "it holds text, which visible does not take");
    CHECK(problems[1].widget == "lost");
    CHECK(problems[1].reason == "the view model lacks it");
    CHECK(problems[2].widget == "member");
    CHECK(problems[2].path == "party.1.rank");
    CHECK(problems[3].widget == "wrong");
    CHECK(problems[3].reason == "it holds an object, which items does not take");
}

TEST_CASE("ui view models: a binding picked from a model's fields in a row is relative to its element, and saves")
{
    const map_model model;
    editor::ui_designer design;
    std::string error;
    design.add_widget(ui::widget_kind::group);
    ui::widget_binding items;
    items.property = "items";
    items.path = "party";
    REQUIRE(design.set_binding(0, items, error));
    design.add_widget(ui::widget_kind::label);
    REQUIRE(design.selection() == editor::widget_path{0, 0});

    // The top level binds from the model's root; the row's label from the first element, its paths relative.
    CHECK(editor::binding_row_root(design.doc(), editor::widget_path{0}).empty());
    const std::string row_root = editor::binding_row_root(design.doc(), design.selection());
    CHECK(row_root == "party.1.");
    const std::vector<editor::model_field> top = editor::binding_choices(model, "items", "");
    REQUIRE(top.size() == 1);
    CHECK(top[0].path == "party");
    const std::vector<editor::model_field> choices = editor::binding_choices(model, "text", row_root);
    REQUIRE(choices.size() == 2);
    CHECK(choices[0].path == "level");
    CHECK(choices[1].path == "name");
    CHECK(editor::binding_choices(model, "items", row_root).empty());

    // The path picked is the binding's, which the document saves and reads back, and the model finds no binding
    // it would not apply.
    ui::widget_binding text;
    text.property = "text";
    text.path = choices[1].path;
    REQUIRE(design.set_binding(0, text, error));
    const ui::document reread = parse(ui::serialize_document(design.doc()).c_str());
    REQUIRE(reread.widgets.size() == 1);
    REQUIRE(reread.widgets[0].children.size() == 1);
    REQUIRE(reread.widgets[0].children[0].bindings.size() == 1);
    CHECK(reread.widgets[0].children[0].bindings[0].path == "name");
    CHECK(reread.widgets[0].bindings[0].path == "party");
    CHECK(editor::binding_problems(reread, model).empty());

    // Under rows whose collection the model lacks, nothing more is reported than the collection itself.
    const ui::document lost = parse(R"({ "format": "alphaengine.ui", "version": 2, "widgets": [
        { "name": "lost", "type": "group", "bind": { "items": "missing" }, "children": [
            { "name": "row", "type": "label", "bind": { "text": "name" } } ] } ] })");
    const std::vector<editor::binding_problem> problems = editor::binding_problems(lost, model);
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].widget == "lost");
}

TEST_CASE("ui view models: a registered object type made into a sample model, and a document's live instances")
{
    runtime::type_registry registry;
    registry.register_object<sample_settings>("sample_settings")
        .field("volume", &sample_settings::volume)
        .field("muted", &sample_settings::muted)
        .field("player", &sample_settings::player);
    // The engine's own object types, parts of its components, are not offered.
    registry.register_object<material_part>("standard").field("roughness", &material_part::roughness);
    CHECK(editor::view_model_types(registry) == std::vector<std::string>{"sample_settings"});
    CHECK_FALSE(editor::make_sample_model(registry, "nowhere").has_value());

    const std::optional<editor::sample_model> sample = editor::make_sample_model(registry, "sample_settings");
    REQUIRE(sample.has_value());
    const std::vector<editor::model_field> fields = editor::list_model_fields(*sample->model);
    REQUIRE(fields.size() == 3);
    CHECK(fields[0].path == "volume");
    CHECK(fields[0].value == "0.25");
    CHECK(fields[1].kind == editor::model_value::flag);
    CHECK(fields[2].value == "Ada");

    // The live instances of a document, by the path it was read from.
    rendering_engine::render_world world;
    runtime::scene_manager scenes{world};
    scenes.init();
    runtime::scene& level = scenes.load("level", runtime::load_mode::single);
    const ui::document doc = parse(R"({ "format": "alphaengine.ui", "version": 2, "widgets": [
        { "name": "title", "type": "label" } ] })");
    runtime::ui_instantiate_options options;
    options.source = "ui/menu.ui.json";
    runtime::instantiate_ui(level, &level.create_node(core::string_id{"a"}), doc, options);
    runtime::instantiate_ui(level, &level.create_node(core::string_id{"b"}), doc, options);
    options.source = "ui/other.ui.json";
    runtime::instantiate_ui(level, &level.create_node(core::string_id{"c"}), doc, options);
    CHECK(editor::live_documents(scenes, "ui/menu.ui.json").size() == 2);
    CHECK(editor::live_documents(scenes, "ui/other.ui.json").size() == 1);
    CHECK(editor::live_documents(scenes, "ui/none.ui.json").empty());
    scenes.quit();
}
