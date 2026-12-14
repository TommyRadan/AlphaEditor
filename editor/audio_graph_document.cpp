// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/audio_graph_document.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <set>
#include <utility>

#include <alpha/config.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        using setting = audio_graph_setting;
        using kind = audio_graph_setting_kind;

        constexpr std::array<audio_graph_input_spec, 0> k_no_inputs{};
        constexpr std::array<audio_graph_input_spec, 2> k_clip_inputs{{{"trigger", 0.0f}, {"rate", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 3> k_oscillator_inputs{
            {{"frequency", 440.0f}, {"amplitude", 1.0f}, {"sync", 0.0f}}};
        constexpr std::array<audio_graph_input_spec, 1> k_noise_inputs{{{"amplitude", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 7> k_envelope_inputs{{{"trigger", 0.0f},
                                                                           {"release", 0.0f},
                                                                           {"attack", 0.01f},
                                                                           {"decay", 0.1f},
                                                                           {"sustain", 0.7f},
                                                                           {"release_time", 0.3f},
                                                                           {"hold", 0.0f}}};
        constexpr std::array<audio_graph_input_spec, 3> k_filter_inputs{
            {{"in", 0.0f}, {"cutoff", 1000.0f}, {"q", 0.707f}}};
        constexpr std::array<audio_graph_input_spec, 2> k_delay_inputs{{{"in", 0.0f}, {"time", 0.25f}}};
        constexpr std::array<audio_graph_input_spec, 2> k_gain_inputs{{{"in", 0.0f}, {"gain", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 6> k_mix_inputs{
            {{"in1", 0.0f}, {"in2", 0.0f}, {"in3", 0.0f}, {"in4", 0.0f}, {"in5", 0.0f}, {"in6", 0.0f}}};
        constexpr std::array<audio_graph_input_spec, 2> k_add_inputs{{{"a", 0.0f}, {"b", 0.0f}}};
        constexpr std::array<audio_graph_input_spec, 2> k_multiply_inputs{{{"a", 1.0f}, {"b", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 5> k_map_range_inputs{
            {{"in", 0.0f}, {"in_min", 0.0f}, {"in_max", 1.0f}, {"out_min", 0.0f}, {"out_max", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 3> k_clamp_inputs{{{"in", 0.0f}, {"min", 0.0f}, {"max", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 3> k_random_inputs{
            {{"trigger", 0.0f}, {"min", 0.0f}, {"max", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 1> k_timer_inputs{{{"interval", 1.0f}}};
        constexpr std::array<audio_graph_input_spec, 3> k_output_inputs{
            {{"in", 0.0f}, {"left", 0.0f}, {"right", 0.0f}}};

        constexpr std::array<std::string_view, 0> k_no_outputs{};
        constexpr std::array<std::string_view, 1> k_one_output{"out"};
        constexpr std::array<std::string_view, 2> k_clip_outputs{"left", "right"};

        constexpr std::array<setting, 0> k_no_settings{};
        constexpr std::array<setting, 4> k_parameter_settings{
            {{"name", kind::name}, {"default", kind::number}, {"min", kind::number}, {"max", kind::number}}};
        constexpr std::array<setting, 1> k_trigger_settings{{{"name", kind::name}}};
        constexpr std::array<setting, 3> k_clip_settings{
            {{"clip", kind::clip}, {"loop", kind::flag}, {"autoplay", kind::flag}}};
        constexpr std::array<setting, 1> k_delay_settings{{{"max_time", kind::number}}};

        constexpr audio_graph_node_type
        plain_node(std::string_view name, std::string_view category, std::span<const audio_graph_input_spec> inputs)
        {
            return {name, category, inputs, k_one_output, k_no_settings};
        }

        // The engine's node types (assets/audio_graph.hpp), in menu order.
        constexpr std::array<audio_graph_node_type, 22> k_node_types{{
            {"parameter", "Inputs", k_no_inputs, k_one_output, k_parameter_settings},
            {"trigger", "Inputs", k_no_inputs, k_one_output, k_trigger_settings},
            {"timer", "Inputs", k_timer_inputs, k_one_output, k_no_settings},
            {"random", "Inputs", k_random_inputs, k_one_output, k_no_settings},
            {"clip", "Sources", k_clip_inputs, k_clip_outputs, k_clip_settings},
            plain_node("sine", "Sources", k_oscillator_inputs),
            plain_node("saw", "Sources", k_oscillator_inputs),
            plain_node("square", "Sources", k_oscillator_inputs),
            plain_node("triangle", "Sources", k_oscillator_inputs),
            plain_node("noise", "Sources", k_noise_inputs),
            plain_node("envelope", "Shaping", k_envelope_inputs),
            plain_node("lowpass", "Filters", k_filter_inputs),
            plain_node("highpass", "Filters", k_filter_inputs),
            plain_node("bandpass", "Filters", k_filter_inputs),
            {"delay", "Filters", k_delay_inputs, k_one_output, k_delay_settings},
            plain_node("gain", "Math", k_gain_inputs),
            plain_node("mix", "Math", k_mix_inputs),
            plain_node("add", "Math", k_add_inputs),
            plain_node("multiply", "Math", k_multiply_inputs),
            plain_node("map_range", "Math", k_map_range_inputs),
            plain_node("clamp", "Math", k_clamp_inputs),
            {"output", "Output", k_output_inputs, k_no_outputs, k_no_settings},
        }};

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

        // @p value as the shortest number that reads back as the same float, so a file says 0.002, not
        // 0.0020000000949949026.
        json number(float value)
        {
            std::array<char, 32> buffer{};
            const auto [end, code] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            if (code != std::errc{})
            {
                return static_cast<double>(value);
            }
            *end = '\0';
            return std::strtod(buffer.data(), nullptr);
        }

        bool has_input(const audio_graph_node_type& type, std::string_view input)
        {
            return std::any_of(type.inputs.begin(),
                               type.inputs.end(),
                               [input](const audio_graph_input_spec& each) { return each.name == input; });
        }
    } // namespace

    std::span<const audio_graph_node_type> audio_graph_node_types()
    {
        return k_node_types;
    }

    const audio_graph_node_type* find_audio_graph_node_type(std::string_view name)
    {
        for (const audio_graph_node_type& type : audio_graph_node_types())
        {
            if (type.name == name)
            {
                return &type;
            }
        }
        return nullptr;
    }

    std::optional<audio_graph_source> parse_audio_graph_source(const json& value)
    {
        if (!value.is_object())
        {
            return std::nullopt;
        }
        const auto from = value.find("from");
        if (from == value.end() || !from->is_string())
        {
            return std::nullopt;
        }
        audio_graph_source source;
        source.node = from->get<std::string>();
        if (const auto output = value.find("output"); output != value.end() && output->is_string())
        {
            source.output = output->get<std::string>();
        }
        return source;
    }

    audio_graph_diagnostic diagnose_audio_graph_error(std::string_view error)
    {
        audio_graph_diagnostic diagnostic;
        diagnostic.message = std::string{error};
        for (const std::string_view prefix : {"the node '", "the nodes '", "the output '"})
        {
            diagnostic.node = quoted_after(error, prefix);
            if (!diagnostic.node.empty())
            {
                break;
            }
        }
        return diagnostic;
    }

    void audio_graph_document::reset()
    {
        // The revision keeps counting across a reset, so a view filled from the last graph sees the new one.
        const std::size_t revision = m_revision;
        *this = audio_graph_document{};
        m_revision = revision;
        m_graph = json::object();
        m_graph["format"] = "alphaengine.audio_graph";
        m_graph["version"] = 1;
        m_graph["nodes"] = json::array();
        json output = json::object();
        output["id"] = "out";
        output["type"] = "output";
        output["editor"] = json{{"position", json::array({480.0, 120.0})}};
        m_graph["nodes"].push_back(std::move(output));
        changed();
    }

    bool audio_graph_document::open(const std::string& path, std::string& error)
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
        if (graph.value("format", std::string{}) != "alphaengine.audio_graph")
        {
            error = "'" + path + "' is not an audio graph";
            return false;
        }
        if (!graph.contains("nodes") || !graph["nodes"].is_array())
        {
            graph["nodes"] = json::array();
        }
        reset();
        m_graph = std::move(graph);
        m_path = path;
        changed();
        return true;
    }

    bool audio_graph_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the graph has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool audio_graph_document::save_as(const std::string& path, std::string& error)
    {
        const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
        std::string ending = path.size() >= assets::audio_graph_extension.size()
                                 ? path.substr(path.size() - assets::audio_graph_extension.size())
                                 : std::string{};
        std::transform(ending.begin(), ending.end(), ending.begin(), lower);
        if (ending != assets::audio_graph_extension)
        {
            error = "an audio graph's file name ends in " + std::string{assets::audio_graph_extension};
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

    std::string audio_graph_document::text() const
    {
        return m_graph.dump(4) + "\n";
    }

    json& audio_graph_document::modify()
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

    void audio_graph_document::undo()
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

    void audio_graph_document::redo()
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

    std::vector<std::string> audio_graph_document::node_ids() const
    {
        std::vector<std::string> ids;
        if (const auto found = m_graph.find("nodes"); found != m_graph.end() && found->is_array())
        {
            for (const json& node : *found)
            {
                if (node.is_object())
                {
                    ids.push_back(node.value("id", std::string{}));
                }
            }
        }
        return ids;
    }

    const json* audio_graph_document::node(std::string_view id) const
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

    json* audio_graph_document::find_node(std::string_view id)
    {
        return const_cast<json*>(static_cast<const audio_graph_document&>(*this).node(id));
    }

    json& audio_graph_document::nodes()
    {
        json& graph = modify();
        if (!graph.contains("nodes") || !graph["nodes"].is_array())
        {
            graph["nodes"] = json::array();
        }
        return graph["nodes"];
    }

    std::string audio_graph_document::node_type(std::string_view id) const
    {
        const json* found = node(id);
        return found != nullptr ? found->value("type", std::string{}) : std::string{};
    }

    core::math::vec2 audio_graph_document::position(std::string_view id) const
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

    std::string audio_graph_document::unique_id(std::string_view base) const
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

    std::string
    audio_graph_document::add_node(std::string_view type, const core::math::vec2& position, std::string_view clip)
    {
        if (find_audio_graph_node_type(type) == nullptr)
        {
            return {};
        }
        const std::string id = unique_id(type);
        json created = json::object();
        created["id"] = id;
        created["type"] = std::string{type};
        if (type == "parameter")
        {
            created["name"] = id;
            created["default"] = 0;
            created["min"] = 0;
            created["max"] = 1;
        }
        else if (type == "trigger")
        {
            created["name"] = id;
        }
        else if (type == "clip")
        {
            created["clip"] = std::string{clip};
        }
        created["editor"] = json{{"position", json::array({position.x, position.y})}};
        nodes().push_back(std::move(created));
        m_selection = id;
        return id;
    }

    bool audio_graph_document::remove_node(std::string_view id)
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
                    const std::optional<audio_graph_source> source = parse_audio_graph_source(input.value());
                    input = source && source->node == id ? inputs->erase(input) : std::next(input);
                }
            }
        }
        if (m_selection == id)
        {
            m_selection.clear();
        }
        return true;
    }

    bool audio_graph_document::move_node(std::string_view id, const core::math::vec2& position)
    {
        // A move to where the node is already is no edit, so a click on its title leaves the history alone.
        if (node(id) == nullptr || this->position(id) == position)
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

    bool audio_graph_document::rename_node(std::string_view id, std::string_view to, std::string& error)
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
        if (to.empty())
        {
            error = "a node's id is not empty";
            return false;
        }
        if (node(to) != nullptr)
        {
            error = "another node is named '" + std::string{to} + "'";
            return false;
        }
        for (json& each : nodes())
        {
            if (each.value("id", std::string{}) == id)
            {
                each["id"] = std::string{to};
            }
            if (const auto inputs = each.find("inputs"); inputs != each.end() && inputs->is_object())
            {
                for (auto& [name, value] : inputs->items())
                {
                    const std::optional<audio_graph_source> source = parse_audio_graph_source(value);
                    if (source && source->node == id)
                    {
                        value["from"] = std::string{to};
                    }
                }
            }
        }
        if (m_selection == id)
        {
            m_selection = std::string{to};
        }
        return true;
    }

    bool audio_graph_document::set_setting(std::string_view id, std::string_view setting, const json& value)
    {
        const audio_graph_node_type* type = find_audio_graph_node_type(node_type(id));
        if (type == nullptr)
        {
            return false;
        }
        const auto found = std::find_if(type->settings.begin(),
                                        type->settings.end(),
                                        [setting](const audio_graph_setting& each) { return each.name == setting; });
        if (found == type->settings.end())
        {
            return false;
        }
        const bool fits = (found->kind == kind::name || found->kind == kind::clip)
                              ? value.is_string()
                              : (found->kind == kind::number ? value.is_number() && std::isfinite(value.get<double>())
                                                             : value.is_boolean());
        if (!fits)
        {
            return false;
        }
        modify();
        (*find_node(id))[std::string{setting}] = value.is_number() ? number(value.get<float>()) : value;
        return true;
    }

    bool audio_graph_document::clear_setting(std::string_view id, std::string_view setting)
    {
        const json* found = node(id);
        if (found == nullptr || setting == "id" || setting == "type" || setting == "inputs" || setting == "editor" ||
            !found->contains(std::string{setting}))
        {
            return false;
        }
        modify();
        find_node(id)->erase(std::string{setting});
        return true;
    }

    bool audio_graph_document::closes_cycle(std::string_view to, std::string_view input, std::string_view from) const
    {
        // A delay's in is read only when it is written, after every node has been read, so it breaks the cycle.
        if (input == "in" && node_type(to) == "delay")
        {
            return false;
        }
        std::vector<std::string> pending{std::string{from}};
        std::set<std::string, std::less<>> seen;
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
            // Reading a delay reads its time and every input but its in.
            const bool delay = found->value("type", std::string{}) == "delay";
            if (const auto inputs = found->find("inputs"); inputs != found->end() && inputs->is_object())
            {
                for (const auto& [name, value] : inputs->items())
                {
                    if (delay && name == "in")
                    {
                        continue;
                    }
                    if (const std::optional<audio_graph_source> source = parse_audio_graph_source(value))
                    {
                        pending.push_back(source->node);
                    }
                }
            }
        }
        return false;
    }

    bool audio_graph_document::connect(std::string_view id,
                                       std::string_view input,
                                       const audio_graph_source& source,
                                       std::string* refusal)
    {
        const auto refuse = [refusal](std::string why)
        {
            if (refusal != nullptr)
            {
                *refusal = std::move(why);
            }
            return false;
        };
        const audio_graph_node_type* type = find_audio_graph_node_type(node_type(id));
        const audio_graph_node_type* from = find_audio_graph_node_type(node_type(source.node));
        if (type == nullptr || from == nullptr)
        {
            return refuse("there is no node '" + std::string{type == nullptr ? id : source.node} + "'");
        }
        if (!has_input(*type, input))
        {
            return refuse("the node '" + std::string{id} + "' has no input '" + std::string{input} + "'");
        }
        if (from->outputs.empty())
        {
            return refuse("the node '" + source.node + "' has no output");
        }
        const bool output_fits =
            source.output.empty()
                ? from->outputs.size() == 1
                : std::find(from->outputs.begin(), from->outputs.end(), source.output) != from->outputs.end();
        if (!output_fits)
        {
            return refuse(source.output.empty()
                              ? "the node '" + source.node + "' has several outputs: connect one of them"
                              : "the node '" + source.node + "' has no output '" + source.output + "'");
        }
        if (closes_cycle(id, input, source.node))
        {
            return refuse("that connection would close a cycle that passes through no delay's in");
        }
        json value = json::object();
        value["from"] = source.node;
        if (!source.output.empty())
        {
            value["output"] = source.output;
        }
        modify();
        json& target = *find_node(id);
        if (!target.contains("inputs") || !target["inputs"].is_object())
        {
            target["inputs"] = json::object();
        }
        target["inputs"][std::string{input}] = std::move(value);
        return true;
    }

    bool audio_graph_document::set_constant(std::string_view id, std::string_view input, float value)
    {
        const audio_graph_node_type* type = find_audio_graph_node_type(node_type(id));
        if (type == nullptr || !has_input(*type, input) || !std::isfinite(value))
        {
            return false;
        }
        modify();
        json& target = *find_node(id);
        if (!target.contains("inputs") || !target["inputs"].is_object())
        {
            target["inputs"] = json::object();
        }
        target["inputs"][std::string{input}] = number(value);
        return true;
    }

    bool audio_graph_document::clear_input(std::string_view id, std::string_view input)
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
        json& target = *find_node(id);
        target["inputs"].erase(std::string{input});
        if (target["inputs"].empty())
        {
            target.erase("inputs");
        }
        return true;
    }

    json audio_graph_document::input(std::string_view id, std::string_view input) const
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

    void audio_graph_document::select(std::string_view id)
    {
        m_selection = node(id) != nullptr ? std::string{id} : std::string{};
    }

    std::vector<audio_graph_parameter_info> audio_graph_document::parameters() const
    {
        std::vector<audio_graph_parameter_info> found;
        for (const std::string& id : node_ids())
        {
            const json& each = *node(id);
            if (each.value("type", std::string{}) != "parameter" || !each.contains("name") || !each["name"].is_string())
            {
                continue;
            }
            const auto read = [&each](const char* key, float fallback)
            { return each.contains(key) && each[key].is_number() ? each[key].get<float>() : fallback; };
            audio_graph_parameter_info parameter;
            parameter.name = each["name"].get<std::string>();
            parameter.initial = read("default", 0.0f);
            parameter.min = read("min", 0.0f);
            parameter.max = std::max(read("max", 1.0f), parameter.min);
            found.push_back(std::move(parameter));
        }
        return found;
    }

    std::vector<std::string> audio_graph_document::triggers() const
    {
        std::vector<std::string> found;
        for (const std::string& id : node_ids())
        {
            const json& each = *node(id);
            if (each.value("type", std::string{}) == "trigger" && each.contains("name") && each["name"].is_string())
            {
                found.push_back(each["name"].get<std::string>());
            }
        }
        return found;
    }

    std::optional<core::audio_graph_program> audio_graph_document::compile(std::string_view label,
                                                                           audio_graph_diagnostic& diagnostic) const
    {
#if ALPHA_WITH_AUDIO
        std::string error;
        std::optional<core::audio_graph_program> program = assets::load_audio_graph_program(text(), label, error);
        diagnostic = program ? audio_graph_diagnostic{} : diagnose_audio_graph_error(error);
        return program;
#else
        diagnostic = audio_graph_diagnostic{std::string{label} + ": the engine is built without audio", {}};
        return std::nullopt;
#endif
    }

    void audio_graph_document::changed() noexcept
    {
        ++m_revision;
    }

    bool same_audio_graph(const assets::audio_graph& a, const assets::audio_graph& b)
    {
        if (a.nodes.size() != b.nodes.size())
        {
            return false;
        }
        const auto same_input = [](const assets::audio_graph_input& x, const assets::audio_graph_input& y)
        { return x.from == y.from && x.output == y.output && (!x.from.empty() || x.constant == y.constant); };
        for (const assets::audio_graph_node& node : a.nodes)
        {
            const auto other =
                std::find_if(b.nodes.begin(),
                             b.nodes.end(),
                             [&node](const assets::audio_graph_node& each) { return each.id == node.id; });
            if (other == b.nodes.end() || other->type != node.type || other->name != node.name ||
                other->initial != node.initial || other->min != node.min || other->max != node.max ||
                other->loop != node.loop || other->autoplay != node.autoplay ||
                other->inputs.size() != node.inputs.size())
            {
                return false;
            }
            for (const auto& [name, input] : node.inputs)
            {
                const auto found = other->inputs.find(name);
                if (found == other->inputs.end() || !same_input(input, found->second))
                {
                    return false;
                }
            }
        }
        return true;
    }

    std::vector<std::string> build_click_audio_graph(audio_graph_document& document)
    {
        document.reset();
        std::vector<std::string> texts{document.text()};
        const auto step = [&document, &texts]
        {
            document.settle();
            texts.push_back(document.text());
        };
        const auto at = [](float column, float row) { return core::math::vec2{column * 220.0f, row * 150.0f}; };

        // The click's inputs: its pitch, which the game sets, and the click itself, which it fires.
        std::string error;
        const std::string pitch = document.add_node("parameter", at(0, 0));
        document.rename_node(pitch, "pitch", error);
        document.set_setting("pitch", "name", "pitch");
        document.set_setting("pitch", "default", 1200);
        document.set_setting("pitch", "min", 200);
        document.set_setting("pitch", "max", 4000);
        step();
        const std::string click = document.add_node("trigger", at(0, 1));
        document.rename_node(click, "click", error);
        document.set_setting("click", "name", "click");
        step();

        // The tone's body and the tick's snap, each an envelope from the click.
        const std::string body = document.add_node("envelope", at(1, 0));
        document.rename_node(body, "body", error);
        document.connect("body", "trigger", {"click", {}});
        document.set_constant("body", "attack", 0.002f);
        document.set_constant("body", "decay", 0.06f);
        document.set_constant("body", "sustain", 0.0f);
        document.set_constant("body", "release_time", 0.0f);
        step();
        const std::string snap = document.add_node("envelope", at(1, 1));
        document.rename_node(snap, "snap", error);
        document.connect("snap", "trigger", {"click", {}});
        document.set_constant("snap", "attack", 0.0005f);
        document.set_constant("snap", "decay", 0.008f);
        document.set_constant("snap", "sustain", 0.0f);
        document.set_constant("snap", "release_time", 0.0f);
        step();

        // A triangle at the pitch, shaped by the body, and a noise shaped by the snap.
        const std::string tone = document.add_node("triangle", at(2, 0));
        document.rename_node(tone, "tone", error);
        document.connect("tone", "frequency", {"pitch", {}});
        document.connect("tone", "amplitude", {"body", {}});
        step();
        const std::string tick = document.add_node("noise", at(2, 1));
        document.rename_node(tick, "tick", error);
        document.connect("tick", "amplitude", {"snap", {}});
        step();

        // Mixed, turned down, and played.
        const std::string sum = document.add_node("mix", at(3, 0));
        document.rename_node(sum, "sum", error);
        document.connect("sum", "in1", {"tone", {}});
        document.connect("sum", "in2", {"tick", {}});
        step();
        const std::string level = document.add_node("gain", at(4, 0));
        document.rename_node(level, "level", error);
        document.connect("level", "in", {"sum", {}});
        document.set_constant("level", "gain", 0.4f);
        step();
        document.move_node("out", at(5, 0));
        document.connect("out", "in", {"level", {}});
        step();
        return texts;
    }
} // namespace editor
