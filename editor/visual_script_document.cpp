// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/visual_script_document.hpp>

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

        constexpr std::string_view k_format = "alphaengine.visual_script";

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

        // The words Lua keeps and the names a script's self holds, which a variable may not take
        // (assets/visual_script.cpp refuses them).
        bool variable_name(std::string_view name)
        {
            static constexpr std::array<std::string_view, 24> reserved{
                "and",      "break",  "do",   "else", "elseif", "end",   "false", "for",
                "function", "goto",   "if",   "in",   "local",  "nil",   "not",   "or",
                "repeat",   "return", "then", "true", "until",  "while", "node",  "properties"};
            return identifier(name) && !name.starts_with("__") &&
                   std::find(reserved.begin(), reserved.end(), name) == reserved.end();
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

        // The node an input names, before any dot, or empty for a literal.
        std::string referenced_node(const json& value)
        {
            if (!value.is_string())
            {
                return {};
            }
            const std::string text = value.get<std::string>();
            return text.substr(0, text.find('.'));
        }

        bool fits(std::string_view type, const json& value)
        {
            if (type == "bool")
            {
                return value.is_boolean();
            }
            if (type == "number")
            {
                return value.is_number();
            }
            if (type == "string")
            {
                return value.is_string();
            }
            if (type == "vec3")
            {
                return value.is_array() && value.size() == 3 &&
                       std::all_of(value.begin(), value.end(), [](const json& e) { return e.is_number(); });
            }
            return false;
        }

        bool contains(std::span<const std::string_view> names, std::string_view name)
        {
            return std::find(names.begin(), names.end(), name) != names.end();
        }
    } // namespace

    json visual_script_zero(std::string_view type)
    {
        if (type == "bool")
        {
            return false;
        }
        if (type == "string")
        {
            return "";
        }
        if (type == "vec3")
        {
            return json::array({0, 0, 0});
        }
        return 0;
    }

    visual_script_diagnostic diagnose_visual_script_error(std::string_view error)
    {
        visual_script_diagnostic diagnostic;
        diagnostic.message = std::string{error};
        diagnostic.node = quoted_after(error, "node '");
        if (diagnostic.node.empty())
        {
            diagnostic.variable = quoted_after(error, "variable '");
        }
        return diagnostic;
    }

    std::optional<std::uint64_t> visual_script_activity::age(std::string_view id) const
    {
        for (const auto& [node, ran] : nodes)
        {
            if (node == id)
            {
                return step >= ran ? step - ran : 0;
            }
        }
        return std::nullopt;
    }

    std::vector<std::string> visual_script_activity::since(const visual_script_activity& earlier) const
    {
        std::vector<std::pair<std::uint64_t, std::string>> ran;
        for (const auto& [node, at] : nodes)
        {
            if (at > earlier.step)
            {
                ran.emplace_back(at, node);
            }
        }
        std::sort(ran.begin(), ran.end());
        std::vector<std::string> ids;
        ids.reserve(ran.size());
        for (auto& [at, node] : ran)
        {
            ids.push_back(std::move(node));
        }
        return ids;
    }

    void visual_script_document::reset()
    {
        *this = visual_script_document{};
        m_graph = json::object();
        m_graph["format"] = std::string{k_format};
        m_graph["version"] = 1;
        m_graph["variables"] = json::array();
        m_graph["nodes"] = json::array();
        changed();
    }

    bool visual_script_document::open(const std::string& path, std::string& error)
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
        if (graph.value("format", std::string{}) != k_format)
        {
            error = "'" + path + "' is not a visual script";
            return false;
        }
        for (const char* list : {"variables", "nodes"})
        {
            if (!graph.contains(list) || !graph[list].is_array())
            {
                graph[list] = json::array();
            }
        }
        reset();
        m_graph = std::move(graph);
        m_path = path;
        changed();
        return true;
    }

    bool visual_script_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the graph has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool visual_script_document::save_as(const std::string& path, std::string& error)
    {
        if (!assets::is_visual_script_path(path))
        {
            error = "a visual script's file name ends in " + std::string{assets::visual_script_extension};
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

    std::string visual_script_document::text() const
    {
        return m_graph.dump(4) + "\n";
    }

    json& visual_script_document::modify()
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

    void visual_script_document::undo()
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

    void visual_script_document::redo()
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

    void visual_script_document::changed() noexcept
    {
        ++m_revision;
    }

    // -- Variables ----------------------------------------------------------------

    std::vector<std::string> visual_script_document::variable_names() const
    {
        std::vector<std::string> names;
        if (const auto found = m_graph.find("variables"); found != m_graph.end() && found->is_array())
        {
            for (const json& entry : *found)
            {
                names.push_back(entry.value("name", std::string{}));
            }
        }
        return names;
    }

    const json* visual_script_document::variable(std::string_view name) const
    {
        const auto found = m_graph.find("variables");
        if (found == m_graph.end() || !found->is_array())
        {
            return nullptr;
        }
        for (const json& entry : *found)
        {
            if (entry.is_object() && entry.value("name", std::string{}) == name)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    json* visual_script_document::find_variable(std::string_view name)
    {
        return const_cast<json*>(static_cast<const visual_script_document&>(*this).variable(name));
    }

    std::string visual_script_document::add_variable(std::string_view type)
    {
        const std::span<const std::string_view> types = assets::visual_script_variable_types();
        if (!contains(types, type))
        {
            return {};
        }
        std::string name = "value";
        for (int number = 2; variable(name) != nullptr; ++number)
        {
            name = "value_" + std::to_string(number);
        }
        json& graph = modify();
        if (!graph.contains("variables") || !graph["variables"].is_array())
        {
            graph["variables"] = json::array();
        }
        graph["variables"].push_back(
            json{{"name", name}, {"type", std::string{type}}, {"default", visual_script_zero(type)}});
        return name;
    }

    bool visual_script_document::remove_variable(std::string_view name)
    {
        if (variable(name) == nullptr)
        {
            return false;
        }
        json& list = modify()["variables"];
        for (auto entry = list.begin(); entry != list.end(); ++entry)
        {
            if (entry->value("name", std::string{}) == name)
            {
                list.erase(entry);
                break;
            }
        }
        return true;
    }

    bool visual_script_document::rename_variable(std::string_view name, std::string_view to, std::string& error)
    {
        if (variable(name) == nullptr)
        {
            error = "there is no variable '" + std::string{name} + "'";
            return false;
        }
        if (to == name)
        {
            return true;
        }
        if (!variable_name(to))
        {
            error = "'" + std::string{to} + "' is not an identifier, or is a name Lua or a script's self keeps";
            return false;
        }
        if (variable(to) != nullptr)
        {
            error = "another variable is named '" + std::string{to} + "'";
            return false;
        }
        modify();
        (*find_variable(name))["name"] = std::string{to};
        for (json& node : nodes())
        {
            if (node.is_object() && node.contains("variable") && node["variable"] == std::string{name})
            {
                node["variable"] = std::string{to};
            }
        }
        return true;
    }

    bool visual_script_document::set_variable_type(std::string_view name, std::string_view type)
    {
        if (variable(name) == nullptr || !contains(assets::visual_script_variable_types(), type))
        {
            return false;
        }
        modify();
        json& entry = *find_variable(name);
        entry["type"] = std::string{type};
        entry["default"] = visual_script_zero(type);
        return true;
    }

    bool visual_script_document::set_variable_default(std::string_view name, const json& value)
    {
        const json* entry = variable(name);
        if (entry == nullptr || !fits(entry->value("type", std::string{}), value))
        {
            return false;
        }
        modify();
        (*find_variable(name))["default"] = value;
        return true;
    }

    // -- Nodes --------------------------------------------------------------------

    std::vector<std::string> visual_script_document::node_ids() const
    {
        std::vector<std::string> ids;
        if (const auto found = m_graph.find("nodes"); found != m_graph.end() && found->is_array())
        {
            for (const json& entry : *found)
            {
                ids.push_back(entry.value("id", std::string{}));
            }
        }
        return ids;
    }

    const json* visual_script_document::node(std::string_view id) const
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

    json* visual_script_document::find_node(std::string_view id)
    {
        return const_cast<json*>(static_cast<const visual_script_document&>(*this).node(id));
    }

    json& visual_script_document::nodes()
    {
        json& graph = modify();
        if (!graph.contains("nodes") || !graph["nodes"].is_array())
        {
            graph["nodes"] = json::array();
        }
        return graph["nodes"];
    }

    const assets::visual_script_node_type* visual_script_document::node_type(std::string_view id) const
    {
        const json* found = node(id);
        return found != nullptr ? assets::find_visual_script_node_type(found->value("type", std::string{})) : nullptr;
    }

    core::math::vec2 visual_script_document::position(std::string_view id) const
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

    std::string visual_script_document::unique_id(std::string_view base) const
    {
        std::string id{base};
        for (int number = 2; node(id) != nullptr; ++number)
        {
            id = std::string{base} + "_" + std::to_string(number);
        }
        return id;
    }

    std::string visual_script_document::add_node(std::string_view type, const core::math::vec2& position)
    {
        const assets::visual_script_node_type* kind = assets::find_visual_script_node_type(type);
        if (kind == nullptr)
        {
            return {};
        }
        const std::string id = unique_id(type);
        json created = json::object();
        created["id"] = id;
        created["type"] = std::string{type};
        const std::vector<std::string> variables = variable_names();
        for (const assets::visual_script_field& field : kind->fields)
        {
            switch (field.kind)
            {
            case assets::visual_script_field_kind::event:
                created[std::string{field.name}] = id;
                break;
            case assets::visual_script_field_kind::variable:
                created[std::string{field.name}] = variables.empty() ? std::string{} : variables.front();
                break;
            case assets::visual_script_field_kind::literal:
                created[std::string{field.name}] = 0;
                break;
            }
        }
        created["editor"] = json{{"position", json::array({position.x, position.y})}};
        nodes().push_back(std::move(created));
        m_selection = id;
        return id;
    }

    bool visual_script_document::remove_node(std::string_view id)
    {
        if (node(id) == nullptr)
        {
            return false;
        }
        json& list = nodes();
        for (auto entry = list.begin(); entry != list.end(); ++entry)
        {
            if (entry->value("id", std::string{}) == id)
            {
                list.erase(entry);
                break;
            }
        }
        for (json& entry : list)
        {
            if (entry.contains("inputs") && entry["inputs"].is_object())
            {
                json& inputs = entry["inputs"];
                for (auto input = inputs.begin(); input != inputs.end();)
                {
                    input = referenced_node(*input) == id ? inputs.erase(input) : std::next(input);
                }
            }
            if (entry.contains("next") && entry["next"].is_object())
            {
                json& next = entry["next"];
                for (auto output = next.begin(); output != next.end();)
                {
                    output = output->is_string() && output->get<std::string>() == id ? next.erase(output)
                                                                                     : std::next(output);
                }
            }
        }
        if (m_selection == id)
        {
            m_selection.clear();
        }
        return true;
    }

    bool visual_script_document::move_node(std::string_view id, const core::math::vec2& position)
    {
        if (node(id) == nullptr)
        {
            return false;
        }
        modify();
        json& found = *find_node(id);
        if (!found.contains("editor") || !found["editor"].is_object())
        {
            found["editor"] = json::object();
        }
        found["editor"]["position"] = json::array({position.x, position.y});
        return true;
    }

    bool visual_script_document::rename_node(std::string_view id, std::string_view to, std::string& error)
    {
        if (node(id) == nullptr)
        {
            error = "there is no node '" + std::string{id} + "'";
            return false;
        }
        if (to == id)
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
        const std::string from{id};
        const std::string renamed{to};
        for (json& entry : nodes())
        {
            if (entry.value("id", std::string{}) == from)
            {
                entry["id"] = renamed;
            }
            if (entry.contains("inputs") && entry["inputs"].is_object())
            {
                for (auto& [name, value] : entry["inputs"].items())
                {
                    if (referenced_node(value) == from)
                    {
                        const std::string text = value.get<std::string>();
                        value = renamed + text.substr(from.size());
                    }
                }
            }
            if (entry.contains("next") && entry["next"].is_object())
            {
                for (auto& [name, value] : entry["next"].items())
                {
                    if (value.is_string() && value.get<std::string>() == from)
                    {
                        value = renamed;
                    }
                }
            }
        }
        if (m_selection == from)
        {
            m_selection = renamed;
        }
        return true;
    }

    bool visual_script_document::set_field(std::string_view id, std::string_view field, const json& value)
    {
        const assets::visual_script_node_type* type = node_type(id);
        if (type == nullptr || std::none_of(type->fields.begin(),
                                            type->fields.end(),
                                            [field](const assets::visual_script_field& f) { return f.name == field; }))
        {
            return false;
        }
        modify();
        (*find_node(id))[std::string{field}] = value;
        return true;
    }

    // -- Connections ----------------------------------------------------------------

    bool visual_script_document::connect_flow(std::string_view id, std::string_view output, std::string_view target)
    {
        const assets::visual_script_node_type* from = node_type(id);
        const assets::visual_script_node_type* to = node_type(target);
        if (from == nullptr || to == nullptr || !contains(from->flow_outputs, output) ||
            to->kind != assets::visual_script_node_kind::flow)
        {
            return false;
        }
        modify();
        json& found = *find_node(id);
        if (!found.contains("next") || !found["next"].is_object())
        {
            found["next"] = json::object();
        }
        found["next"][std::string{output}] = std::string{target};
        return true;
    }

    bool visual_script_document::disconnect_flow(std::string_view id, std::string_view output)
    {
        if (flow_target(id, output).empty())
        {
            return false;
        }
        modify();
        find_node(id)->at("next").erase(std::string{output});
        return true;
    }

    std::string visual_script_document::flow_target(std::string_view id, std::string_view output) const
    {
        const json* found = node(id);
        if (found == nullptr)
        {
            return {};
        }
        const auto next = found->find("next");
        if (next == found->end() || !next->is_object())
        {
            return {};
        }
        const auto target = next->find(std::string{output});
        return target != next->end() && target->is_string() ? target->get<std::string>() : std::string{};
    }

    bool visual_script_document::depends_on(std::string_view from, std::string_view to) const
    {
        std::set<std::string> seen;
        std::vector<std::string> pending{std::string{from}};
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
            if (found == nullptr || !found->contains("inputs") || !(*found)["inputs"].is_object())
            {
                continue;
            }
            for (const auto& [name, value] : (*found)["inputs"].items())
            {
                const std::string source = referenced_node(value);
                if (!source.empty())
                {
                    pending.push_back(source);
                }
            }
        }
        return false;
    }

    bool visual_script_document::connect_input(std::string_view id,
                                               std::string_view input,
                                               std::string_view source,
                                               std::string_view output)
    {
        const assets::visual_script_node_type* type = node_type(id);
        const assets::visual_script_node_type* from = node_type(source);
        if (type == nullptr || from == nullptr || !contains(type->inputs, input) || !contains(from->outputs, output) ||
            source == id || depends_on(source, id))
        {
            return false;
        }
        modify();
        json& found = *find_node(id);
        if (!found.contains("inputs") || !found["inputs"].is_object())
        {
            found["inputs"] = json::object();
        }
        // A computed value's first output is named by the node's id alone; an event's or a running node's
        // value is named in full, which says what it is ("enter.other").
        const bool short_form = from->kind == assets::visual_script_node_kind::data && output == from->outputs.front();
        const std::string reference =
            short_form ? std::string{source} : std::string{source} + "." + std::string{output};
        found["inputs"][std::string{input}] = reference;
        return true;
    }

    bool visual_script_document::set_input_literal(std::string_view id, std::string_view input, const json& value)
    {
        const assets::visual_script_node_type* type = node_type(id);
        const bool literal = value.is_boolean() || value.is_number() || fits("vec3", value);
        if (type == nullptr || !contains(type->inputs, input) || !literal)
        {
            return false;
        }
        modify();
        json& found = *find_node(id);
        if (!found.contains("inputs") || !found["inputs"].is_object())
        {
            found["inputs"] = json::object();
        }
        found["inputs"][std::string{input}] = value;
        return true;
    }

    bool visual_script_document::clear_input(std::string_view id, std::string_view input)
    {
        if (this->input(id, input).is_null())
        {
            return false;
        }
        modify();
        find_node(id)->at("inputs").erase(std::string{input});
        return true;
    }

    json visual_script_document::input(std::string_view id, std::string_view input) const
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
        return value != inputs->end() ? *value : json{};
    }

    void visual_script_document::select(std::string_view id)
    {
        m_selection = node(id) != nullptr ? std::string{id} : std::string{};
    }

    std::optional<assets::visual_script_program>
    visual_script_document::generate(std::string_view label, visual_script_diagnostic& diagnostic) const
    {
        std::string error;
        std::optional<assets::visual_script_program> program =
            assets::generate_visual_script(m_graph.dump(), label, error);
        diagnostic = program.has_value() ? visual_script_diagnostic{} : diagnose_visual_script_error(error);
        return program;
    }
} // namespace editor
