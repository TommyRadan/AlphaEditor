// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/hidden_nodes.hpp>

#include <utility>

#include <runtime/node.hpp>

namespace editor
{
    void hidden_nodes::hide(const std::vector<runtime::node*>& wanted)
    {
        std::unordered_map<std::uint32_t, runtime::node_handle> before = std::exchange(m_hidden, {});
        for (runtime::node* target : wanted)
        {
            const runtime::node_handle handle = target->handle();
            const auto held = before.find(handle.slot);
            const bool hidden = held != before.end() && held->second == handle;
            if (hidden)
            {
                before.erase(held);
            }
            else if (!target->is_active())
            {
                continue;
            }
            if (target->is_active())
            {
                target->set_active(false);
            }
            m_hidden.emplace(handle.slot, handle);
        }
        for (const auto& [slot, handle] : before)
        {
            if (runtime::node* target = handle.get(); target != nullptr)
            {
                target->set_active(true);
            }
        }
    }

    void hidden_nodes::lift()
    {
        hide({});
    }

    void hidden_nodes::lift(runtime::node& target)
    {
        if (hides(target))
        {
            m_hidden.erase(target.handle().slot);
            target.set_active(true);
        }
    }

    bool hidden_nodes::hides(const runtime::node& target) const
    {
        const auto held = m_hidden.find(target.handle().slot);
        return held != m_hidden.end() && held->second == target.handle();
    }

    bool hidden_nodes::own_active(const runtime::node& target) const
    {
        return target.is_active() || hides(target);
    }
} // namespace editor
