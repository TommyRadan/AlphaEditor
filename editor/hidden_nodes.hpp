// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file hidden_nodes.hpp
 * @brief The nodes the editor hides from the viewport for the person
 *        editing alone: @ref editor::hidden_nodes, which disables them and
 *        gives each its own active flag back before anything reads it.
 *
 * Device-free and ImGui-free: the unit tests hide the nodes of scenes with
 * no engine.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <runtime/node_handle.hpp>

namespace runtime
{
    struct node;
} // namespace runtime

namespace editor
{
    /**
     * @brief Nodes disabled to hide them, whose own active flag is on.
     *
     * A node hides by its active flag, the one thing that takes all it
     * holds out of the picture, and that flag is part of the scene: a save
     * writes it, a command sets it, play copies it. So the hiding never
     * stands while something reads or writes the scenes: @ref lift gives
     * every node its flag back first, and the next @ref hide, once a frame
     * after everything else has acted, disables them again before the frame
     * is drawn.
     *
     * A node is named by handle, so one destroyed while hidden is
     * forgotten.
     */
    class hidden_nodes
    {
    public:
        /**
         * @brief Hides the nodes @p wanted and no other: one hidden before
         *        and not among them gets its flag back, and one disabled
         *        by itself is left alone, since it is not drawn either way
         *        and its flag has to stay off.
         */
        void hide(const std::vector<runtime::node*>& wanted);

        /** @brief Gives every hidden node its flag back; none is hidden until the next @ref hide. */
        void lift();

        /** @brief Gives @p target its flag back if it is hidden, until the next @ref hide that names it. */
        void lift(runtime::node& target);

        /** @brief Whether @p target is disabled only because it is hidden here. */
        bool hides(const runtime::node& target) const;

        /** @brief @p target's own active flag, whether it is hidden or not. */
        bool own_active(const runtime::node& target) const;

        std::size_t size() const noexcept
        {
            return m_hidden.size();
        }

        bool empty() const noexcept
        {
            return m_hidden.empty();
        }

    private:
        // By the handle's slot, which one live node has at a time.
        std::unordered_map<std::uint32_t, runtime::node_handle> m_hidden;
    };
} // namespace editor
