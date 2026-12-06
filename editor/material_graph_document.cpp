// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/material_graph_document.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        constexpr std::array<std::string_view, 0> k_no_inputs{};
        constexpr std::array<std::string_view, 2> k_texture_inputs{"uv", "direction"};
        constexpr std::array<std::string_view, 2> k_binary_inputs{"a", "b"};
        constexpr std::array<std::string_view, 3> k_lerp_inputs{"a", "b", "t"};
        constexpr std::array<std::string_view, 3> k_clamp_inputs{"x", "min", "max"};
        constexpr std::array<std::string_view, 1> k_unary_inputs{"x"};
        constexpr std::array<std::string_view, 4> k_combine_inputs{"x", "y", "z", "w"};
        constexpr std::array<std::string_view, 2> k_switch_inputs{"on", "off"};
        constexpr std::array<std::string_view, 1> k_normal_inputs{"normal"};

        constexpr std::array<std::string_view, 4> k_value_types{"float", "float2", "float3", "float4"};
        constexpr std::array<std::string_view, 2> k_dimensions{"2d", "cube"};

        constexpr std::array<material_graph_field, 0> k_no_fields{};
        constexpr std::array<material_graph_field, 1> k_constant_fields{
            material_graph_field{"value", material_graph_field_kind::literal, {}, true}};
        constexpr std::array<material_graph_field, 3> k_parameter_fields{
            material_graph_field{"name", material_graph_field_kind::name, {}, true},
            material_graph_field{"value_type", material_graph_field_kind::choice, k_value_types, true},
            material_graph_field{"default", material_graph_field_kind::literal, {}, false}};
        constexpr std::array<material_graph_field, 3> k_texture_fields{
            material_graph_field{"slot", material_graph_field_kind::name, {}, true},
            material_graph_field{"dimension", material_graph_field_kind::choice, k_dimensions, false},
            material_graph_field{"keyword", material_graph_field_kind::keyword, {}, false}};
        constexpr std::array<material_graph_field, 1> k_switch_fields{
            material_graph_field{"keyword", material_graph_field_kind::keyword, {}, true}};

        constexpr material_graph_node_type input_node(std::string_view name)
        {
            return {name, "Inputs", k_no_inputs, 0, k_no_fields};
        }

        constexpr material_graph_node_type
        math_node(std::string_view name, std::span<const std::string_view> inputs, std::size_t required)
        {
            return {name, "Math", inputs, required, k_no_fields};
        }

        // The engine's node types (assets/material_graph.hpp), in menu order.
        constexpr std::array<material_graph_node_type, 35> k_node_types{
            input_node("uv"),
            input_node("world_position"),
            input_node("world_normal"),
            input_node("view_direction"),
            input_node("camera_position"),
            input_node("time"),
            input_node("instance_tint"),
            material_graph_node_type{"constant", "Values", k_no_inputs, 0, k_constant_fields},
            material_graph_node_type{"parameter", "Values", k_no_inputs, 0, k_parameter_fields},
            material_graph_node_type{"texture", "Values", k_texture_inputs, 0, k_texture_fields},
            math_node("add", k_binary_inputs, 2),
            math_node("subtract", k_binary_inputs, 2),
            math_node("multiply", k_binary_inputs, 2),
            math_node("divide", k_binary_inputs, 2),
            math_node("min", k_binary_inputs, 2),
            math_node("max", k_binary_inputs, 2),
            math_node("power", k_binary_inputs, 2),
            math_node("dot", k_binary_inputs, 2),
            math_node("cross", k_binary_inputs, 2),
            math_node("lerp", k_lerp_inputs, 3),
            math_node("clamp", k_clamp_inputs, 3),
            math_node("one_minus", k_unary_inputs, 1),
            math_node("negate", k_unary_inputs, 1),
            math_node("saturate", k_unary_inputs, 1),
            math_node("abs", k_unary_inputs, 1),
            math_node("sqrt", k_unary_inputs, 1),
            math_node("floor", k_unary_inputs, 1),
            math_node("frac", k_unary_inputs, 1),
            math_node("sin", k_unary_inputs, 1),
            math_node("cos", k_unary_inputs, 1),
            math_node("normalize", k_unary_inputs, 1),
            math_node("length", k_unary_inputs, 1),
            math_node("combine", k_combine_inputs, 2),
            material_graph_node_type{"keyword_switch", "Logic", k_switch_inputs, 2, k_switch_fields},
            material_graph_node_type{"normal_map", "Surface", k_normal_inputs, 1, k_no_fields},
        };

        constexpr std::array<std::string_view, 7> k_outputs{
            "base_color", "opacity", "metalness", "roughness", "normal", "emissive", "occlusion"};

        bool identifier(std::string_view name)
        {
            if (name.empty() || name.size() > 64 ||
                (std::isalpha(static_cast<unsigned char>(name.front())) == 0 && name.front() != '_'))
            {
                return false;
            }
            return std::all_of(name.begin(),
                               name.end(),
                               [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; });
        }

        bool literal(const json& value)
        {
            if (value.is_number())
            {
                return true;
            }
            return value.is_array() && value.size() >= 2 && value.size() <= 4 &&
                   std::all_of(value.begin(), value.end(), [](const json& component) { return component.is_number(); });
        }

        // The node an input or an output names, or empty.
        std::string referenced_node(const json& value)
        {
            const std::optional<material_graph_reference> reference = parse_material_graph_reference(value);
            return reference ? reference->node : std::string{};
        }

        // The text between the quotes after @p prefix in @p text, or empty.
        std::string quoted_after(std::string_view text, std::string_view prefix)
        {
            const std::size_t at = text.find(prefix);
            if (at == std::string_view::npos)
            {
                return {};
            }
            const std::size_t start = at + prefix.size();
            const std::size_t end = text.find('\'', start);
            return end == std::string_view::npos ? std::string{} : std::string{text.substr(start, end - start)};
        }
    } // namespace

    std::span<const material_graph_node_type> material_graph_node_types()
    {
        return k_node_types;
    }

    const material_graph_node_type* find_material_graph_node_type(std::string_view name)
    {
        for (const material_graph_node_type& type : material_graph_node_types())
        {
            if (type.name == name)
            {
                return &type;
            }
        }
        return nullptr;
    }

    std::span<const std::string_view> material_graph_outputs()
    {
        return k_outputs;
    }

    std::string material_graph_reference::text() const
    {
        return swizzle.empty() ? node : node + "." + swizzle;
    }

    std::optional<material_graph_reference> parse_material_graph_reference(const json& value)
    {
        if (!value.is_string())
        {
            return std::nullopt;
        }
        const std::string text = value.get<std::string>();
        const std::size_t dot = text.find('.');
        material_graph_reference reference;
        reference.node = text.substr(0, dot);
        if (dot != std::string::npos)
        {
            reference.swizzle = text.substr(dot + 1);
        }
        if (!identifier(reference.node))
        {
            return std::nullopt;
        }
        return reference;
    }

    material_graph_diagnostic diagnose_material_graph_error(std::string_view error)
    {
        material_graph_diagnostic diagnostic;
        diagnostic.message = std::string{error};
        diagnostic.node = quoted_after(error, "node '");
        if (diagnostic.node.empty())
        {
            diagnostic.output = quoted_after(error, "the output '");
        }
        return diagnostic;
    }

    void material_graph_document::reset(std::string_view name)
    {
        *this = material_graph_document{};
        m_graph = json::object();
        m_graph["format"] = std::string{assets::material_graph_format};
        m_graph["version"] = assets::material_graph_version;
        m_graph["name"] = std::string{name};
        m_graph["nodes"] = json::array();
        m_graph["output"] = json::object();
        changed();
    }

    bool material_graph_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        json graph = json::parse(text, nullptr, false);
        if (graph.is_discarded() || !graph.is_object())
        {
            error = "'" + path + "' is not JSON";
            return false;
        }
        if (graph.value("format", std::string{}) != assets::material_graph_format)
        {
            error = "'" + path + "' is not a material graph";
            return false;
        }
        if (!graph.contains("nodes") || !graph["nodes"].is_array())
        {
            graph["nodes"] = json::array();
        }
        if (!graph.contains("output") || !graph["output"].is_object())
        {
            graph["output"] = json::object();
        }
        reset();
        m_graph = std::move(graph);
        m_path = path;
        changed();
        return true;
    }

    bool material_graph_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the graph has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool material_graph_document::save_as(const std::string& path, std::string& error)
    {
        if (!path.ends_with(assets::material_graph_extension))
        {
            error = "a material graph's file name ends in " + std::string{assets::material_graph_extension};
            return false;
        }
        std::string write_error;
        if (!core::default_vfs().write_text_file(core::os::utf8_path(path), text(), &write_error))
        {
            error = "'" + path + "' could not be written: " + write_error;
            return false;
        }
        m_path = path;
        m_saved_state = m_state;
        return true;
    }

    std::string material_graph_document::text() const
    {
        return m_graph.dump(4) + "\n";
    }

    json& material_graph_document::modify()
    {
        if (!m_open_change)
        {
            m_undo.push_back(m_graph);
            m_undo_states.push_back(m_state);
            m_redo.clear();
            m_redo_states.clear();
            m_state = m_next_state++;
            m_open_change = true;
        }
        changed();
        return m_graph;
    }

    void material_graph_document::undo()
    {
        if (m_undo.empty())
        {
            return;
        }
        m_redo.push_back(std::move(m_graph));
        m_redo_states.push_back(m_state);
        m_graph = std::move(m_undo.back());
        m_state = m_undo_states.back();
        m_undo.pop_back();
        m_undo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    void material_graph_document::redo()
    {
        if (m_redo.empty())
        {
            return;
        }
        m_undo.push_back(std::move(m_graph));
        m_undo_states.push_back(m_state);
        m_graph = std::move(m_redo.back());
        m_state = m_redo_states.back();
        m_redo.pop_back();
        m_redo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    std::string material_graph_document::name() const
    {
        return m_graph.value("name", std::string{});
    }

    bool material_graph_document::set_name(std::string_view name)
    {
        if (!identifier(name))
        {
            return false;
        }
        modify()["name"] = std::string{name};
        return true;
    }

    std::vector<std::string> material_graph_document::node_ids() const
    {
        std::vector<std::string> ids;
        if (const auto found = m_graph.find("nodes"); found != m_graph.end() && found->is_array())
        {
            for (const json& node : *found)
            {
                ids.push_back(node.value("id", std::string{}));
            }
        }
        return ids;
    }

    const json* material_graph_document::node(std::string_view id) const
    {
        const auto found = m_graph.find("nodes");
        if (found == m_graph.end() || !found->is_array())
        {
            return nullptr;
        }
        for (const json& candidate : *found)
        {
            if (candidate.is_object() && candidate.value("id", std::string{}) == id)
            {
                return &candidate;
            }
        }
        return nullptr;
    }

    json* material_graph_document::find_node(std::string_view id)
    {
        return const_cast<json*>(static_cast<const material_graph_document&>(*this).node(id));
    }

    json& material_graph_document::nodes()
    {
        json& graph = modify();
        if (!graph.contains("nodes") || !graph["nodes"].is_array())
        {
            graph["nodes"] = json::array();
        }
        return graph["nodes"];
    }

    std::string material_graph_document::node_type(std::string_view id) const
    {
        const json* found = node(id);
        return found != nullptr ? found->value("type", std::string{}) : std::string{};
    }

    core::math::vec2 material_graph_document::position(std::string_view id) const
    {
        const json* found = node(id);
        if (found == nullptr)
        {
            return {0.0f, 0.0f};
        }
        const auto editor = found->find("editor");
        if (editor == found->end() || !editor->is_object())
        {
            return {0.0f, 0.0f};
        }
        const auto place = editor->find("position");
        if (place == editor->end() || !place->is_array() || place->size() != 2 || !(*place)[0].is_number() ||
            !(*place)[1].is_number())
        {
            return {0.0f, 0.0f};
        }
        return {(*place)[0].get<float>(), (*place)[1].get<float>()};
    }

    std::string material_graph_document::unique_id(std::string_view base) const
    {
        if (node(base) == nullptr)
        {
            return std::string{base};
        }
        for (int number = 2;; ++number)
        {
            std::string candidate = std::string{base} + "_" + std::to_string(number);
            if (node(candidate) == nullptr)
            {
                return candidate;
            }
        }
    }

    std::string material_graph_document::add_node(std::string_view type, const core::math::vec2& position)
    {
        const material_graph_node_type* shape = find_material_graph_node_type(type);
        if (shape == nullptr)
        {
            return {};
        }
        const std::string id = unique_id(type);
        json created = json::object();
        created["id"] = id;
        created["type"] = std::string{type};
        if (type == "constant")
        {
            created["value"] = 0.0;
        }
        else if (type == "parameter")
        {
            created["name"] = id;
            created["value_type"] = "float";
            created["default"] = 0.0;
        }
        else if (type == "texture")
        {
            created["slot"] = id;
        }
        else if (type == "keyword_switch")
        {
            created["keyword"] = "USE_ALBEDO_MAP";
        }
        created["editor"] = json{{"position", json::array({position.x, position.y})}};
        nodes().push_back(std::move(created));
        m_selection = id;
        return id;
    }

    bool material_graph_document::remove_node(std::string_view id)
    {
        if (node(id) == nullptr)
        {
            return false;
        }
        json& list = nodes();
        list.erase(std::remove_if(list.begin(),
                                  list.end(),
                                  [id](const json& candidate) { return candidate.value("id", std::string{}) == id; }),
                   list.end());
        for (json& other : list)
        {
            if (const auto inputs = other.find("inputs"); inputs != other.end() && inputs->is_object())
            {
                for (auto input = inputs->begin(); input != inputs->end();)
                {
                    input = referenced_node(input.value()) == id ? inputs->erase(input) : std::next(input);
                }
            }
        }
        json& outputs = m_graph["output"];
        for (auto output = outputs.begin(); output != outputs.end();)
        {
            output = referenced_node(output.value()) == id ? outputs.erase(output) : std::next(output);
        }
        if (m_selection == id)
        {
            m_selection.clear();
        }
        return true;
    }

    bool material_graph_document::move_node(std::string_view id, const core::math::vec2& position)
    {
        if (node(id) == nullptr)
        {
            return false;
        }
        modify();
        json& moved = *find_node(id);
        if (!moved.contains("editor") || !moved["editor"].is_object())
        {
            moved["editor"] = json::object();
        }
        moved["editor"]["position"] = json::array({position.x, position.y});
        return true;
    }

    bool material_graph_document::rename_node(std::string_view id, std::string_view to, std::string& error)
    {
        if (node(id) == nullptr)
        {
            error = "there is no node '" + std::string{id} + "'";
            return false;
        }
        if (id == to)
        {
            return true;
        }
        if (!identifier(to))
        {
            error = "'" + std::string{to} + "' is not an identifier";
            return false;
        }
        if (node(to) != nullptr)
        {
            error = "another node is named '" + std::string{to} + "'";
            return false;
        }
        const auto renamed = [id, to](json& value)
        {
            std::optional<material_graph_reference> reference = parse_material_graph_reference(value);
            if (reference && reference->node == id)
            {
                reference->node = std::string{to};
                value = reference->text();
            }
        };
        json& list = nodes();
        for (json& each : list)
        {
            if (each.value("id", std::string{}) == id)
            {
                each["id"] = std::string{to};
            }
            if (const auto inputs = each.find("inputs"); inputs != each.end() && inputs->is_object())
            {
                for (auto& [name, value] : inputs->items())
                {
                    renamed(value);
                }
            }
        }
        for (auto& [name, value] : m_graph["output"].items())
        {
            renamed(value);
        }
        if (m_selection == id)
        {
            m_selection = std::string{to};
        }
        return true;
    }

    bool material_graph_document::set_field(std::string_view id, std::string_view field, const json& value)
    {
        const material_graph_node_type* shape = find_material_graph_node_type(node_type(id));
        if (shape == nullptr || std::none_of(shape->fields.begin(),
                                             shape->fields.end(),
                                             [field](const material_graph_field& each) { return each.name == field; }))
        {
            return false;
        }
        modify();
        (*find_node(id))[std::string{field}] = value;
        return true;
    }

    bool material_graph_document::clear_field(std::string_view id, std::string_view field)
    {
        const json* found = node(id);
        if (found == nullptr || !found->contains(std::string{field}))
        {
            return false;
        }
        modify();
        find_node(id)->erase(std::string{field});
        return true;
    }

    bool material_graph_document::depends_on(std::string_view from, std::string_view to) const
    {
        // A walk of the inputs from @p from, which a cycle elsewhere cannot trap.
        std::vector<std::string> pending{std::string{from}};
        std::set<std::string> seen;
        while (!pending.empty())
        {
            const std::string current = std::move(pending.back());
            pending.pop_back();
            if (current == to)
            {
                return true;
            }
            if (!seen.insert(current).second)
            {
                continue;
            }
            const json* found = node(current);
            if (found == nullptr)
            {
                continue;
            }
            if (const auto inputs = found->find("inputs"); inputs != found->end() && inputs->is_object())
            {
                for (const auto& [name, value] : inputs->items())
                {
                    std::string source = referenced_node(value);
                    if (!source.empty())
                    {
                        pending.push_back(std::move(source));
                    }
                }
            }
        }
        return false;
    }

    bool material_graph_document::connect(std::string_view id,
                                          std::string_view input,
                                          const material_graph_reference& source)
    {
        const material_graph_node_type* shape = find_material_graph_node_type(node_type(id));
        if (shape == nullptr || node(source.node) == nullptr ||
            std::find(shape->inputs.begin(), shape->inputs.end(), input) == shape->inputs.end() ||
            depends_on(source.node, id))
        {
            return false;
        }
        modify();
        json& fed = *find_node(id);
        if (!fed.contains("inputs") || !fed["inputs"].is_object())
        {
            fed["inputs"] = json::object();
        }
        fed["inputs"][std::string{input}] = source.text();
        return true;
    }

    bool material_graph_document::set_input_literal(std::string_view id, std::string_view input, const json& value)
    {
        const material_graph_node_type* shape = find_material_graph_node_type(node_type(id));
        if (shape == nullptr || !literal(value) ||
            std::find(shape->inputs.begin(), shape->inputs.end(), input) == shape->inputs.end())
        {
            return false;
        }
        modify();
        json& fed = *find_node(id);
        if (!fed.contains("inputs") || !fed["inputs"].is_object())
        {
            fed["inputs"] = json::object();
        }
        fed["inputs"][std::string{input}] = value;
        return true;
    }

    bool material_graph_document::clear_input(std::string_view id, std::string_view input)
    {
        const json* found = node(id);
        if (found == nullptr)
        {
            return false;
        }
        const auto inputs = found->find("inputs");
        if (inputs == found->end() || !inputs->is_object() || !inputs->contains(std::string{input}))
        {
            return false;
        }
        modify();
        json& fed = *find_node(id);
        fed["inputs"].erase(std::string{input});
        if (fed["inputs"].empty())
        {
            fed.erase("inputs");
        }
        return true;
    }

    json material_graph_document::input(std::string_view id, std::string_view input) const
    {
        const json* found = node(id);
        if (found == nullptr)
        {
            return nullptr;
        }
        const auto inputs = found->find("inputs");
        if (inputs == found->end() || !inputs->is_object())
        {
            return nullptr;
        }
        const auto value = inputs->find(std::string{input});
        return value == inputs->end() ? json{} : *value;
    }

    bool material_graph_document::connect_output(std::string_view output, const material_graph_reference& source)
    {
        if (std::find(k_outputs.begin(), k_outputs.end(), output) == k_outputs.end() || node(source.node) == nullptr)
        {
            return false;
        }
        modify()["output"][std::string{output}] = source.text();
        return true;
    }

    bool material_graph_document::set_output_literal(std::string_view output, const json& value)
    {
        if (std::find(k_outputs.begin(), k_outputs.end(), output) == k_outputs.end() || !literal(value))
        {
            return false;
        }
        modify()["output"][std::string{output}] = value;
        return true;
    }

    bool material_graph_document::clear_output(std::string_view output)
    {
        const auto outputs = m_graph.find("output");
        if (outputs == m_graph.end() || !outputs->is_object() || !outputs->contains(std::string{output}))
        {
            return false;
        }
        modify()["output"].erase(std::string{output});
        return true;
    }

    json material_graph_document::output(std::string_view output) const
    {
        const auto outputs = m_graph.find("output");
        if (outputs == m_graph.end() || !outputs->is_object())
        {
            return nullptr;
        }
        const auto value = outputs->find(std::string{output});
        return value == outputs->end() ? json{} : *value;
    }

    void material_graph_document::select(std::string_view id)
    {
        m_selection = node(id) != nullptr ? std::string{id} : std::string{};
    }

    std::optional<assets::material_graph_shader>
    material_graph_document::generate(std::string_view label, material_graph_diagnostic& diagnostic) const
    {
        std::string error;
        std::optional<assets::material_graph_shader> shader = assets::generate_material_graph(text(), label, error);
        diagnostic = shader ? material_graph_diagnostic{} : diagnose_material_graph_error(error);
        return shader;
    }

    void material_graph_document::changed() noexcept
    {
        ++m_revision;
    }

    void build_standard_material_graph(material_graph_document& document)
    {
        // Each node is added as the panel adds it, renamed, and its fields
        // and inputs set as the panel sets them; the canvas lays the
        // standard material's six parts out in rows.
        float row = 0.0f;
        const auto place = [&document, &row](std::string_view type, std::string_view id, float column)
        {
            const std::string added = document.add_node(type, core::math::vec2{column * 220.0f, row * 140.0f});
            std::string error;
            (void)document.rename_node(added, id, error);
            return std::string{id};
        };
        const auto feed = [&document](std::string_view id, std::string_view input, std::string_view source)
        {
            const std::size_t dot = source.find('.');
            material_graph_reference reference{std::string{source.substr(0, dot)},
                                               dot == std::string_view::npos ? std::string{}
                                                                             : std::string{source.substr(dot + 1)}};
            (void)document.connect(id, input, reference);
        };
        const auto parameter = [&](std::string_view id, std::string_view type, const json& value)
        {
            place("parameter", id, 0.0f);
            (void)document.set_field(id, "name", std::string{id});
            (void)document.set_field(id, "value_type", std::string{type});
            (void)document.set_field(id, "default", value);
        };
        const auto texture = [&](std::string_view id, std::string_view keyword, float column)
        {
            place("texture", id, column);
            (void)document.set_field(id, "slot", std::string{id});
            (void)document.set_field(id, "keyword", std::string{keyword});
        };
        const auto keyword_switch =
            [&](std::string_view id, std::string_view keyword, std::string_view on, const json& off, float column)
        {
            place("keyword_switch", id, column);
            (void)document.set_field(id, "keyword", std::string{keyword});
            feed(id, "on", on);
            (void)document.set_input_literal(id, "off", off);
        };
        const auto binary = [&](std::string_view type, std::string_view id, std::string_view a, float column)
        {
            place(type, id, column);
            feed(id, "a", a);
        };

        // The base colour: the parameter, tinted by an instanced draw's tint, times the albedo map.
        parameter("base_color", "float4", json::array({1, 1, 1, 1}));
        place("instance_tint", "tint", 1.0f);
        binary("multiply", "tinted", "base_color", 2.0f);
        feed("tinted", "b", "tint");
        texture("albedo_map", "USE_ALBEDO_MAP", 1.0f);
        keyword_switch("albedo", "USE_ALBEDO_MAP", "albedo_map", 1.0, 2.0f);
        binary("multiply", "base", "tinted", 3.0f);
        feed("base", "b", "albedo");

        // Metalness and roughness, each scaled by the red channel of its map.
        const auto scaled = [&](std::string_view name,
                                std::string_view map,
                                std::string_view keyword,
                                std::string_view scale,
                                std::string_view result,
                                double value)
        {
            row += 1.0f;
            parameter(name, "float", value);
            texture(map, keyword, 1.0f);
            keyword_switch(scale, keyword, std::string{map} + ".r", 1.0, 2.0f);
            binary("multiply", result, name, 3.0f);
            feed(result, "b", scale);
        };
        scaled("metalness", "metalness_map", "USE_METALLIC_MAP", "metalness_scale", "metal", 0.0);
        scaled("roughness", "roughness_map", "USE_ROUGHNESS_MAP", "roughness_scale", "rough", 1.0);

        // Occlusion: from none to the map's red channel by its strength.
        row += 1.0f;
        parameter("occlusion_strength", "float", 1.0);
        texture("occlusion_map", "USE_OCCLUSION_MAP", 1.0f);
        keyword_switch("occlusion_sample", "USE_OCCLUSION_MAP", "occlusion_map.r", 1.0, 2.0f);
        place("lerp", "occlusion", 3.0f);
        (void)document.set_input_literal("occlusion", "a", 1.0);
        feed("occlusion", "b", "occlusion_sample");
        feed("occlusion", "t", "occlusion_strength");

        // The normal: the map's tangent-space normal, unpacked to [-1, 1], else the surface's.
        row += 1.0f;
        texture("normal_map", "USE_NORMAL_MAP", 0.0f);
        binary("multiply", "normal_scaled", "normal_map.xyz", 1.0f);
        (void)document.set_input_literal("normal_scaled", "b", 2.0);
        binary("subtract", "tangent_normal", "normal_scaled", 2.0f);
        (void)document.set_input_literal("tangent_normal", "b", 1.0);
        place("normal_map", "mapped_normal", 3.0f);
        feed("mapped_normal", "normal", "tangent_normal");
        place("world_normal", "surface_normal", 3.0f);
        keyword_switch("normal", "USE_NORMAL_MAP", "mapped_normal", nullptr, 4.0f);
        feed("normal", "off", "surface_normal");

        // Emission: the colour by its intensity, times the emissive map.
        row += 1.0f;
        parameter("emissive", "float3", json::array({0, 0, 0}));
        parameter("emissive_intensity", "float", 1.0);
        binary("multiply", "emission", "emissive", 1.0f);
        feed("emission", "b", "emissive_intensity");
        texture("emissive_map", "USE_EMISSIVE_MAP", 1.0f);
        keyword_switch("emissive_scale", "USE_EMISSIVE_MAP", "emissive_map.rgb", 1.0, 2.0f);
        binary("multiply", "glow", "emission", 3.0f);
        feed("glow", "b", "emissive_scale");

        const auto drive = [&document](std::string_view output, std::string_view source)
        {
            const std::size_t dot = source.find('.');
            (void)document.connect_output(output,
                                          material_graph_reference{std::string{source.substr(0, dot)},
                                                                   dot == std::string_view::npos
                                                                       ? std::string{}
                                                                       : std::string{source.substr(dot + 1)}});
        };
        drive("base_color", "base.rgb");
        drive("opacity", "base.a");
        drive("metalness", "metal");
        drive("roughness", "rough");
        drive("normal", "normal");
        drive("emissive", "glow");
        drive("occlusion", "occlusion");
        document.settle();
    }
} // namespace editor
