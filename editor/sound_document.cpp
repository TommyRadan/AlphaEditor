// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/sound_document.hpp>

#include <algorithm>
#include <cstdio>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        std::string number_text(float value)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%g", static_cast<double>(value));
            return text;
        }

        std::string range_text(const assets::sound_range& range)
        {
            return range.min == range.max ? number_text(range.min)
                                          : number_text(range.min) + "-" + number_text(range.max);
        }

        // The last part of a clip's path, as the tree shows it.
        std::string clip_label(const std::string& clip)
        {
            if (clip.empty())
            {
                return "(no clip)";
            }
            const std::size_t slash = clip.find_last_of('/');
            return slash == std::string::npos ? clip : clip.substr(slash + 1);
        }

        void collect_rows(const assets::sound_node& node,
                          const assets::sound_node* parent,
                          sound_path& path,
                          std::vector<sound_row>& rows)
        {
            sound_row row;
            row.path = path;
            row.depth = static_cast<int>(path.size());
            row.label = describe_sound_node(node);
            if (parent != nullptr)
            {
                switch (parent->type)
                {
                case assets::sound_node_type::random:
                    row.role = node.weight != 1.0f ? "weight " + number_text(node.weight) : std::string{};
                    break;
                case assets::sound_node_type::switched:
                    row.role = "case " + (node.case_value.empty() ? std::string{"?"} : node.case_value);
                    break;
                case assets::sound_node_type::blend:
                    row.role = parent->parameter + " " + range_text(node.range);
                    break;
                case assets::sound_node_type::clip:
                case assets::sound_node_type::sequence:
                    break;
                }
            }
            rows.push_back(std::move(row));
            for (std::size_t index = 0; index < node.children.size(); ++index)
            {
                path.push_back(index);
                collect_rows(node.children[index], &node, path, rows);
                path.pop_back();
            }
        }

        template<typename Visit>
        void each_node(const assets::sound_node& node, const Visit& visit)
        {
            visit(node);
            for (const assets::sound_node& child : node.children)
            {
                each_node(child, visit);
            }
        }
    } // namespace

    assets::sound_node make_sound_node(assets::sound_node_type type)
    {
        assets::sound_node node;
        node.type = type;
        if (type == assets::sound_node_type::blend)
        {
            node.parameter = "parameter";
        }
        if (type == assets::sound_node_type::switched)
        {
            node.switch_name = "switch";
        }
        return node;
    }

    std::string describe_sound_node(const assets::sound_node& node)
    {
        std::string label{assets::sound_node_type_name(node.type)};
        switch (node.type)
        {
        case assets::sound_node_type::clip:
            label += " " + clip_label(node.clip) + (node.loop ? " (loop)" : "");
            break;
        case assets::sound_node_type::random:
            label += node.shuffle ? " shuffled" : "";
            break;
        case assets::sound_node_type::sequence:
            label += node.mode == assets::sound_sequence_mode::chain ? " chain" : " step";
            break;
        case assets::sound_node_type::switched:
            label += " " + node.switch_name;
            break;
        case assets::sound_node_type::blend:
            label += " " + node.parameter;
            break;
        }
        if (node.type != assets::sound_node_type::clip)
        {
            label += " (" + std::to_string(node.children.size()) + ")";
        }
        if (!node.name.empty())
        {
            label = node.name + ": " + label;
        }
        return label;
    }

    void sound_document::reset()
    {
        m_container = assets::sound_container{};
        m_container.root = make_sound_node(assets::sound_node_type::random);
        m_container.root.children.push_back(make_sound_node(assets::sound_node_type::clip));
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

    bool sound_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        std::string parse_error;
        std::optional<assets::sound_container> container = assets::parse_sound_container(text, path, parse_error);
        if (!container.has_value())
        {
            error = "'" + path + "' is not a sound container: " + parse_error;
            return false;
        }
        reset();
        m_container = std::move(*container);
        m_path = path;
        changed();
        return true;
    }

    bool sound_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the sound has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool sound_document::save_as(const std::string& path, std::string& error)
    {
        if (!assets::is_sound_container_path(path))
        {
            error = "a sound container's file name ends in " + std::string{assets::sound_container_extension};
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

    std::string sound_document::text() const
    {
        return assets::write_sound_container(m_container);
    }

    void sound_document::record()
    {
        if (!m_open_change)
        {
            m_undo.push_back(m_container.root);
            m_undo_states.push_back(m_state);
            m_redo.clear();
            m_redo_states.clear();
            m_state = m_next_state++;
            m_open_change = true;
        }
        changed();
    }

    void sound_document::undo()
    {
        if (m_undo.empty())
        {
            return;
        }
        m_redo.push_back(std::move(m_container.root));
        m_redo_states.push_back(m_state);
        m_container.root = std::move(m_undo.back());
        m_state = m_undo_states.back();
        m_undo.pop_back();
        m_undo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    void sound_document::redo()
    {
        if (m_redo.empty())
        {
            return;
        }
        m_undo.push_back(std::move(m_container.root));
        m_undo_states.push_back(m_state);
        m_container.root = std::move(m_redo.back());
        m_state = m_redo_states.back();
        m_redo.pop_back();
        m_redo_states.pop_back();
        m_open_change = false;
        select(m_selection);
        changed();
    }

    const assets::sound_node* sound_document::node(const sound_path& path) const
    {
        const assets::sound_node* at = &m_container.root;
        for (const std::size_t index : path)
        {
            if (index >= at->children.size())
            {
                return nullptr;
            }
            at = &at->children[index];
        }
        return at;
    }

    assets::sound_node* sound_document::find_for_edit(const sound_path& path)
    {
        if (node(path) == nullptr)
        {
            return nullptr;
        }
        record();
        assets::sound_node* at = &m_container.root;
        for (const std::size_t index : path)
        {
            at = &at->children[index];
        }
        return at;
    }

    assets::sound_node* sound_document::edit(const sound_path& path)
    {
        return find_for_edit(path);
    }

    std::vector<sound_row> sound_document::rows() const
    {
        std::vector<sound_row> rows;
        sound_path path;
        collect_rows(m_container.root, nullptr, path, rows);
        return rows;
    }

    std::optional<sound_path> sound_document::add_child(const sound_path& parent, assets::sound_node_type type)
    {
        const assets::sound_node* found = node(parent);
        if (found == nullptr || found->type == assets::sound_node_type::clip)
        {
            return std::nullopt;
        }
        assets::sound_node* edited = find_for_edit(parent);
        assets::sound_node child = make_sound_node(type);
        // A new child of a switch takes a case no sibling has; of a blend, the range the last sibling ends at.
        if (edited->type == assets::sound_node_type::switched)
        {
            std::string value = "case";
            for (int number = 2;
                 std::any_of(edited->children.begin(),
                             edited->children.end(),
                             [&value](const assets::sound_node& sibling) { return sibling.case_value == value; });
                 ++number)
            {
                value = "case" + std::to_string(number);
            }
            child.case_value = value;
        }
        if (edited->type == assets::sound_node_type::blend && !edited->children.empty())
        {
            const float start = edited->children.back().range.max;
            child.range = {start, start + 1.0f};
        }
        edited->children.push_back(std::move(child));
        sound_path path = parent;
        path.push_back(edited->children.size() - 1);
        select(path);
        return path;
    }

    bool sound_document::remove(const sound_path& path)
    {
        if (path.empty() || node(path) == nullptr)
        {
            return false;
        }
        sound_path parent = path;
        parent.pop_back();
        assets::sound_node* edited = find_for_edit(parent);
        edited->children.erase(edited->children.begin() + static_cast<std::ptrdiff_t>(path.back()));
        select(parent);
        if (!edited->children.empty())
        {
            sound_path next = parent;
            next.push_back(std::min(path.back(), edited->children.size() - 1));
            select(next);
        }
        return true;
    }

    std::optional<sound_path> sound_document::move(const sound_path& path, std::size_t index)
    {
        if (path.empty() || node(path) == nullptr)
        {
            return std::nullopt;
        }
        sound_path parent = path;
        parent.pop_back();
        if (index >= node(parent)->children.size() || index == path.back())
        {
            return std::nullopt;
        }
        assets::sound_node* edited = find_for_edit(parent);
        assets::sound_node moved = std::move(edited->children[path.back()]);
        edited->children.erase(edited->children.begin() + static_cast<std::ptrdiff_t>(path.back()));
        edited->children.insert(edited->children.begin() + static_cast<std::ptrdiff_t>(index), std::move(moved));
        sound_path to = parent;
        to.push_back(index);
        select(to);
        return to;
    }

    bool sound_document::set_type(const sound_path& path, assets::sound_node_type type)
    {
        const assets::sound_node* found = node(path);
        if (found == nullptr || found->type == type ||
            (type == assets::sound_node_type::clip && !found->children.empty()))
        {
            return false;
        }
        assets::sound_node* edited = find_for_edit(path);
        edited->type = type;
        if (type == assets::sound_node_type::blend && edited->parameter.empty())
        {
            edited->parameter = "parameter";
        }
        if (type == assets::sound_node_type::switched && edited->switch_name.empty())
        {
            edited->switch_name = "switch";
        }
        return true;
    }

    void sound_document::select(const sound_path& path)
    {
        sound_path at = path;
        while (!at.empty() && node(at) == nullptr)
        {
            at.pop_back();
        }
        m_selection = at;
    }

    std::optional<assets::sound_container> sound_document::parse(std::string_view label, std::string& error) const
    {
        error.clear();
        return assets::parse_sound_container(text(), label, error);
    }

    std::vector<sound_parameter> sound_document::parameters() const
    {
        std::vector<sound_parameter> found;
        each_node(m_container.root,
                  [&found](const assets::sound_node& node)
                  {
                      if (node.type != assets::sound_node_type::blend || node.parameter.empty())
                      {
                          return;
                      }
                      auto entry =
                          std::find_if(found.begin(),
                                       found.end(),
                                       [&node](const sound_parameter& each) { return each.name == node.parameter; });
                      bool fresh = false;
                      if (entry == found.end())
                      {
                          found.push_back(sound_parameter{node.parameter, 0.0f, 0.0f});
                          entry = found.end() - 1;
                          fresh = true;
                      }
                      for (const assets::sound_node& child : node.children)
                      {
                          if (fresh)
                          {
                              entry->min = child.range.min;
                              entry->max = child.range.max;
                              fresh = false;
                              continue;
                          }
                          entry->min = std::min(entry->min, child.range.min);
                          entry->max = std::max(entry->max, child.range.max);
                      }
                      if (entry->max <= entry->min)
                      {
                          entry->max = entry->min + 1.0f;
                      }
                  });
        return found;
    }

    std::vector<sound_switch> sound_document::switches() const
    {
        std::vector<sound_switch> found;
        each_node(
            m_container.root,
            [&found](const assets::sound_node& node)
            {
                if (node.type != assets::sound_node_type::switched || node.switch_name.empty())
                {
                    return;
                }
                auto entry = std::find_if(found.begin(),
                                          found.end(),
                                          [&node](const sound_switch& each) { return each.name == node.switch_name; });
                if (entry == found.end())
                {
                    found.push_back(sound_switch{node.switch_name, {}});
                    entry = found.end() - 1;
                }
                for (const assets::sound_node& child : node.children)
                {
                    if (!child.case_value.empty() &&
                        std::find(entry->cases.begin(), entry->cases.end(), child.case_value) == entry->cases.end())
                    {
                        entry->cases.push_back(child.case_value);
                    }
                }
            });
        return found;
    }

    void sound_document::changed() noexcept
    {
        ++m_revision;
    }
} // namespace editor
