// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/rig_graph_document.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        constexpr std::string_view k_extension = ".rig.json";

        bool is_rig_graph_file(std::string_view path)
        {
            return path.size() > k_extension.size() && path.substr(path.size() - k_extension.size()) == k_extension;
        }

        bool writes_output(std::string_view type)
        {
            return type == "get_position" || type == "get_rotation" || type == "math";
        }

        json vector3(float x, float y, float z)
        {
            return json::array({x, y, z});
        }

        // An operand as a list shows it: a number, a vector, or the name it reads.
        std::string describe_operand(const json& operand)
        {
            if (operand.is_string())
            {
                return operand.get<std::string>();
            }
            if (operand.is_number())
            {
                char buffer[32];
                std::snprintf(buffer, sizeof(buffer), "%g", operand.get<double>());
                return buffer;
            }
            if (operand.is_array())
            {
                std::string out = "[";
                for (std::size_t i = 0; i < operand.size(); ++i)
                {
                    out += (i > 0 ? ", " : "") + describe_operand(operand[i]);
                }
                return out + "]";
            }
            return operand.dump();
        }

        std::string string_field(const json& node, const char* key)
        {
            const auto found = node.find(key);
            return found != node.end() && found->is_string() ? found->get<std::string>() : std::string{};
        }

        // Every string of @p value, at any depth, that reads @p from as an operand, made to read @p to.
        void rename_operands(json& value, const std::string& from, const std::string& to)
        {
            if (value.is_string())
            {
                if (value.get<std::string>() == from)
                {
                    value = to;
                }
                return;
            }
            if (value.is_array() || value.is_object())
            {
                for (json& child : value)
                {
                    rename_operands(child, from, to);
                }
            }
        }
        // Every "$name" string of @p value, at any depth.
        void collect_reads(const json& value, std::vector<std::string>& names)
        {
            if (value.is_string())
            {
                const std::string& text = value.get_ref<const std::string&>();
                if (text.size() > 1 && text.front() == '$')
                {
                    names.push_back(text.substr(1));
                }
                return;
            }
            if (value.is_array() || value.is_object())
            {
                for (const json& child : value)
                {
                    collect_reads(child, names);
                }
            }
        }
    } // namespace

    bool rig_json_field_text::sync(const std::string& field_key, std::size_t document_revision, const json& value)
    {
        if (key == field_key && revision == document_revision)
        {
            return false;
        }
        key = field_key;
        revision = document_revision;
        text = value.dump(2);
        return true;
    }

    const std::vector<std::string>& rig_node_types()
    {
        static const std::vector<std::string> types{
            "get_position",
            "get_rotation",
            "set_position",
            "set_rotation",
            "add_rotation",
            "two_bone",
            "look_at",
            "fabrik",
            "full_body",
            "aim",
            "parent",
            "copy_position",
            "copy_rotation",
            "copy_scale",
            "limit",
            "math",
            "spring",
        };
        return types;
    }

    const std::vector<std::string>& rig_input_types()
    {
        static const std::vector<std::string> types{"scalar", "vector", "point"};
        return types;
    }

    json make_rig_node(std::string_view type, std::string_view output)
    {
        const auto& types = rig_node_types();
        if (std::find(types.begin(), types.end(), type) == types.end())
        {
            return json::object();
        }
        json node{{"type", std::string{type}}};
        if (type == "math")
        {
            node["op"] = "add";
            node["a"] = 0;
            node["b"] = 0;
        }
        else if (type != "full_body")
        {
            if (type == "spring" || type == "fabrik")
            {
                node["root"] = "";
            }
            node["joint"] = "";
        }
        if (type == "set_position")
        {
            node["value"] = vector3(0.0f, 0.0f, 0.0f);
        }
        else if (type == "set_rotation")
        {
            node["value"] = json::array({1, 0, 0, 0});
        }
        else if (type == "add_rotation")
        {
            node["axis"] = vector3(0.0f, 0.0f, 1.0f);
            node["angle"] = 0;
        }
        else if (type == "two_bone" || type == "fabrik")
        {
            node["target"] = vector3(0.0f, 0.0f, 0.0f);
        }
        else if (type == "look_at" || type == "aim")
        {
            node["target"] = vector3(0.0f, 0.0f, 1.0f);
            node["forward"] = vector3(0.0f, 0.0f, 1.0f);
            if (type == "look_at")
            {
                node["max_angle"] = 90;
            }
        }
        else if (type == "full_body")
        {
            node["effectors"] = json::array({json{{"joint", ""}, {"target", vector3(0.0f, 0.0f, 0.0f)}}});
        }
        else if (type == "parent" || type == "copy_position" || type == "copy_rotation" || type == "copy_scale")
        {
            node["source"] = "";
        }
        else if (type == "limit")
        {
            node["max_angle"] = 45;
        }
        else if (type == "spring")
        {
            node["stiffness"] = 0;
            node["damping"] = 2;
        }
        if (writes_output(type))
        {
            node["output"] = std::string{output.empty() ? type : output};
        }
        return node;
    }

    std::string describe_rig_node(const json& node)
    {
        if (!node.is_object())
        {
            return "(not a node)";
        }
        const std::string type = string_field(node, "type");
        std::string out = type.empty() ? std::string{"(no type)"} : type;
        if (type == "math")
        {
            out += " " + string_field(node, "op");
            for (const char* key : {"a", "b", "c"})
            {
                if (const auto found = node.find(key); found != node.end())
                {
                    out += " " + describe_operand(*found);
                }
            }
        }
        else if (type == "spring" || type == "fabrik")
        {
            out += " " + string_field(node, "root") + " .. " + string_field(node, "joint");
        }
        else if (type == "full_body")
        {
            const auto effectors = node.find("effectors");
            const std::size_t count = effectors != node.end() && effectors->is_array() ? effectors->size() : 0;
            out += " (" + std::to_string(count) + (count == 1 ? " effector)" : " effectors)");
        }
        else if (node.contains("joint"))
        {
            out += " " + string_field(node, "joint");
        }
        if (const std::string source = string_field(node, "source"); !source.empty())
        {
            out += " from " + source;
        }
        for (const char* key : {"target", "value"})
        {
            if (const auto found = node.find(key); found != node.end())
            {
                out += " > " + describe_operand(*found);
            }
        }
        if (const std::string output = string_field(node, "output"); !output.empty())
        {
            out += " > " + output;
        }
        return out;
    }

    json rig_number(float value)
    {
        if (std::isfinite(value) && std::abs(value) < 1.0e7f && std::trunc(value) == value)
        {
            return static_cast<long long>(value);
        }
        std::array<char, 64> text{};
        const auto [end, problem] = std::to_chars(text.data(), text.data() + text.size() - 1, value);
        if (problem != std::errc{})
        {
            return static_cast<double>(value);
        }
        *end = '\0';
        return std::strtod(text.data(), nullptr);
    }

    std::vector<std::string> rig_operand_keys(std::string_view type)
    {
        std::vector<std::string> keys{"weight"};
        if (type == "set_position" || type == "set_rotation")
        {
            keys.emplace_back("value");
        }
        else if (type == "add_rotation")
        {
            keys.emplace_back("angle");
        }
        else if (type == "two_bone" || type == "look_at" || type == "fabrik")
        {
            keys.emplace_back("target");
        }
        else if (type == "aim")
        {
            keys.emplace_back("target");
            keys.emplace_back("up_target");
        }
        else if (type == "math")
        {
            keys.emplace_back("a");
            keys.emplace_back("b");
            keys.emplace_back("c");
        }
        return keys;
    }

    rig_graph_diagnostic diagnose_rig_graph_error(std::string_view error)
    {
        rig_graph_diagnostic diagnostic;
        diagnostic.message = std::string{error};
        // The parser names a node as "node <index>" and an input as "input '<name>'".
        constexpr std::string_view node_word = "node ";
        for (std::size_t at = error.find(node_word); at != std::string_view::npos; at = error.find(node_word, at + 1))
        {
            const bool word_start = at == 0 || error[at - 1] == ' ';
            std::size_t digits = at + node_word.size();
            std::size_t index = 0;
            bool any = false;
            while (digits < error.size() && error[digits] >= '0' && error[digits] <= '9')
            {
                index = index * 10 + static_cast<std::size_t>(error[digits] - '0');
                ++digits;
                any = true;
            }
            if (word_start && any)
            {
                diagnostic.node = index;
                return diagnostic;
            }
        }
        constexpr std::string_view input_word = "input '";
        if (const std::size_t at = error.find(input_word); at != std::string_view::npos)
        {
            const std::size_t start = at + input_word.size();
            const std::size_t end = error.find('\'', start);
            if (end != std::string_view::npos)
            {
                diagnostic.input = std::string{error.substr(start, end - start)};
            }
        }
        return diagnostic;
    }

    void rig_graph_document::reset()
    {
        m_json = json{{"version", 1}, {"inputs", json::array()}, {"nodes", json::array()}};
        m_path.clear();
        m_selection.reset();
        m_undo.clear();
        m_redo.clear();
        m_undo_states.clear();
        m_redo_states.clear();
        m_undo_selections.clear();
        m_redo_selections.clear();
        m_open_change = false;
        m_state = m_next_state++;
        m_saved_state = m_state;
        changed();
    }

    bool rig_graph_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        json rig = json::parse(text, nullptr, false);
        if (rig.is_discarded() || !rig.is_object())
        {
            error = "'" + path + "' is not JSON";
            return false;
        }
        if (!rig.contains("nodes") || !rig["nodes"].is_array())
        {
            error = "'" + path + "' is not a rig graph: it has no list of nodes";
            return false;
        }
        reset();
        m_json = std::move(rig);
        m_path = path;
        changed();
        return true;
    }

    bool rig_graph_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the rig graph has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool rig_graph_document::save_as(const std::string& path, std::string& error)
    {
        if (!is_rig_graph_file(path))
        {
            error = "a rig graph's file name ends in " + std::string{k_extension};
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

    std::string rig_graph_document::text() const
    {
        return m_json.dump(4) + "\n";
    }

    json& rig_graph_document::modify()
    {
        if (!m_open_change)
        {
            m_undo.push_back(m_json);
            m_undo_states.push_back(m_state);
            m_undo_selections.push_back(selections{m_selection, m_selection});
            m_redo.clear();
            m_redo_states.clear();
            m_redo_selections.clear();
            m_state = m_next_state++;
            m_open_change = true;
        }
        changed();
        return m_json;
    }

    void rig_graph_document::settle() noexcept
    {
        if (m_open_change && !m_undo_selections.empty())
        {
            m_undo_selections.back().after = m_selection;
        }
        m_open_change = false;
    }

    void rig_graph_document::undo()
    {
        if (m_undo.empty())
        {
            return;
        }
        m_redo.push_back(std::move(m_json));
        m_redo_states.push_back(m_state);
        if (m_open_change)
        {
            m_undo_selections.back().after = m_selection;
        }
        const selections step = m_undo_selections.back();
        m_redo_selections.push_back(step);
        m_json = std::move(m_undo.back());
        m_state = m_undo_states.back();
        const std::optional<std::size_t> selection = step.before;
        m_undo.pop_back();
        m_undo_states.pop_back();
        m_undo_selections.pop_back();
        m_open_change = false;
        select(selection);
        changed();
    }

    void rig_graph_document::redo()
    {
        if (m_redo.empty())
        {
            return;
        }
        m_undo.push_back(std::move(m_json));
        m_undo_states.push_back(m_state);
        const selections step = m_redo_selections.back();
        m_undo_selections.push_back(step);
        m_json = std::move(m_redo.back());
        m_state = m_redo_states.back();
        const std::optional<std::size_t> selection = step.after;
        m_redo.pop_back();
        m_redo_states.pop_back();
        m_redo_selections.pop_back();
        m_open_change = false;
        select(selection);
        changed();
    }

    void rig_graph_document::changed() noexcept
    {
        ++m_revision;
    }

    // Inputs.

    std::size_t rig_graph_document::input_count() const
    {
        const auto inputs = m_json.find("inputs");
        return inputs != m_json.end() && inputs->is_array() ? inputs->size() : 0;
    }

    const json* rig_graph_document::input(std::size_t index) const
    {
        if (index >= input_count())
        {
            return nullptr;
        }
        return &m_json["inputs"][index];
    }

    std::optional<std::size_t> rig_graph_document::find_input(std::string_view name) const
    {
        for (std::size_t i = 0; i < input_count(); ++i)
        {
            if (string_field(*input(i), "name") == name)
            {
                return i;
            }
        }
        return std::nullopt;
    }

    std::optional<std::size_t> rig_graph_document::add_input(std::string_view name, std::string_view type)
    {
        const auto& types = rig_input_types();
        if (std::find(types.begin(), types.end(), type) == types.end())
        {
            return std::nullopt;
        }
        const std::string unique = unique_slot_name(name.empty() ? std::string_view{"input"} : name);
        json& rig = modify();
        if (!rig.contains("inputs") || !rig["inputs"].is_array())
        {
            rig["inputs"] = json::array();
        }
        rig["inputs"].push_back(json{{"name", unique}, {"type", std::string{type}}});
        return rig["inputs"].size() - 1;
    }

    bool rig_graph_document::remove_input(std::size_t index)
    {
        if (index >= input_count())
        {
            return false;
        }
        json& inputs = modify()["inputs"];
        inputs.erase(inputs.begin() + static_cast<std::ptrdiff_t>(index));
        if (inputs.empty())
        {
            m_json.erase("inputs");
        }
        return true;
    }

    bool rig_graph_document::rename_input(std::size_t index, std::string_view name)
    {
        if (index >= input_count() || name.empty())
        {
            return false;
        }
        const std::string from = string_field(*input(index), "name");
        if (from == name)
        {
            return false;
        }
        const std::vector<std::string> taken = slot_names();
        if (std::find(taken.begin(), taken.end(), name) != taken.end())
        {
            return false;
        }
        json& rig = modify();
        rig["inputs"][index]["name"] = std::string{name};
        if (rig.contains("nodes"))
        {
            rename_operands(rig["nodes"], "$" + from, "$" + std::string{name});
        }
        return true;
    }

    bool rig_graph_document::rename_output(std::size_t index, std::string_view name)
    {
        const json* current = node(index);
        if (current == nullptr || name.empty())
        {
            return false;
        }
        const std::string from = string_field(*current, "output");
        if (from.empty() || from == name)
        {
            return false;
        }
        const std::vector<std::string> taken = slot_names();
        if (std::find(taken.begin(), taken.end(), name) != taken.end())
        {
            return false;
        }
        json* nodes = nodes_for_edit();
        (*nodes)[index]["output"] = std::string{name};
        // Only the nodes after it read it.
        for (std::size_t i = index + 1; i < nodes->size(); ++i)
        {
            rename_operands((*nodes)[i], "$" + from, "$" + std::string{name});
        }
        return true;
    }

    bool rig_graph_document::set_input_type(std::size_t index, std::string_view type)
    {
        const auto& types = rig_input_types();
        if (index >= input_count() || std::find(types.begin(), types.end(), type) == types.end() ||
            string_field(*input(index), "type") == type)
        {
            return false;
        }
        json& entry = modify()["inputs"][index];
        entry["type"] = std::string{type};
        // A scalar's default is a number, a vector's or a point's three.
        if (const auto found = entry.find("default"); found != entry.end())
        {
            if (found->is_number() != (type == "scalar"))
            {
                entry.erase("default");
            }
        }
        return true;
    }

    bool rig_graph_document::set_input_default(std::size_t index, json value)
    {
        if (index >= input_count())
        {
            return false;
        }
        const json& entry = *input(index);
        const auto found = entry.find("default");
        if (value.is_null())
        {
            if (found == entry.end())
            {
                return false;
            }
            modify()["inputs"][index].erase("default");
            return true;
        }
        if (found != entry.end() && *found == value)
        {
            return false;
        }
        modify()["inputs"][index]["default"] = std::move(value);
        return true;
    }

    // Nodes.

    json* rig_graph_document::nodes_for_edit()
    {
        json& rig = modify();
        if (!rig.contains("nodes") || !rig["nodes"].is_array())
        {
            rig["nodes"] = json::array();
        }
        return &rig["nodes"];
    }

    std::size_t rig_graph_document::node_count() const
    {
        const auto nodes = m_json.find("nodes");
        return nodes != m_json.end() && nodes->is_array() ? nodes->size() : 0;
    }

    const json* rig_graph_document::node(std::size_t index) const
    {
        if (index >= node_count())
        {
            return nullptr;
        }
        return &m_json["nodes"][index];
    }

    std::optional<std::size_t> rig_graph_document::add_node(std::string_view type, std::size_t index)
    {
        const auto& types = rig_node_types();
        if (std::find(types.begin(), types.end(), type) == types.end())
        {
            return std::nullopt;
        }
        const std::string output = writes_output(type) ? unique_slot_name(type) : std::string{};
        json* nodes = nodes_for_edit();
        const std::size_t at = std::min(index, nodes->size());
        nodes->insert(nodes->begin() + static_cast<std::ptrdiff_t>(at), make_rig_node(type, output));
        m_selection = at;
        return at;
    }

    bool rig_graph_document::remove_node(std::size_t index)
    {
        if (index >= node_count())
        {
            return false;
        }
        json* nodes = nodes_for_edit();
        nodes->erase(nodes->begin() + static_cast<std::ptrdiff_t>(index));
        // The selection stays on the node it named: none when that one went, one up when one above it did.
        if (m_selection == index)
        {
            m_selection.reset();
        }
        else if (m_selection.has_value() && *m_selection > index)
        {
            --*m_selection;
        }
        return true;
    }

    bool rig_graph_document::move_node(std::size_t index, std::size_t to)
    {
        const std::size_t count = node_count();
        if (index >= count || to >= count || index == to)
        {
            return false;
        }
        json* nodes = nodes_for_edit();
        json moved = std::move((*nodes)[index]);
        nodes->erase(nodes->begin() + static_cast<std::ptrdiff_t>(index));
        nodes->insert(nodes->begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        // The selection stays on the node it named: the moved one, or one the move shifted by a place.
        if (m_selection == index)
        {
            m_selection = to;
        }
        else if (m_selection.has_value() && index < *m_selection && *m_selection <= to)
        {
            --*m_selection;
        }
        else if (m_selection.has_value() && to <= *m_selection && *m_selection < index)
        {
            ++*m_selection;
        }
        return true;
    }

    bool rig_graph_document::set_node_field(std::size_t index, std::string_view key, json value)
    {
        const json* current = node(index);
        if (current == nullptr || !current->is_object() || key.empty() || key == "type")
        {
            return false;
        }
        const std::string name{key};
        const auto found = current->find(name);
        if (value.is_null())
        {
            if (found == current->end())
            {
                return false;
            }
            (*nodes_for_edit())[index].erase(name);
            return true;
        }
        if (found != current->end() && *found == value)
        {
            return false;
        }
        (*nodes_for_edit())[index][name] = std::move(value);
        return true;
    }

    std::vector<std::string> rig_graph_document::slots_before(std::size_t index) const
    {
        std::vector<std::string> names;
        for (std::size_t i = 0; i < input_count(); ++i)
        {
            names.push_back(string_field(*input(i), "name"));
        }
        for (std::size_t i = 0; i < std::min(index, node_count()); ++i)
        {
            if (const std::string output = string_field(*node(i), "output"); !output.empty())
            {
                names.push_back(output);
            }
        }
        return names;
    }

    std::vector<std::string> rig_graph_document::slot_names() const
    {
        return slots_before(node_count());
    }

    std::vector<rig_dangling_operand> rig_graph_document::dangling_operands() const
    {
        std::vector<rig_dangling_operand> found;
        for (std::size_t i = 0; i < node_count(); ++i)
        {
            const json& entry = *node(i);
            if (!entry.is_object())
            {
                continue;
            }
            const std::vector<std::string> slots = slots_before(i);
            for (const auto& [key, value] : entry.items())
            {
                if (key == "output")
                {
                    continue;
                }
                std::vector<std::string> reads;
                collect_reads(value, reads);
                for (const std::string& name : reads)
                {
                    if (std::find(slots.begin(), slots.end(), name) == slots.end())
                    {
                        found.push_back(rig_dangling_operand{i, key, name});
                    }
                }
            }
        }
        return found;
    }

    std::string rig_graph_document::unique_slot_name(std::string_view base) const
    {
        const std::vector<std::string> taken = slot_names();
        const auto free = [&taken](const std::string& name)
        { return std::find(taken.begin(), taken.end(), name) == taken.end(); };
        std::string name{base};
        for (int number = 2; !free(name); ++number)
        {
            name = std::string{base} + std::to_string(number);
        }
        return name;
    }

    void rig_graph_document::select(std::optional<std::size_t> index)
    {
        m_selection = index.has_value() && *index < node_count() ? index : std::nullopt;
    }

    std::shared_ptr<const runtime::animation::rig_graph>
    rig_graph_document::parse(rig_graph_diagnostic& diagnostic) const
    {
        std::string error;
        auto graph = runtime::animation::parse_rig_graph(m_json.dump(), &error);
        diagnostic = graph != nullptr ? rig_graph_diagnostic{} : diagnose_rig_graph_error(error);
        return graph;
    }
} // namespace editor
