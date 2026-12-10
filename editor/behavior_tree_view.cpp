// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/behavior_tree_view.hpp>

#include <cstdio>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/components/behavior_tree_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        // @p seconds as a duration: "1 s", "0.25 s".
        std::string seconds_text(float seconds)
        {
            char text[32]{};
            std::snprintf(text, sizeof(text), "%g s", static_cast<double>(seconds));
            return text;
        }

        // A number as the details show it: "0.1", "2".
        std::string number_text(float number)
        {
            char text[32]{};
            std::snprintf(text, sizeof(text), "%g", static_cast<double>(number));
            return text;
        }

        // A utility selector's hysteresis and cooldown: "hysteresis 0.1, cooldown 2 s"; empty when both are 0.
        std::string utility_selector_text(const assets::behavior_tree_node& node)
        {
            std::string text;
            if (node.hysteresis > 0.0f)
            {
                text = "hysteresis " + number_text(node.hysteresis);
            }
            if (node.seconds > 0.0f)
            {
                text += (text.empty() ? "cooldown " : ", cooldown ") + seconds_text(node.seconds);
            }
            return text;
        }

        // What scores @p child of a utility selector: "weight 2: hunger, distance food".
        std::string utility_text(const assets::behavior_tree_node& child)
        {
            std::string text = "weight " + number_text(child.utility.weight);
            bool first = true;
            for (const assets::utility_consideration& consideration : child.utility.considerations)
            {
                text += first ? ": " : ", ";
                first = false;
                text += consideration.name.empty()
                            ? std::string{assets::utility_input_name(consideration.input)} + " " + consideration.key
                            : consideration.name;
            }
            return text;
        }

        // A leaf's task, condition or script, then its arguments: "move_to (key = \"target\")".
        std::string leaf_text(const assets::behavior_tree_node& node)
        {
            std::string text = node.leaf.empty() ? "script " + node.script : node.leaf;
            if (!node.args.empty())
            {
                text += " (";
                bool first = true;
                for (const auto& [name, value] : node.args)
                {
                    if (!first)
                    {
                        text += ", ";
                    }
                    first = false;
                    text += name + " = " + runtime::ai::describe(runtime::ai::to_blackboard_value(value));
                }
                text += ")";
            }
            return text;
        }

        std::string detail_of(const assets::behavior_tree_node& node)
        {
            using assets::behavior_node_type;
            switch (node.type)
            {
            case behavior_node_type::parallel:
                return node.parallel_all ? "succeeds once every child has" : "succeeds once one child has";
            case behavior_node_type::utility_selector:
                return utility_selector_text(node);
            case behavior_node_type::repeat:
                return node.count == 0 ? "for ever" : std::to_string(node.count) + " times";
            case behavior_node_type::cooldown:
            case behavior_node_type::timeout:
            case behavior_node_type::wait:
                return seconds_text(node.seconds);
            case behavior_node_type::task:
            case behavior_node_type::condition:
                return leaf_text(node);
            case behavior_node_type::sequence:
            case behavior_node_type::reactive_sequence:
            case behavior_node_type::selector:
            case behavior_node_type::inverter:
            case behavior_node_type::succeeder:
                return {};
            }
            return {};
        }

        blackboard_row row_of(const std::string& key, runtime::ai::blackboard_value value)
        {
            blackboard_row row;
            row.key = key;
            row.kind = kind_of(value);
            row.text = runtime::ai::describe(value);
            row.value = std::move(value);
            return row;
        }

        // Whether a change of a key's value from @p before to @p after is one describe_changes reports: any
        // change of kind, and a change of value but for a number's or a vector's.
        bool reported_change(const blackboard_row& before, const blackboard_row& after)
        {
            if (before.kind != after.kind)
            {
                return true;
            }
            if (after.kind == blackboard_kind::number || after.kind == blackboard_kind::vector)
            {
                return false;
            }
            return before.value != after.value;
        }
    } // namespace

    blackboard_kind kind_of(const runtime::ai::blackboard_value& value) noexcept
    {
        return std::visit(
            [](const auto& held) -> blackboard_kind
            {
                using held_type = std::decay_t<decltype(held)>;
                if constexpr (std::is_same_v<held_type, bool>)
                {
                    return blackboard_kind::boolean;
                }
                else if constexpr (std::is_same_v<held_type, double>)
                {
                    return blackboard_kind::number;
                }
                else if constexpr (std::is_same_v<held_type, std::string>)
                {
                    return blackboard_kind::string;
                }
                else if constexpr (std::is_same_v<held_type, core::math::vec3>)
                {
                    return blackboard_kind::vector;
                }
                else if constexpr (std::is_same_v<held_type, runtime::node_handle>)
                {
                    return blackboard_kind::node;
                }
                else
                {
                    return blackboard_kind::nothing;
                }
            },
            value);
    }

    const char* kind_name(blackboard_kind kind) noexcept
    {
        switch (kind)
        {
        case blackboard_kind::nothing:
            return "nothing";
        case blackboard_kind::boolean:
            return "boolean";
        case blackboard_kind::number:
            return "number";
        case blackboard_kind::string:
            return "string";
        case blackboard_kind::vector:
            return "vector";
        case blackboard_kind::node:
            return "node";
        }
        return "nothing";
    }

    bool is_editable(blackboard_kind kind) noexcept
    {
        return kind == blackboard_kind::boolean || kind == blackboard_kind::number || kind == blackboard_kind::string ||
               kind == blackboard_kind::vector;
    }

    runtime::ai::blackboard_value default_value(blackboard_kind kind)
    {
        switch (kind)
        {
        case blackboard_kind::boolean:
            return false;
        case blackboard_kind::number:
            return 0.0;
        case blackboard_kind::string:
            return std::string{};
        case blackboard_kind::vector:
            return core::math::vec3{0.0f, 0.0f, 0.0f};
        case blackboard_kind::nothing:
        case blackboard_kind::node:
            return std::monostate{};
        }
        return std::monostate{};
    }

    behavior_tree_view make_view(const assets::behavior_tree& tree)
    {
        behavior_tree_view view;
        view.row_of_node.assign(tree.nodes.size(), behavior_tree_view::no_row);
        if (!tree.nodes.empty())
        {
            // Depth first from the root, children in order: a stack of the nodes still to list, each with its
            // parent's row, the last child pushed first.
            struct pending
            {
                std::uint32_t node;
                std::size_t parent;
                int depth;
            };
            std::vector<pending> stack{{0, behavior_tree_view::no_row, 0}};
            while (!stack.empty())
            {
                const pending next = stack.back();
                stack.pop_back();
                if (view.row_of_node[next.node] != behavior_tree_view::no_row)
                {
                    continue;
                }
                const assets::behavior_tree_node& node = tree.nodes[next.node];
                const std::size_t row_index = view.rows.size();
                behavior_tree_row& row = view.rows.emplace_back();
                row.node = next.node;
                row.depth = next.depth;
                row.type = std::string{assets::behavior_node_type_name(node.type)};
                row.name = node.name;
                row.detail = detail_of(node);
                view.row_of_node[next.node] = row_index;
                if (next.parent != behavior_tree_view::no_row)
                {
                    view.rows[next.parent].children.push_back(row_index);
                    if (tree.nodes[view.rows[next.parent].node].type == assets::behavior_node_type::utility_selector)
                    {
                        row.utility = utility_text(node);
                    }
                }
                for (auto child = node.children.rbegin(); child != node.children.rend(); ++child)
                {
                    // A child comes after its parent in a well-formed tree, and has one parent; anything else is
                    // left out, so the walk ends whatever the tree holds.
                    if (*child > next.node && *child < tree.nodes.size())
                    {
                        stack.push_back({*child, row_index, next.depth + 1});
                    }
                }
            }
        }
        for (const auto& [key, value] : tree.blackboard)
        {
            view.blackboard.push_back(row_of(key, runtime::ai::to_blackboard_value(value)));
        }
        return view;
    }

    void read_instance(behavior_tree_view& view, const runtime::ai::tree_instance& instance)
    {
        view.live = true;
        view.ticks = instance.ticks();
        view.elapsed_seconds = instance.elapsed_seconds();
        view.root_status = instance.last_status();
        const std::span<const runtime::ai::node_state> states = instance.node_states();
        for (behavior_tree_row& row : view.rows)
        {
            row.on_active_path = false;
            if (row.node < states.size())
            {
                const runtime::ai::node_state& state = states[row.node];
                row.status = state.last;
                row.running = state.running;
                row.last_tick = state.last_tick;
                row.reached = state.last_tick != 0 && state.last_tick == view.ticks;
                row.score = state.score;
            }
        }
        view.active_path.clear();
        for (const std::uint32_t node : instance.active_path())
        {
            if (node < view.row_of_node.size() && view.row_of_node[node] != behavior_tree_view::no_row)
            {
                const std::size_t row = view.row_of_node[node];
                view.rows[row].on_active_path = true;
                view.active_path.push_back(row);
            }
        }
        view.blackboard.clear();
        for (const auto& [key, value] : instance.board().entries())
        {
            view.blackboard.push_back(row_of(key, value));
        }
    }

    behavior_tree_view make_view(const runtime::ai::tree_instance& instance)
    {
        behavior_tree_view view = make_view(instance.tree());
        read_instance(view, instance);
        return view;
    }

    const std::string& label_of(const behavior_tree_row& row) noexcept
    {
        return row.name.empty() ? row.type : row.name;
    }

    std::string describe_active_path(const behavior_tree_view& view)
    {
        std::string text;
        for (const std::size_t row : view.active_path)
        {
            if (!text.empty())
            {
                text += " > ";
            }
            text += label_of(view.rows[row]);
        }
        return text;
    }

    std::vector<std::string> describe_changes(const behavior_tree_view& before, const behavior_tree_view& after)
    {
        std::vector<std::string> lines;
        const std::string path = describe_active_path(after);
        if (path != describe_active_path(before))
        {
            lines.push_back("active path: " + (path.empty() ? std::string{"none"} : path));
        }
        // Both blackboards are in key order: one merge pass finds the keys set, erased and changed.
        auto old_row = before.blackboard.begin();
        auto new_row = after.blackboard.begin();
        while (old_row != before.blackboard.end() || new_row != after.blackboard.end())
        {
            if (new_row == after.blackboard.end() ||
                (old_row != before.blackboard.end() && old_row->key < new_row->key))
            {
                lines.push_back(old_row->key + " erased");
                ++old_row;
            }
            else if (old_row == before.blackboard.end() || new_row->key < old_row->key)
            {
                lines.push_back(new_row->key + " = " + new_row->text);
                ++new_row;
            }
            else
            {
                if (reported_change(*old_row, *new_row))
                {
                    lines.push_back(new_row->key + " = " + new_row->text);
                }
                ++old_row;
                ++new_row;
            }
        }
        return lines;
    }

    bool write_blackboard(runtime::ai::blackboard& board, std::string_view key, runtime::ai::blackboard_value value)
    {
        if (key.empty())
        {
            return false;
        }
        if (const runtime::ai::blackboard_value* held = board.find(key); held != nullptr && *held == value)
        {
            return false;
        }
        board.set(key, std::move(value));
        return true;
    }

    bool add_blackboard_key(runtime::ai::blackboard& board, std::string_view key, blackboard_kind kind)
    {
        if (key.empty() || board.find(key) != nullptr)
        {
            return false;
        }
        board.set(key, default_value(kind));
        return true;
    }

    std::optional<assets::behavior_tree> read_behavior_tree(const std::string& path, std::string& error)
    {
        std::string text;
        std::string problem;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &problem))
        {
            error = "'" + path + "' could not be read: " + problem;
            return std::nullopt;
        }
        std::optional<assets::behavior_tree> tree = assets::parse_behavior_tree(text, path, &problem);
        if (!tree.has_value())
        {
            error = "'" + path + "' is not a behaviour tree: " + problem;
        }
        return tree;
    }

    std::vector<runtime::node_handle> behavior_tree_nodes(runtime::scene_manager& scenes)
    {
        std::vector<runtime::node_handle> found;
        for (std::size_t index = 0; index < scenes.scene_count(); ++index)
        {
            runtime::scene& scene = scenes.scene_at(index);
            if (!scenes.is_enabled(scene))
            {
                continue;
            }
            scene.each<runtime::behavior_tree_component>(
                [&found](runtime::node& owner, runtime::behavior_tree_component&)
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
