// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/state_tree_document.hpp>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/ai/state_tree.hpp>
#include <runtime/components/state_tree_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        constexpr std::string_view k_extension = ".statetree.json";

        bool is_state_tree_file(std::string_view path)
        {
            return path.size() > k_extension.size() && path.substr(path.size() - k_extension.size()) == k_extension;
        }

        // A value of a blackboard default or a leaf argument as the file holds one: a boolean, a finite number, a
        // string or an array of three finite numbers.
        bool is_blackboard_value(const json& value)
        {
            if (value.is_boolean() || value.is_string())
            {
                return true;
            }
            if (value.is_number())
            {
                return std::isfinite(value.get<double>());
            }
            if (value.is_array() && value.size() == 3)
            {
                return std::all_of(value.begin(),
                                   value.end(),
                                   [](const json& component)
                                   { return component.is_number() && std::isfinite(component.get<double>()); });
            }
            return false;
        }

        std::string value_text(const json& value)
        {
            return value.dump();
        }

        // The names of the state @p state and of every state below it.
        void collect_names(const json& state, std::vector<std::string>& names)
        {
            if (!state.is_object())
            {
                return;
            }
            if (const auto name = state.find("name"); name != state.end() && name->is_string())
            {
                names.push_back(name->get<std::string>());
            }
            if (const auto children = state.find("children"); children != state.end() && children->is_array())
            {
                for (const json& child : *children)
                {
                    collect_names(child, names);
                }
            }
        }

        void collect_paths(const json& state, state_path& path, std::vector<state_path>& paths)
        {
            paths.push_back(path);
            if (const auto children = state.find("children"); children != state.end() && children->is_array())
            {
                for (std::size_t index = 0; index < children->size(); ++index)
                {
                    path.push_back(index);
                    collect_paths((*children)[index], path, paths);
                    path.pop_back();
                }
            }
        }

        // Calls @p visit with every transition of @p state and the states below it, the list it is in and its index.
        template<typename Visit>
        void each_transition_list(json& state, const Visit& visit)
        {
            if (!state.is_object())
            {
                return;
            }
            if (const auto transitions = state.find("transitions");
                transitions != state.end() && transitions->is_array())
            {
                visit(*transitions);
            }
            if (const auto children = state.find("children"); children != state.end() && children->is_array())
            {
                for (json& child : *children)
                {
                    each_transition_list(child, visit);
                }
            }
        }

        const char* trigger_text(std::string_view on)
        {
            if (on == "success")
            {
                return "on success";
            }
            if (on == "failure")
            {
                return "on failure";
            }
            if (on == "condition")
            {
                return "when";
            }
            if (on == "event")
            {
                return "on event";
            }
            if (on == "delay")
            {
                return "after";
            }
            return "on";
        }
    } // namespace

    const char* leaf_list_key(state_leaf_list list) noexcept
    {
        switch (list)
        {
        case state_leaf_list::conditions:
            return "conditions";
        case state_leaf_list::tasks:
            return "tasks";
        case state_leaf_list::evaluators:
            return "evaluators";
        }
        return "tasks";
    }

    state_leaf_kind leaf_kind_of(const json& leaf)
    {
        if (leaf.is_object())
        {
            if (leaf.contains("script"))
            {
                return state_leaf_kind::script;
            }
            if (leaf.contains("condition"))
            {
                return state_leaf_kind::condition;
            }
        }
        return state_leaf_kind::task;
    }

    std::string leaf_name_of(const json& leaf)
    {
        if (!leaf.is_object())
        {
            return {};
        }
        for (const char* key : {"task", "condition", "script"})
        {
            if (const auto found = leaf.find(key); found != leaf.end() && found->is_string())
            {
                return found->get<std::string>();
            }
        }
        return {};
    }

    json make_leaf(state_leaf_kind kind, std::string_view name)
    {
        switch (kind)
        {
        case state_leaf_kind::task:
            return json{{"task", name}};
        case state_leaf_kind::condition:
            return json{{"condition", name}};
        case state_leaf_kind::script:
            return json{{"script", name}};
        }
        return json{{"task", name}};
    }

    std::string describe_leaf(const json& leaf)
    {
        const state_leaf_kind kind = leaf_kind_of(leaf);
        std::string text = kind == state_leaf_kind::script ? "script " + leaf_name_of(leaf) : leaf_name_of(leaf);
        if (text.empty())
        {
            text = "(unnamed)";
        }
        std::string args;
        if (const auto found = leaf.is_object() ? leaf.find("args") : leaf.end();
            leaf.is_object() && found != leaf.end() && found->is_object())
        {
            for (const auto& [key, value] : found->items())
            {
                if (!args.empty())
                {
                    args += ", ";
                }
                args += key + "=" + value_text(value);
            }
        }
        if (kind == state_leaf_kind::script)
        {
            return args.empty() ? text : text + " (" + args + ")";
        }
        return text + "(" + args + ")";
    }

    std::vector<std::string> registered_leaf_names(state_leaf_kind kind)
    {
        if (kind == state_leaf_kind::script)
        {
            return {};
        }
        // The registry lists no names, but hands each registration's code to a visitor with a label naming it
        // ("behaviour tree task 'set'"), which is where the names are read from.
        const std::string_view prefix =
            kind == state_leaf_kind::task ? "behaviour tree task '" : "behaviour tree condition '";
        std::vector<std::string> names;
        runtime::ai::leaf_registry::instance().visit_code(
            [&names, prefix](const void*, std::string_view holder)
            {
                if (holder.size() > prefix.size() + 1 && holder.substr(0, prefix.size()) == prefix &&
                    holder.back() == '\'')
                {
                    names.emplace_back(holder.substr(prefix.size(), holder.size() - prefix.size() - 1));
                }
            });
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        return names;
    }

    json make_transition(assets::state_transition_trigger trigger, std::string_view target)
    {
        json transition{{"on", assets::state_transition_trigger_name(trigger)}};
        switch (trigger)
        {
        case assets::state_transition_trigger::success:
        case assets::state_transition_trigger::failure:
            break;
        case assets::state_transition_trigger::condition:
            transition["condition"] = make_leaf(state_leaf_kind::condition, "is_set");
            transition["condition"]["args"] = json{{"key", "target"}};
            break;
        case assets::state_transition_trigger::event:
            transition["event"] = "event";
            break;
        case assets::state_transition_trigger::delay:
            transition["seconds"] = 1.0;
            break;
        }
        transition["to"] = target;
        return transition;
    }

    std::string describe_transition(const json& transition)
    {
        if (!transition.is_object())
        {
            return "(not a transition)";
        }
        const std::string on = transition.value("on", std::string{});
        std::string text = trigger_text(on);
        if (on == "condition")
        {
            if (const auto condition = transition.find("condition"); condition != transition.end())
            {
                text += " " + describe_leaf(*condition);
            }
        }
        else if (on == "event")
        {
            text += " " + transition.value("event", std::string{});
        }
        else if (on == "delay")
        {
            const auto seconds = transition.find("seconds");
            text += " " + (seconds != transition.end() ? value_text(*seconds) : std::string{"?"}) + " s";
        }
        else if (on != "success" && on != "failure")
        {
            text += " " + on;
        }
        return text + " > " + transition.value("to", std::string{"?"});
    }

    state_tree_diagnostic diagnose_state_tree_error(std::string_view error)
    {
        state_tree_diagnostic diagnostic{std::string{error}, std::nullopt};
        constexpr std::string_view marker = "the state '";
        const std::size_t at = error.rfind(marker);
        if (at != std::string_view::npos)
        {
            const std::size_t start = at + marker.size();
            const std::size_t end = error.find('\'', start);
            if (end != std::string_view::npos)
            {
                diagnostic.state = std::string{error.substr(start, end - start)};
            }
        }
        return diagnostic;
    }

    void state_tree_document::reset()
    {
        m_json = json{{"format", assets::state_tree_format},
                      {"version", assets::state_tree_version},
                      {"root", json{{"name", "root"}}}};
        m_path.clear();
        m_selection.clear();
        m_undo.clear();
        m_redo.clear();
        m_undo_states.clear();
        m_redo_states.clear();
        m_open_change = false;
        m_state = m_next_state++;
        m_saved_state = m_state;
        changed();
    }

    bool state_tree_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        json tree = json::parse(text, nullptr, false);
        if (tree.is_discarded() || !tree.is_object())
        {
            error = "'" + path + "' is not JSON";
            return false;
        }
        const auto format = tree.find("format");
        if (format == tree.end() || !format->is_string() || format->get<std::string>() != assets::state_tree_format)
        {
            error = "'" + path + "' is not a state tree";
            return false;
        }
        if (!tree.contains("root") || !tree["root"].is_object())
        {
            error = "'" + path + "' has no root state";
            return false;
        }
        reset();
        m_json = std::move(tree);
        m_path = path;
        changed();
        return true;
    }

    bool state_tree_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the state tree has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool state_tree_document::save_as(const std::string& path, std::string& error)
    {
        if (!is_state_tree_file(path))
        {
            error = "a state tree's file name ends in " + std::string{k_extension};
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

    std::string state_tree_document::text() const
    {
        return m_json.dump(4) + "\n";
    }

    json& state_tree_document::modify()
    {
        if (!m_open_change)
        {
            m_undo.push_back(m_json);
            m_undo_states.push_back(m_state);
            m_redo.clear();
            m_redo_states.clear();
            m_state = m_next_state++;
            m_open_change = true;
        }
        changed();
        return m_json;
    }

    void state_tree_document::undo()
    {
        if (m_undo.empty())
        {
            return;
        }
        m_redo.push_back(std::move(m_json));
        m_redo_states.push_back(m_state);
        m_json = std::move(m_undo.back());
        m_state = m_undo_states.back();
        m_undo.pop_back();
        m_undo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    void state_tree_document::redo()
    {
        if (m_redo.empty())
        {
            return;
        }
        m_undo.push_back(std::move(m_json));
        m_undo_states.push_back(m_state);
        m_json = std::move(m_redo.back());
        m_state = m_redo_states.back();
        m_redo.pop_back();
        m_redo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    std::vector<state_path> state_tree_document::states() const
    {
        std::vector<state_path> paths;
        const auto root = m_json.find("root");
        if (root == m_json.end() || !root->is_object())
        {
            return paths;
        }
        state_path path;
        collect_paths(*root, path, paths);
        return paths;
    }

    const json* state_tree_document::state(const state_path& path) const
    {
        const auto root = m_json.find("root");
        if (root == m_json.end() || !root->is_object())
        {
            return nullptr;
        }
        const json* at = &*root;
        for (const std::size_t index : path)
        {
            const auto children = at->find("children");
            if (children == at->end() || !children->is_array() || index >= children->size() ||
                !(*children)[index].is_object())
            {
                return nullptr;
            }
            at = &(*children)[index];
        }
        return at;
    }

    json* state_tree_document::find_state_for_edit(const state_path& path)
    {
        if (state(path) == nullptr)
        {
            return nullptr;
        }
        json* at = &modify()["root"];
        for (const std::size_t index : path)
        {
            at = &(*at)["children"][index];
        }
        return at;
    }

    std::string state_tree_document::state_name(const state_path& path) const
    {
        const json* found = state(path);
        if (found == nullptr)
        {
            return {};
        }
        const auto name = found->find("name");
        return name != found->end() && name->is_string() ? name->get<std::string>() : std::string{};
    }

    std::size_t state_tree_document::child_count(const state_path& path) const
    {
        const json* found = state(path);
        if (found == nullptr)
        {
            return 0;
        }
        const auto children = found->find("children");
        return children != found->end() && children->is_array() ? children->size() : 0;
    }

    std::optional<state_path> state_tree_document::find_state(std::string_view name) const
    {
        for (const state_path& path : states())
        {
            if (state_name(path) == name)
            {
                return path;
            }
        }
        return std::nullopt;
    }

    std::vector<std::string> state_tree_document::state_names() const
    {
        std::vector<std::string> names;
        if (const auto root = m_json.find("root"); root != m_json.end())
        {
            collect_names(*root, names);
        }
        return names;
    }

    std::string state_tree_document::unique_state_name(std::string_view base) const
    {
        const std::vector<std::string> names = state_names();
        const auto taken = [&names](const std::string& name)
        { return std::find(names.begin(), names.end(), name) != names.end(); };
        std::string name{base.empty() ? std::string_view{"state"} : base};
        if (!taken(name))
        {
            return name;
        }
        for (int number = 2;; ++number)
        {
            std::string candidate = name + std::to_string(number);
            if (!taken(candidate))
            {
                return candidate;
            }
        }
    }

    std::optional<state_path> state_tree_document::add_state(const state_path& parent, std::string_view name)
    {
        if (state(parent) == nullptr)
        {
            return std::nullopt;
        }
        const std::string unique = unique_state_name(name);
        json& children = (*find_state_for_edit(parent))["children"];
        if (!children.is_array())
        {
            children = json::array();
        }
        children.push_back(json{{"name", unique}});
        state_path path = parent;
        path.push_back(children.size() - 1);
        select(path);
        return path;
    }

    bool state_tree_document::remove_state(const state_path& path)
    {
        if (path.empty() || state(path) == nullptr)
        {
            return false;
        }
        std::vector<std::string> removed;
        collect_names(*state(path), removed);
        state_path parent = path;
        parent.pop_back();
        json& tree = modify();
        json* at = &tree["root"];
        for (const std::size_t index : parent)
        {
            at = &(*at)["children"][index];
        }
        json& children = (*at)["children"];
        children.erase(children.begin() + static_cast<std::ptrdiff_t>(path.back()));
        if (children.empty())
        {
            at->erase("children");
        }
        // Every transition into a removed state goes with it, so the tree still parses.
        each_transition_list(
            tree["root"],
            [&removed](json& transitions)
            {
                for (std::size_t index = transitions.size(); index-- > 0;)
                {
                    const json& transition = transitions[index];
                    if (transition.is_object() && transition.contains("to") && transition["to"].is_string() &&
                        std::find(removed.begin(), removed.end(), transition["to"].get<std::string>()) != removed.end())
                    {
                        transitions.erase(transitions.begin() + static_cast<std::ptrdiff_t>(index));
                    }
                }
            });
        // A state's transitions list left empty is dropped.
        std::vector<state_path> paths = states();
        for (const state_path& each : paths)
        {
            json* edited = &tree["root"];
            for (const std::size_t index : each)
            {
                edited = &(*edited)["children"][index];
            }
            if (const auto transitions = edited->find("transitions");
                transitions != edited->end() && transitions->is_array() && transitions->empty())
            {
                edited->erase("transitions");
            }
        }
        select(parent);
        return true;
    }

    bool state_tree_document::rename_state(const state_path& path, std::string_view name)
    {
        const json* found = state(path);
        if (found == nullptr || name.empty())
        {
            return false;
        }
        const std::string old_name = state_name(path);
        if (old_name == name || find_state(name).has_value())
        {
            return false;
        }
        (*find_state_for_edit(path))["name"] = name;
        each_transition_list(modify()["root"],
                             [&old_name, name](json& transitions)
                             {
                                 for (json& transition : transitions)
                                 {
                                     if (transition.is_object() && transition.contains("to") &&
                                         transition["to"] == old_name)
                                     {
                                         transition["to"] = name;
                                     }
                                 }
                             });
        return true;
    }

    std::optional<state_path> state_tree_document::move_state(const state_path& path, std::size_t index)
    {
        if (path.empty() || state(path) == nullptr)
        {
            return std::nullopt;
        }
        state_path parent = path;
        parent.pop_back();
        const std::size_t count = child_count(parent);
        if (index >= count || index == path.back())
        {
            return std::nullopt;
        }
        json& children = (*find_state_for_edit(parent))["children"];
        json moved = std::move(children[path.back()]);
        children.erase(children.begin() + static_cast<std::ptrdiff_t>(path.back()));
        children.insert(children.begin() + static_cast<std::ptrdiff_t>(index), std::move(moved));
        state_path to = parent;
        to.push_back(index);
        select(to);
        return to;
    }

    const json* state_tree_document::find_list(const state_path& path, const char* key) const
    {
        const json* owner = &m_json;
        if (std::string_view{key} != "evaluators")
        {
            owner = state(path);
            if (owner == nullptr)
            {
                return nullptr;
            }
        }
        const auto list = owner->find(key);
        return list != owner->end() && list->is_array() ? &*list : nullptr;
    }

    json* state_tree_document::find_list_for_edit(const state_path& path, const char* key)
    {
        const bool evaluators = std::string_view{key} == "evaluators";
        if (!evaluators && state(path) == nullptr)
        {
            return nullptr;
        }
        json* owner = evaluators ? &modify() : find_state_for_edit(path);
        json& list = (*owner)[key];
        if (!list.is_array())
        {
            list = json::array();
        }
        return &list;
    }

    std::size_t state_tree_document::leaf_count(const state_path& path, state_leaf_list list) const
    {
        const json* found = find_list(path, leaf_list_key(list));
        return found != nullptr ? found->size() : 0;
    }

    const json* state_tree_document::leaf(const state_path& path, state_leaf_list list, std::size_t index) const
    {
        const json* found = find_list(path, leaf_list_key(list));
        return found != nullptr && index < found->size() ? &(*found)[index] : nullptr;
    }

    std::optional<std::size_t> state_tree_document::add_leaf(const state_path& path, state_leaf_list list, json leaf)
    {
        json* found = find_list_for_edit(path, leaf_list_key(list));
        if (found == nullptr)
        {
            return std::nullopt;
        }
        found->push_back(std::move(leaf));
        return found->size() - 1;
    }

    bool state_tree_document::set_leaf(const state_path& path, state_leaf_list list, std::size_t index, json leaf)
    {
        const json* current = this->leaf(path, list, index);
        if (current == nullptr || *current == leaf)
        {
            return false;
        }
        (*find_list_for_edit(path, leaf_list_key(list)))[index] = std::move(leaf);
        return true;
    }

    bool state_tree_document::remove_leaf(const state_path& path, state_leaf_list list, std::size_t index)
    {
        if (leaf(path, list, index) == nullptr)
        {
            return false;
        }
        const char* key = leaf_list_key(list);
        json* found = find_list_for_edit(path, key);
        found->erase(found->begin() + static_cast<std::ptrdiff_t>(index));
        if (found->empty())
        {
            json* owner = list == state_leaf_list::evaluators ? &modify() : find_state_for_edit(path);
            owner->erase(key);
        }
        return true;
    }

    bool state_tree_document::move_leaf(const state_path& path, state_leaf_list list, std::size_t index, std::size_t to)
    {
        const std::size_t count = leaf_count(path, list);
        if (index >= count || to >= count || index == to)
        {
            return false;
        }
        json* found = find_list_for_edit(path, leaf_list_key(list));
        json moved = std::move((*found)[index]);
        found->erase(found->begin() + static_cast<std::ptrdiff_t>(index));
        found->insert(found->begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        return true;
    }

    std::size_t state_tree_document::transition_count(const state_path& path) const
    {
        const json* found = find_list(path, "transitions");
        return found != nullptr ? found->size() : 0;
    }

    const json* state_tree_document::transition(const state_path& path, std::size_t index) const
    {
        const json* found = find_list(path, "transitions");
        return found != nullptr && index < found->size() ? &(*found)[index] : nullptr;
    }

    std::optional<std::size_t> state_tree_document::add_transition(const state_path& path, json transition)
    {
        json* found = find_list_for_edit(path, "transitions");
        if (found == nullptr)
        {
            return std::nullopt;
        }
        found->push_back(std::move(transition));
        return found->size() - 1;
    }

    bool state_tree_document::set_transition(const state_path& path, std::size_t index, json transition)
    {
        const json* current = this->transition(path, index);
        if (current == nullptr || *current == transition)
        {
            return false;
        }
        (*find_list_for_edit(path, "transitions"))[index] = std::move(transition);
        return true;
    }

    bool state_tree_document::remove_transition(const state_path& path, std::size_t index)
    {
        if (transition(path, index) == nullptr)
        {
            return false;
        }
        json* found = find_list_for_edit(path, "transitions");
        found->erase(found->begin() + static_cast<std::ptrdiff_t>(index));
        if (found->empty())
        {
            find_state_for_edit(path)->erase("transitions");
        }
        return true;
    }

    bool state_tree_document::move_transition(const state_path& path, std::size_t index, std::size_t to)
    {
        const std::size_t count = transition_count(path);
        if (index >= count || to >= count || index == to)
        {
            return false;
        }
        json* found = find_list_for_edit(path, "transitions");
        json moved = std::move((*found)[index]);
        found->erase(found->begin() + static_cast<std::ptrdiff_t>(index));
        found->insert(found->begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        return true;
    }

    std::vector<std::string> state_tree_document::blackboard_keys() const
    {
        std::vector<std::string> keys;
        if (const auto board = m_json.find("blackboard"); board != m_json.end() && board->is_object())
        {
            for (const auto& [key, value] : board->items())
            {
                keys.push_back(key);
            }
        }
        return keys;
    }

    const json* state_tree_document::blackboard_value(std::string_view key) const
    {
        const auto board = m_json.find("blackboard");
        if (board == m_json.end() || !board->is_object())
        {
            return nullptr;
        }
        const auto found = board->find(std::string{key});
        return found != board->end() ? &*found : nullptr;
    }

    bool state_tree_document::set_blackboard_value(std::string_view key, json value)
    {
        if (key.empty() || !is_blackboard_value(value))
        {
            return false;
        }
        if (const json* current = blackboard_value(key); current != nullptr && *current == value)
        {
            return false;
        }
        json& board = modify()["blackboard"];
        if (!board.is_object())
        {
            board = json::object();
        }
        board[std::string{key}] = std::move(value);
        return true;
    }

    bool state_tree_document::rename_blackboard_key(std::string_view key, std::string_view to)
    {
        if (to.empty() || key == to || blackboard_value(key) == nullptr || blackboard_value(to) != nullptr)
        {
            return false;
        }
        // Rebuilt in order, so the key keeps its place in the file.
        json& board = modify()["blackboard"];
        json renamed = json::object();
        for (auto& [name, value] : board.items())
        {
            renamed[name == key ? std::string{to} : name] = std::move(value);
        }
        board = std::move(renamed);
        return true;
    }

    bool state_tree_document::remove_blackboard_key(std::string_view key)
    {
        if (blackboard_value(key) == nullptr)
        {
            return false;
        }
        json& tree = modify();
        tree["blackboard"].erase(std::string{key});
        if (tree["blackboard"].empty())
        {
            tree.erase("blackboard");
        }
        return true;
    }

    void state_tree_document::select(const state_path& path)
    {
        if (state(path) != nullptr)
        {
            m_selection = path;
            return;
        }
        // The nearest state above that still is one.
        state_path parent = path;
        while (!parent.empty() && state(parent) == nullptr)
        {
            parent.pop_back();
        }
        m_selection = parent;
    }

    std::optional<assets::state_tree> state_tree_document::parse(std::string_view label,
                                                                 state_tree_diagnostic& diagnostic) const
    {
        std::string error;
        std::optional<assets::state_tree> tree = assets::parse_state_tree(text(), label, &error);
        diagnostic = tree.has_value() ? state_tree_diagnostic{} : diagnose_state_tree_error(error);
        return tree;
    }

    void state_tree_document::changed() noexcept
    {
        ++m_revision;
    }

    state_tree_live read_state_tree(const runtime::ai::state_tree_instance& instance)
    {
        state_tree_live live;
        const assets::state_tree& tree = instance.tree();
        for (const std::uint32_t index : instance.active_path())
        {
            if (index < tree.states.size())
            {
                live.active_path.push_back(tree.states[index].name);
            }
        }
        live.state_seconds = instance.state_seconds();
        live.ticks = instance.ticks();
        live.transitions = instance.transitions();
        for (const auto& [key, value] : instance.board().entries())
        {
            blackboard_row row;
            row.key = key;
            row.kind = kind_of(value);
            row.text = runtime::ai::describe(value);
            row.value = value;
            live.blackboard.push_back(std::move(row));
        }
        return live;
    }

    std::string describe_active_path(const state_tree_live& live)
    {
        std::string text;
        for (const std::string& name : live.active_path)
        {
            if (!text.empty())
            {
                text += " > ";
            }
            text += name;
        }
        return text;
    }

    std::vector<runtime::node_handle> state_tree_nodes(runtime::scene_manager& scenes)
    {
        std::vector<runtime::node_handle> found;
        for (std::size_t index = 0; index < scenes.scene_count(); ++index)
        {
            runtime::scene& scene = scenes.scene_at(index);
            if (!scenes.is_enabled(scene))
            {
                continue;
            }
            scene.each<runtime::state_tree_component>(
                [&found](runtime::node& owner, runtime::state_tree_component&)
                {
                    if (owner.is_effective_active() && !owner.is_destroy_pending())
                    {
                        found.push_back(owner.handle());
                    }
                });
        }
        return found;
    }
} // namespace editor
