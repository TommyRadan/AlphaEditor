// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/command_stack.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace editor
{
    namespace
    {
        class compound_command final : public command
        {
        public:
            compound_command(std::string label, std::vector<std::unique_ptr<command>> parts)
                : m_label{std::move(label)}, m_parts{std::move(parts)}
            {
            }

            ~compound_command() override
            {
                while (!m_parts.empty())
                {
                    m_parts.pop_back();
                }
            }

            compound_command(const compound_command&) = delete;
            compound_command& operator=(const compound_command&) = delete;
            compound_command(compound_command&&) = delete;
            compound_command& operator=(compound_command&&) = delete;

            std::string label() const override
            {
                return m_label;
            }

            bool apply() override
            {
                for (const std::unique_ptr<command>& part : m_parts)
                {
                    if (!part->apply())
                    {
                        return false;
                    }
                }
                return true;
            }

            bool revert() override
            {
                for (auto part = m_parts.rbegin(); part != m_parts.rend(); ++part)
                {
                    if (!(*part)->revert())
                    {
                        return false;
                    }
                }
                return true;
            }

        private:
            std::string m_label;
            std::vector<std::unique_ptr<command>> m_parts;
        };
    } // namespace

    std::unique_ptr<command> make_compound_command(std::string label, std::vector<std::unique_ptr<command>> parts)
    {
        return std::make_unique<compound_command>(std::move(label), std::move(parts));
    }

    bool command_stack::execute(std::unique_ptr<command> edit)
    {
        if (edit == nullptr || !edit->apply())
        {
            return false;
        }
        push(std::move(edit));
        return true;
    }

    void command_stack::record(std::unique_ptr<command> edit)
    {
        if (edit != nullptr)
        {
            push(std::move(edit));
        }
    }

    void command_stack::push(std::unique_ptr<command> edit)
    {
        // The redo branch goes, newest first, so a command that holds back
        // what a later one depends on outlives it.
        while (!m_undone.empty())
        {
            m_undone.pop_back();
        }
        m_done.push_back(entry{std::move(edit), m_next_id++});
        if (m_done.size() > m_limit)
        {
            // The state the dropped command led to becomes the base: undoing
            // everything kept still reads as that state, not as the empty one.
            m_base_state = m_done.front().id;
            m_done.erase(m_done.begin());
        }
    }

    bool command_stack::undo()
    {
        if (m_done.empty())
        {
            return false;
        }
        entry latest = std::move(m_done.back());
        m_done.pop_back();
        if (!latest.edit->revert())
        {
            // A command that cannot be reverted cannot be redone either; the
            // history before it is no longer reachable from here.
            m_base_state = m_next_id++;
            m_done.clear();
            return false;
        }
        m_undone.push_back(std::move(latest));
        return true;
    }

    bool command_stack::redo()
    {
        if (m_undone.empty())
        {
            return false;
        }
        entry next = std::move(m_undone.back());
        m_undone.pop_back();
        if (!next.edit->apply())
        {
            m_undone.clear();
            return false;
        }
        m_done.push_back(std::move(next));
        return true;
    }

    std::string command_stack::undo_label() const
    {
        return m_done.empty() ? std::string{} : m_done.back().edit->label();
    }

    std::string command_stack::redo_label() const
    {
        return m_undone.empty() ? std::string{} : m_undone.back().edit->label();
    }

    void command_stack::clear()
    {
        while (!m_undone.empty())
        {
            m_undone.pop_back();
        }
        while (!m_done.empty())
        {
            m_done.pop_back();
        }
        m_base_state = m_next_id++;
    }

    std::uint64_t command_stack::state() const noexcept
    {
        return m_done.empty() ? m_base_state : m_done.back().id;
    }
} // namespace editor
