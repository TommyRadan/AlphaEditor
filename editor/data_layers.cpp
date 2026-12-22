// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/data_layers.hpp>

#include <algorithm>
#include <set>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>
#include <SDL3/SDL_stdinc.h>

#include <assets/scene_objects.hpp>
#include <assets/world_partition.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/scene_files.hpp>
#include <runtime/components/prefab_instance_component.hpp>
#include <runtime/components/world_object_component.hpp>
#include <runtime/node.hpp>
#include <runtime/node_handle.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scene_serializer.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        // What a layer's name may not hold: the characters a world file's sets and an object's list are built with,
        // then those no file name may have on Windows.
        constexpr std::string_view reserved_characters = "/\\.:+,*?\"<>|";

        std::string joined(const std::vector<std::string>& names, char separator)
        {
            std::string text;
            for (const std::string& name : names)
            {
                if (!text.empty())
                {
                    text += separator;
                }
                text += name;
            }
            return text;
        }

        // Whether two names are one file name where case does not tell files apart. By the case folding of Unicode,
        // in any locale: such a file system folds letters beyond ASCII too.
        bool same_but_for_case(std::string_view a, std::string_view b)
        {
            return SDL_strcasecmp(std::string{a}.c_str(), std::string{b}.c_str()) == 0;
        }

        // Writes the file on disk that the content calls @p path in one step, so that a write that fails, on a full
        // disk say, leaves it as it was.
        bool replace_content_file(const std::string& path, const std::string& text, std::string& error)
        {
            // Where a link leads, for the link itself would be replaced.
            std::error_code missing;
            const std::filesystem::path file =
                std::filesystem::canonical(core::default_vfs().resolve(core::os::utf8_path(path)), missing);
            std::string reason;
            if (missing)
            {
                reason = "it is no file on disk";
            }
            else if ((std::filesystem::status(file, missing).permissions() & std::filesystem::perms::owner_write) ==
                     std::filesystem::perms::none)
            {
                // Replacing a file asks for no permission to write to it.
                reason = "it is read-only";
            }
            else if (core::os::replace_file(file, text.data(), text.size(), &reason))
            {
                return true;
            }
            error = path + " cannot be written: " + reason;
            return false;
        }

        bool same_layer(const assets::world_data_layer& a, const assets::world_data_layer& b)
        {
            return a.name == b.name && a.initial_state == b.initial_state && a.editor_only == b.editor_only;
        }

        const assets::world_data_layer* named(const std::vector<assets::world_data_layer>& layers,
                                              std::string_view name)
        {
            const auto found = std::find_if(layers.begin(),
                                            layers.end(),
                                            [name](const assets::world_data_layer& each) { return each.name == name; });
            return found != layers.end() ? &*found : nullptr;
        }

        // The layer that stands for the one the file calls @p origin.
        const layer_entry* from_file(const std::vector<layer_entry>& layers, std::string_view origin)
        {
            const auto found = std::find_if(
                layers.begin(), layers.end(), [origin](const layer_entry& each) { return each.origin == origin; });
            return found != layers.end() ? &*found : nullptr;
        }

        void note(std::string& text, std::string_view what, const std::string& name)
        {
            text += text.empty() ? "" : ", ";
            text += what;
            text += " '" + name + "'";
        }

        std::string count_of(std::size_t count, const char* one, const char* more)
        {
            return std::to_string(count) + " " + (count == 1 ? one : more);
        }

        // The layer @p ours with what @p theirs, the same one on disk, changed since @p base of the fields that were
        // not changed here.
        layer_entry
        with_theirs(layer_entry ours, const assets::world_data_layer& base, const assets::world_data_layer& theirs)
        {
            if (ours.layer.initial_state == base.initial_state)
            {
                ours.layer.initial_state = theirs.initial_state;
            }
            if (ours.layer.editor_only == base.editor_only)
            {
                ours.layer.editor_only = theirs.editor_only;
            }
            return ours;
        }

        // The data layers of a world file for @p layers: each one's entry in @p before with its fields set, so keys
        // this build does not know stay.
        json layer_list(const std::vector<layer_entry>& layers, const json& before)
        {
            json list = json::array();
            for (const layer_entry& each : layers)
            {
                json entry = json::object();
                for (const json& old : before)
                {
                    if (!each.origin.empty() && old.value("name", std::string{}) == each.origin)
                    {
                        entry = old;
                    }
                }
                entry["name"] = each.layer.name;
                entry["initial_state"] = std::string{assets::to_string(each.layer.initial_state)};
                if (each.layer.editor_only || entry.contains("editor_only"))
                {
                    entry["editor_only"] = each.layer.editor_only;
                }
                list.push_back(std::move(entry));
            }
            return list;
        }

        // The set of layers @p set, of a cell's part, under the layers' new names, joined in their order as a world
        // file has it; nullopt when it names a layer removed.
        std::optional<std::string> renamed_set(const std::string& set, const std::vector<layer_entry>& layers)
        {
            const std::vector<std::string> names = assets::layer_set_names(set);
            std::vector<std::string> renamed;
            for (const layer_entry& each : layers)
            {
                if (!each.origin.empty() && std::find(names.begin(), names.end(), each.origin) != names.end())
                {
                    renamed.push_back(each.layer.name);
                }
            }
            return renamed.size() == names.size() ? std::optional<std::string>{joined(renamed, '+')} : std::nullopt;
        }

        // The world file @p text, which reads as a world, with @p layers for its data layers, the parts of its cells
        // under their new names and without those of a layer removed, and all else as it was.
        std::string with_layers(std::string_view text, const std::vector<layer_entry>& layers)
        {
            json document = json::parse(text);
            if (layers.empty())
            {
                document.erase("data_layers");
            }
            else
            {
                // Data layers are of version 2, which reads all a world of version 1 holds as version 1 does.
                document["version"] = std::max(document["version"].get<std::int64_t>(), std::int64_t{2});
                document["data_layers"] = layer_list(layers, document.value("data_layers", json::array()));
            }
            json cells = json::array();
            for (json& cell : document["cells"])
            {
                if (cell.contains("parts"))
                {
                    json parts = json::array();
                    for (json& part : cell["parts"])
                    {
                        if (const std::optional<std::string> set =
                                renamed_set(part["layers"].get<std::string>(), layers))
                        {
                            part["layers"] = *set;
                            parts.push_back(std::move(part));
                        }
                    }
                    cell["parts"] = std::move(parts);
                    // A cell with neither a scene nor a part is none.
                    if (cell["parts"].empty() && !cell.contains("scene"))
                    {
                        continue;
                    }
                }
                cells.push_back(std::move(cell));
            }
            document["cells"] = std::move(cells);
            return document.dump(4) + "\n";
        }

        std::string name_of(const runtime::node& target)
        {
            return target.name().empty() ? std::string{"node"} : std::string{target.name().view()};
        }

        // " (3 objects)" after the label of an edit that changes that many; nothing for none.
        std::string objects_suffix(std::size_t count)
        {
            return count == 0 ? std::string{} : " (" + count_of(count, "object", "objects") + ")";
        }

        // An object whose list of layers an edit changes.
        struct object_edit
        {
            runtime::node_handle object;
            std::string before;
            std::string after;
        };

        // The edits that make of the list of each object of @p objects naming @p name what @p edited returns for it.
        template<typename Fn>
        std::vector<object_edit> edit_objects(const runtime::scene* objects, const std::string& name, const Fn& edited)
        {
            std::vector<object_edit> edits;
            if (objects == nullptr)
            {
                return edits;
            }
            for (runtime::node* object : objects->root.children())
            {
                const auto* placed = object->get_component<runtime::world_object_component>();
                if (placed != nullptr && lists_layer(placed->data_layers, name))
                {
                    edits.push_back({object->handle(), placed->data_layers, edited(placed->data_layers)});
                }
            }
            return edits;
        }

        // An edit of objects' lists of layers, with one of the world's layers in a command derived from it. All of it
        // happens or none: a layer renamed with some of its objects left behind would leave those in no layer the world
        // has.
        class objects_command : public command
        {
        public:
            objects_command(std::string label, std::vector<object_edit> objects)
                : m_label{std::move(label)}, m_objects{std::move(objects)}
            {
            }

            std::string label() const final
            {
                return m_label;
            }

            bool apply() final
            {
                return objects_live() && apply_layers() && set_objects(&object_edit::after);
            }

            bool revert() final
            {
                return objects_live() && revert_layers() && set_objects(&object_edit::before);
            }

        private:
            virtual bool apply_layers()
            {
                return true;
            }

            virtual bool revert_layers()
            {
                return true;
            }

            static runtime::world_object_component* placed(const object_edit& edit)
            {
                runtime::node* object = edit.object.get();
                return object != nullptr ? object->get_component<runtime::world_object_component>() : nullptr;
            }

            bool objects_live() const
            {
                return std::all_of(m_objects.begin(),
                                   m_objects.end(),
                                   [](const object_edit& edit) { return placed(edit) != nullptr; });
            }

            bool set_objects(std::string object_edit::*value) const
            {
                for (const object_edit& edit : m_objects)
                {
                    placed(edit)->data_layers = edit.*value;
                }
                return true;
            }

            std::string m_label;
            std::vector<object_edit> m_objects;
        };

        // Adds a layer, or removes one.
        class layer_presence_command final : public objects_command
        {
        public:
            layer_presence_command(std::string label,
                                   std::shared_ptr<world_layers> layers,
                                   layer_entry entry,
                                   std::size_t index,
                                   bool adds,
                                   std::vector<object_edit> objects)
                : objects_command{std::move(label), std::move(objects)}, m_layers{std::move(layers)},
                  m_entry{std::move(entry)}, m_index{index}, m_adds{adds}
            {
            }

        private:
            bool apply_layers() override
            {
                return m_adds ? put() : take();
            }

            bool revert_layers() override
            {
                return m_adds ? take() : put();
            }

            // Puts the layer in. When another has its name an add is refused, but only the first time: later that is
            // one the world file was given on disk, and it is the layer from then on.
            bool put()
            {
                const bool again = std::exchange(m_put, true) || !m_adds;
                if (again && m_layers->find(m_entry.layer.name) != nullptr)
                {
                    m_layers->stand_in(m_entry.layer.name, m_entry.id);
                    return true;
                }
                return m_layers->insert(m_entry, m_index);
            }

            // Takes the layer out as it then stands, hidden say, so it comes back the same. One that went from the
            // world file on disk is out already.
            bool take()
            {
                const layer_entry* entry = m_layers->find(m_entry.id);
                if (entry == nullptr)
                {
                    return true;
                }
                m_entry = *entry;
                m_index = static_cast<std::size_t>(entry - m_layers->layers().data());
                return m_layers->erase(m_entry.id);
            }

            std::shared_ptr<world_layers> m_layers;
            layer_entry m_entry;
            std::size_t m_index;
            bool m_adds;
            bool m_put{false};
        };

        // Sets fields of a layer.
        class layer_change_command final : public objects_command
        {
        public:
            layer_change_command(std::string label,
                                 std::shared_ptr<world_layers> layers,
                                 std::uint64_t id,
                                 assets::world_data_layer before,
                                 assets::world_data_layer after,
                                 std::vector<object_edit> objects)
                : objects_command{std::move(label), std::move(objects)}, m_layers{std::move(layers)}, m_id{id},
                  m_before{std::move(before)}, m_after{std::move(after)}
            {
            }

        private:
            bool apply_layers() override
            {
                return std::exchange(m_applied, true) ? change_again(m_before, m_after)
                                                      : m_layers->change(m_id, m_before, m_after);
            }

            bool revert_layers() override
            {
                return change_again(m_after, m_before);
            }

            // The world file may have changed on disk since the edit was made. A layer that went has nothing to
            // change, and another that was given the name to go back to is the layer from then on.
            bool change_again(const assets::world_data_layer& from, const assets::world_data_layer& to)
            {
                if (m_layers->find(m_id) == nullptr)
                {
                    return true;
                }
                if (from.name != to.name)
                {
                    m_layers->stand_in(to.name, m_id);
                }
                return m_layers->change(m_id, from, to);
            }

            std::shared_ptr<world_layers> m_layers;
            std::uint64_t m_id;
            assets::world_data_layer m_before;
            assets::world_data_layer m_after;
            bool m_applied{false};
        };

        class membership_command final : public command
        {
        public:
            membership_command(std::string label,
                               const runtime::node& object,
                               std::optional<std::string> before,
                               std::string after)
                : m_label{std::move(label)}, m_object{object.handle()}, m_before{std::move(before)},
                  m_after{std::move(after)}
            {
            }

            std::string label() const override
            {
                return m_label;
            }

            bool apply() override
            {
                runtime::node* object = m_object.get();
                if (object == nullptr)
                {
                    return false;
                }
                auto* placed = object->get_component<runtime::world_object_component>();
                if (placed == nullptr)
                {
                    placed = object->add_component(runtime::world_object_component{});
                }
                if (placed == nullptr)
                {
                    return false;
                }
                placed->data_layers = m_after;
                return true;
            }

            bool revert() override
            {
                runtime::node* object = m_object.get();
                auto* placed = object != nullptr ? object->get_component<runtime::world_object_component>() : nullptr;
                if (placed == nullptr)
                {
                    return false;
                }
                if (m_before.has_value())
                {
                    placed->data_layers = *m_before;
                }
                else
                {
                    object->remove_component<runtime::world_object_component>();
                }
                return true;
            }

        private:
            std::string m_label;
            runtime::node_handle m_object;
            // Empty for an object that had no component.
            std::optional<std::string> m_before;
            std::string m_after;
        };

        // A command that sets the fields @p edit changes on the layer @p id; null without the layer.
        template<typename Fn>
        std::unique_ptr<command>
        make_field_command(std::shared_ptr<world_layers> layers, std::uint64_t id, const Fn& edit)
        {
            const layer_entry* entry = layers->find(id);
            if (entry == nullptr)
            {
                return nullptr;
            }
            const assets::world_data_layer before = entry->layer;
            assets::world_data_layer after = before;
            edit(after);
            return std::make_unique<layer_change_command>("Edit data layer " + before.name,
                                                          std::move(layers),
                                                          id,
                                                          before,
                                                          std::move(after),
                                                          std::vector<object_edit>{});
        }

        // Counts in @p counts the layers that the object whose own node is @p root names.
        void count_layers_of(const json& root, std::map<std::string, std::size_t>& counts)
        {
            const json components = root.is_object() ? root.value("components", json::array()) : json::array();
            for (const json& component : components)
            {
                if (!component.is_object() || component.value("type", json{}) != "world_object")
                {
                    continue;
                }
                const json fields = component.value("fields", json::object());
                const json listed = fields.is_object() ? fields.value("data_layers", json{}) : json{};
                if (listed.is_string())
                {
                    for (const std::string& name : listed_layers(listed.get<std::string>()))
                    {
                        ++counts[name];
                    }
                }
                return;
            }
        }

        // The nodes of the scene or object file @p text; none when it is neither.
        json nodes_of(std::string_view text)
        {
            const json document = json::parse(text, nullptr, false);
            json nodes = document.is_object() ? document.value("nodes", json::array()) : json::array();
            return nodes.is_array() ? nodes : json::array();
        }
    } // namespace

    std::vector<std::string> listed_layers(std::string_view listed)
    {
        std::vector<std::string> names;
        while (!listed.empty())
        {
            const std::size_t comma = listed.find(',');
            std::string_view name = listed.substr(0, comma);
            listed = comma == std::string_view::npos ? std::string_view{} : listed.substr(comma + 1);
            const std::size_t first = name.find_first_not_of(' ');
            if (first == std::string_view::npos)
            {
                continue;
            }
            name = name.substr(first, name.find_last_not_of(' ') - first + 1);
            if (std::find(names.begin(), names.end(), name) == names.end())
            {
                names.emplace_back(name);
            }
        }
        return names;
    }

    bool lists_layer(std::string_view listed, std::string_view name)
    {
        const std::vector<std::string> names = listed_layers(listed);
        return std::find(names.begin(), names.end(), name) != names.end();
    }

    std::string with_layer(std::string_view listed, std::string_view name)
    {
        std::vector<std::string> names = listed_layers(listed);
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            names.emplace_back(name);
        }
        return joined(names, ',');
    }

    std::string without_layer(std::string_view listed, std::string_view name)
    {
        std::vector<std::string> names = listed_layers(listed);
        std::erase(names, name);
        return joined(names, ',');
    }

    std::string with_layer_renamed(std::string_view listed, std::string_view from, std::string_view to)
    {
        std::vector<std::string> names = listed_layers(listed);
        const auto renamed = std::find(names.begin(), names.end(), from);
        if (renamed != names.end())
        {
            *renamed = to;
        }
        return joined(names, ',');
    }

    const layer_entry* world_layers::find(std::uint64_t id) const noexcept
    {
        const auto found =
            std::find_if(m_layers.begin(), m_layers.end(), [id](const layer_entry& each) { return each.id == id; });
        return found != m_layers.end() ? &*found : nullptr;
    }

    const layer_entry* world_layers::find(std::string_view name) const noexcept
    {
        const auto found = std::find_if(
            m_layers.begin(), m_layers.end(), [name](const layer_entry& each) { return each.layer.name == name; });
        return found != m_layers.end() ? &*found : nullptr;
    }

    std::optional<assets::world_layout> world_layers::read(std::string& text, std::string& problem) const
    {
        std::string reason;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(m_path), text, &reason))
        {
            problem = m_path + " cannot be read: " + reason;
            return std::nullopt;
        }
        std::optional<assets::world_layout> layout = assets::parse_world_layout(text, &reason);
        if (!layout)
        {
            problem = m_path + " is not a world: " + reason;
        }
        return layout;
    }

    bool world_layers::refresh()
    {
        // Taken before the read, so a write while the file is read has it read again.
        const std::optional<std::filesystem::file_time_type> written =
            core::default_vfs().last_write_time(core::os::utf8_path(m_path));
        if (m_read && m_written == written)
        {
            return false;
        }
        m_read = true;
        m_written = written;
        m_problem.clear();
        std::string text;
        if (const std::optional<assets::world_layout> layout = read(text, m_problem))
        {
            take(*layout);
        }
        return true;
    }

    void world_layers::take(const assets::world_layout& layout)
    {
        m_objects = layout.objects;
        m_cells_naming.clear();
        for (const assets::world_cell& cell : layout.cells)
        {
            std::set<std::string> names;
            for (const assets::world_cell_part& part : cell.parts)
            {
                for (std::string& name : assets::layer_set_names(part.layers))
                {
                    names.insert(std::move(name));
                }
            }
            for (const std::string& name : names)
            {
                ++m_cells_naming[name];
            }
        }
        if (std::equal(layout.data_layers.begin(), layout.data_layers.end(), m_base.begin(), m_base.end(), same_layer))
        {
            return;
        }

        const bool changed_here = edited();
        const bool first = m_base.empty() && m_layers.empty();
        std::string changes;
        // The file's layers in its order, with what was changed here over them.
        std::vector<layer_entry> merged;
        for (const assets::world_data_layer& theirs : layout.data_layers)
        {
            if (const assets::world_data_layer* base = named(m_base, theirs.name); base != nullptr)
            {
                if (!same_layer(theirs, *base))
                {
                    note(changes, "changed", theirs.name);
                }
                // One removed here stays removed.
                if (const layer_entry* ours = from_file(m_layers, theirs.name); ours != nullptr)
                {
                    merged.push_back(with_theirs(*ours, *base, theirs));
                }
                continue;
            }
            const layer_entry* same = find(theirs.name);
            const assets::world_data_layer* was =
                same != nullptr && !same->origin.empty() ? named(m_base, same->origin) : nullptr;
            if (was != nullptr && named(layout.data_layers, same->origin) == nullptr)
            {
                // Given the same name on both sides: one layer, with what each side changed of the one it was.
                note(changes, "renamed '" + same->origin + "' to", theirs.name);
                merged.emplace_back(with_theirs(*same, *was, theirs)).origin = theirs.name;
                continue;
            }
            note(changes, "added", theirs.name);
            if (same == nullptr)
            {
                merged.push_back({.id = next_id(), .layer = theirs, .origin = theirs.name, .hidden = false});
            }
            else if (same->origin.empty())
            {
                // Added on both sides: one layer, as it was made here.
                merged.emplace_back(*same).origin = theirs.name;
            }
        }
        // Then those the file has not: the ones added here, and the ones removed there but changed here.
        for (const layer_entry& ours : m_layers)
        {
            if (std::any_of(
                    merged.begin(), merged.end(), [&ours](const layer_entry& each) { return each.id == ours.id; }))
            {
                continue;
            }
            const assets::world_data_layer* base = ours.origin.empty() ? nullptr : named(m_base, ours.origin);
            const bool removed_there = base != nullptr && named(layout.data_layers, ours.origin) == nullptr;
            if (removed_there)
            {
                note(changes, "removed", ours.origin);
            }
            if (!removed_there || !same_layer(ours.layer, *base))
            {
                merged.emplace_back(ours).origin.clear();
            }
        }
        if (!first)
        {
            m_notice = "The world file's data layers changed on disk (" + (changes.empty() ? "reordered" : changes) +
                       ")" + (changed_here ? "; what was changed here is kept." : ".");
            LOG_WRN("editor: %s: %s", m_path.c_str(), m_notice.c_str());
        }
        m_layers = std::move(merged);
        m_base = layout.data_layers;
    }

    bool world_layers::modified() const
    {
        return edited() || partition_due();
    }

    bool world_layers::partition_due() const
    {
        return !m_objects.empty() && (m_partition_owed || names_changed());
    }

    bool world_layers::edited() const
    {
        return !std::equal(m_layers.begin(),
                           m_layers.end(),
                           m_base.begin(),
                           m_base.end(),
                           [](const layer_entry& ours, const assets::world_data_layer& base)
                           { return ours.origin == base.name && same_layer(ours.layer, base); });
    }

    bool world_layers::names_changed() const
    {
        return std::any_of(m_base.begin(),
                           m_base.end(),
                           [this](const assets::world_data_layer& base)
                           {
                               const layer_entry* ours = from_file(m_layers, base.name);
                               return ours == nullptr || ours->layer.name != base.name;
                           });
    }

    const assets::world_data_layer* world_layers::clash_in_file(std::string_view name) const
    {
        const auto found = std::find_if(m_base.begin(),
                                        m_base.end(),
                                        [name](const assets::world_data_layer& each)
                                        { return each.name != name && same_but_for_case(each.name, name); });
        return found != m_base.end() ? &*found : nullptr;
    }

    std::string world_layers::clash_problem() const
    {
        for (const layer_entry& each : m_layers)
        {
            const assets::world_data_layer* clash =
                named(m_base, each.layer.name) == nullptr ? clash_in_file(each.layer.name) : nullptr;
            if (clash != nullptr)
            {
                return m_path + " calls a data layer '" + clash->name + "', and the files of its cells would differ " +
                       "from those of '" + each.layer.name + "' by case alone: save it under another name first";
            }
        }
        return {};
    }

    std::string world_layers::name_problem(std::string_view name, std::optional<std::uint64_t> except) const
    {
        if (name.empty())
        {
            return "A data layer needs a name.";
        }
        if (name.front() == ' ' || name.back() == ' ')
        {
            return "A data layer's name cannot start or end with a space.";
        }
        if (name.find_first_of(reserved_characters) != std::string_view::npos ||
            std::any_of(name.begin(), name.end(), [](unsigned char each) { return each < 0x20; }))
        {
            return "A data layer's name cannot hold any of " + std::string{reserved_characters};
        }
        for (const layer_entry& each : m_layers)
        {
            if (each.id != except && same_but_for_case(each.layer.name, name))
            {
                return "There is a data layer '" + each.layer.name + "' already.";
            }
        }
        if (const assets::world_data_layer* clash = clash_in_file(name); clash != nullptr)
        {
            return "The world file calls a data layer '" + clash->name +
                   "', and the files of its cells would differ from this one's by case alone: save it under "
                   "another name first.";
        }
        return {};
    }

    std::string world_layers::removal_problem(std::uint64_t id) const
    {
        const layer_entry* entry = find(id);
        const auto naming = entry != nullptr ? m_cells_naming.find(entry->origin) : m_cells_naming.end();
        if (!m_objects.empty() || naming == m_cells_naming.end())
        {
            return {};
        }
        return "The world is written cell by cell, and " + count_of(naming->second, "cell has", "cells have") +
               " a part of the data layer '" + entry->layer.name + "': take those out of the world file first.";
    }

    void world_layers::set_hidden(std::uint64_t id, bool hidden)
    {
        for (layer_entry& each : m_layers)
        {
            if (each.id == id)
            {
                each.hidden = hidden;
            }
        }
    }

    bool world_layers::any_hidden() const noexcept
    {
        return std::any_of(m_layers.begin(), m_layers.end(), [](const layer_entry& each) { return each.hidden; });
    }

    std::uint64_t world_layers::next_id() noexcept
    {
        static std::uint64_t last = 0;
        return ++last;
    }

    bool world_layers::insert(layer_entry entry, std::size_t index)
    {
        if (find(entry.layer.name) != nullptr)
        {
            return false;
        }
        // The layer of the file it stands for: the one it was taken from, unless a save since wrote the file without
        // it, else one of its name.
        const auto unclaimed = [this](const std::string& name)
        { return named(m_base, name) != nullptr && from_file(m_layers, name) == nullptr; };
        if (!unclaimed(entry.origin))
        {
            entry.origin = unclaimed(entry.layer.name) ? entry.layer.name : std::string{};
        }
        const auto at = static_cast<std::ptrdiff_t>(std::min(index, m_layers.size()));
        m_layers.insert(m_layers.begin() + at, std::move(entry));
        return true;
    }

    bool world_layers::erase(std::uint64_t id)
    {
        return std::erase_if(m_layers, [id](const layer_entry& each) { return each.id == id; }) != 0;
    }

    bool world_layers::change(std::uint64_t id,
                              const assets::world_data_layer& before,
                              const assets::world_data_layer& after)
    {
        const auto entry =
            std::find_if(m_layers.begin(), m_layers.end(), [id](const layer_entry& each) { return each.id == id; });
        const layer_entry* holder = before.name != after.name ? find(after.name) : nullptr;
        if (entry == m_layers.end() || (holder != nullptr && holder->id != id))
        {
            return false;
        }
        if (before.name != after.name)
        {
            entry->layer.name = after.name;
        }
        if (before.initial_state != after.initial_state)
        {
            entry->layer.initial_state = after.initial_state;
        }
        if (before.editor_only != after.editor_only)
        {
            entry->layer.editor_only = after.editor_only;
        }
        return true;
    }

    void world_layers::stand_in(const std::string& name, std::uint64_t id)
    {
        const layer_entry* holder = find(name);
        if (holder == nullptr || holder->id == id)
        {
            return;
        }
        erase(id);
        for (layer_entry& each : m_layers)
        {
            if (each.layer.name == name)
            {
                each.id = id;
            }
        }
    }

    std::string world_layers::partition_problem(const std::vector<assets::scene_object_source>& objects) const
    {
        std::string text;
        std::string problem = clash_problem();
        std::optional<assets::world_layout> layout = problem.empty() ? read(text, problem) : std::nullopt;
        if (!layout)
        {
            return problem;
        }
        layout->data_layers.clear();
        for (const layer_entry& each : m_layers)
        {
            layout->data_layers.push_back(each.layer);
        }
        // Which cells the objects go to does not matter here, so neither do their boxes.
        return assets::partition_world(*layout, objects, {}, &problem) ? std::string{} : problem;
    }

    bool world_layers::save(std::string& error)
    {
        std::string text;
        const std::optional<assets::world_layout> layout = read(text, error);
        if (!layout)
        {
            return false;
        }
        take(*layout);
        if (m_objects.empty())
        {
            for (const auto& [name, cells] : m_cells_naming)
            {
                if (from_file(m_layers, name) == nullptr)
                {
                    error = m_path + " is written cell by cell, and " + count_of(cells, "cell has", "cells have") +
                            " a part of the data layer '" + name + "', which was removed";
                    return false;
                }
            }
        }
        error = clash_problem();
        if (!error.empty())
        {
            return false;
        }
        const bool renamed = names_changed();
        const std::string written = with_layers(text, m_layers);
        std::string reason;
        if (!assets::parse_world_layout(written, &reason))
        {
            error = m_path + " cannot take its data layers: " + reason;
            return false;
        }
        if (!replace_content_file(m_path, written, error))
        {
            return false;
        }
        m_replaced_owed = m_partition_owed;
        m_partition_owed = (m_partition_owed || renamed) && !m_objects.empty();
        m_replaced = std::move(text);
        m_replaced_layers = m_layers;
        m_replaced_base = std::exchange(m_base, {});
        for (layer_entry& each : m_layers)
        {
            each.origin = each.layer.name;
            m_base.push_back(each.layer);
        }
        m_notice.clear();
        // The cells name the layers as they are called now.
        m_read = false;
        return true;
    }

    bool world_layers::restore(std::string& error)
    {
        if (!replace_content_file(m_path, m_replaced, error))
        {
            return false;
        }
        m_partition_owed = m_replaced_owed;
        m_layers = std::move(m_replaced_layers);
        m_base = std::move(m_replaced_base);
        m_read = false;
        return true;
    }

    std::string scene_save_problem(world_layers& layers, runtime::scene& objects, bool split)
    {
        layers.refresh();
        if (!layers.partition_due())
        {
            return {};
        }
        std::string problem = "it is one file, and a world is partitioned from one file per object (File > Split scene "
                              "into object files)";
        if (split)
        {
            std::vector<assets::scene_object_source> files;
            for (object_file& each : object_files_of(objects))
            {
                // By the name a person finds it under.
                files.push_back({"'" + std::string{each.object->name().view()} + "'", std::move(each.file.text)});
            }
            problem = layers.partition_problem(files);
        }
        if (problem.empty())
        {
            return {};
        }
        return layers.objects() + " and the data layers of " + layers.path() +
               " are not saved: a data layer was renamed or removed, and the world cannot be partitioned with it: " +
               problem + ". Put that right, or put the layer back as it was, and save again.";
    }

    layer_save_report save_world_layers(const std::filesystem::path& content_root,
                                        const std::vector<std::shared_ptr<world_layers>>& worlds,
                                        const partition_world_fn& partition)
    {
        layer_save_report report;
        for (const std::shared_ptr<world_layers>& world : worlds)
        {
            if (!world->modified())
            {
                continue;
            }
            std::string error;
            if (!world->save(error))
            {
                LOG_ERR("editor: the data layers were not saved: %s", error.c_str());
                report.problems.push_back("The data layers of " + world->path() + " are not saved: " + error + ".");
                continue;
            }
            if (world->partition_due())
            {
                report.partitioned.push_back(world->path());
                const bool partitioned = partition ? partition(content_root, world->path(), error)
                                                   : partition_world(content_root, world->path(), error);
                if (!partitioned)
                {
                    std::string failure;
                    std::string problem = "The world " + world->path() + " could not be partitioned: " + error + ". ";
                    problem +=
                        world->restore(failure)
                            ? "Its file has the data layers it had; objects saved since they were edited name them as "
                              "they are called now."
                            : "Its file could not be put back as it was (" + failure +
                                  "), and has the new data layers over the cells of the old ones.";
                    problem += " Put that right and save again, or undo the edits of the layers and save.";
                    LOG_ERR("editor: the data layers were not saved: %s", problem.c_str());
                    report.problems.push_back(std::move(problem));
                    continue;
                }
                world->set_partitioned();
            }
            LOG_INF("editor: saved the data layers of %s", world->path().c_str());
        }
        return report;
    }

    runtime::scene* open_objects_scene(runtime::scene_manager& scenes,
                                       const runtime::scene* editor_scene,
                                       const std::filesystem::path& content_root,
                                       const std::string& objects)
    {
        if (objects.empty())
        {
            return nullptr;
        }
        const std::string wanted = content_name_of(content_root, core::os::utf8_path(objects));
        for (runtime::scene* scene : project_scenes(scenes, editor_scene))
        {
            const std::filesystem::path path = runtime::default_scene_path(*scene, scenes.name_of(*scene).view());
            if (content_name_of(content_root, path) == wanted)
            {
                return scene;
            }
        }
        return nullptr;
    }

    runtime::node* object_of(runtime::node& target)
    {
        const runtime::scene* scene = target.scene();
        if (scene == nullptr)
        {
            return nullptr;
        }
        runtime::node* object = &target;
        while (object != nullptr && object->parent() != &scene->root)
        {
            object = object->parent();
        }
        return object;
    }

    std::string membership_problem(runtime::node& object)
    {
        if (object.has_component<runtime::prefab_instance_component>())
        {
            return "'" + name_of(object) +
                   "' is an instance of a prefab, whose file cannot say what data layers it is in. Put it under a node "
                   "of its own, and that node in the layer.";
        }
        const auto* placed = object.get_component<runtime::world_object_component>();
        if (placed != nullptr && placed->always_loaded)
        {
            return "'" + name_of(object) + "' is always loaded, and only an object of a cell can be in a data layer.";
        }
        return {};
    }

    std::map<std::string, std::size_t> count_layer_objects(const runtime::scene& scene)
    {
        std::map<std::string, std::size_t> counts;
        for (runtime::node* object : scene.root.children())
        {
            if (const auto* placed = object->get_component<runtime::world_object_component>(); placed != nullptr)
            {
                for (const std::string& name : listed_layers(placed->data_layers))
                {
                    ++counts[name];
                }
            }
        }
        return counts;
    }

    std::map<std::string, std::size_t> count_layer_objects_in_file(const std::filesystem::path& scene)
    {
        std::map<std::string, std::size_t> counts;
        std::string text;
        if (!core::os::read_text_file(scene, text))
        {
            return counts;
        }
        if (assets::is_split_scene(text))
        {
            for (const assets::scene_object_source& object : assets::read_scene_object_files(scene))
            {
                if (const json nodes = nodes_of(object.text); !nodes.empty())
                {
                    count_layers_of(nodes.front(), counts);
                }
            }
            return counts;
        }
        for (const json& node : nodes_of(text))
        {
            if (node.is_object() && node.value("parent", json{}).is_null())
            {
                count_layers_of(node, counts);
            }
        }
        return counts;
    }

    std::string closed_scene_problem(const world_layers& layers,
                                     std::uint64_t id,
                                     const runtime::scene* objects,
                                     const std::filesystem::path& content_root)
    {
        const layer_entry* entry = layers.find(id);
        if (entry == nullptr || objects != nullptr || layers.objects().empty())
        {
            return {};
        }
        const std::map<std::string, std::size_t> counts =
            count_layer_objects_in_file(content_root / core::os::utf8_path(layers.objects()));
        const auto naming = counts.find(entry->origin.empty() ? entry->layer.name : entry->origin);
        if (naming == counts.end())
        {
            return {};
        }
        return count_of(naming->second, "object of ", "objects of ") + layers.objects() +
               (naming->second == 1 ? " is" : " are") + " in the data layer '" + entry->layer.name +
               "': open that scene first, so the change reaches them.";
    }

    std::vector<runtime::node*> objects_to_hide(const runtime::scene& scene, const world_layers& layers)
    {
        std::vector<runtime::node*> hidden;
        if (!layers.any_hidden())
        {
            return hidden;
        }
        for (runtime::node* object : scene.root.children())
        {
            const auto* placed = object->get_component<runtime::world_object_component>();
            if (placed == nullptr || placed->data_layers.empty())
            {
                continue;
            }
            const std::vector<std::string> names = listed_layers(placed->data_layers);
            if (std::any_of(names.begin(),
                            names.end(),
                            [&layers](const std::string& name)
                            {
                                const layer_entry* layer = layers.find(name);
                                return layer != nullptr && layer->hidden;
                            }))
            {
                hidden.push_back(object);
            }
        }
        return hidden;
    }

    std::unique_ptr<command> make_add_layer_command(std::shared_ptr<world_layers> layers,
                                                    assets::world_data_layer layer)
    {
        std::string label = "Add data layer " + layer.name;
        const std::size_t index = layers->layers().size();
        layer_entry added{
            .id = world_layers::next_id(), .layer = std::move(layer), .origin = std::string{}, .hidden = false};
        return std::make_unique<layer_presence_command>(
            std::move(label), std::move(layers), std::move(added), index, true, std::vector<object_edit>{});
    }

    std::unique_ptr<command>
    make_remove_layer_command(std::shared_ptr<world_layers> layers, std::uint64_t id, const runtime::scene* objects)
    {
        const layer_entry* entry = layers->find(id);
        if (entry == nullptr)
        {
            return nullptr;
        }
        layer_entry removed = *entry;
        const std::string& name = removed.layer.name;
        std::vector<object_edit> edits =
            edit_objects(objects, name, [&name](const std::string& listed) { return without_layer(listed, name); });
        std::string label = "Remove data layer " + name + objects_suffix(edits.size());
        return std::make_unique<layer_presence_command>(
            std::move(label), std::move(layers), std::move(removed), 0, false, std::move(edits));
    }

    std::unique_ptr<command> make_rename_layer_command(std::shared_ptr<world_layers> layers,
                                                       std::uint64_t id,
                                                       const std::string& name,
                                                       const runtime::scene* objects)
    {
        const layer_entry* entry = layers->find(id);
        if (entry == nullptr)
        {
            return nullptr;
        }
        const assets::world_data_layer before = entry->layer;
        assets::world_data_layer after = before;
        after.name = name;
        std::vector<object_edit> edits = edit_objects(objects,
                                                      before.name,
                                                      [&before, &name](const std::string& listed)
                                                      { return with_layer_renamed(listed, before.name, name); });
        std::string label = "Rename data layer " + before.name + objects_suffix(edits.size());
        return std::make_unique<layer_change_command>(
            std::move(label), std::move(layers), id, before, std::move(after), std::move(edits));
    }

    std::unique_ptr<command>
    make_layer_state_command(std::shared_ptr<world_layers> layers, std::uint64_t id, assets::data_layer_state state)
    {
        return make_field_command(
            std::move(layers), id, [state](assets::world_data_layer& layer) { layer.initial_state = state; });
    }

    std::unique_ptr<command>
    make_layer_editor_only_command(std::shared_ptr<world_layers> layers, std::uint64_t id, bool editor_only)
    {
        return make_field_command(
            std::move(layers), id, [editor_only](assets::world_data_layer& layer) { layer.editor_only = editor_only; });
    }

    std::unique_ptr<command> make_layer_membership_command(runtime::node& object, const std::string& name, bool in)
    {
        const auto* placed = object.get_component<runtime::world_object_component>();
        std::optional<std::string> before;
        std::string listed;
        if (placed != nullptr)
        {
            before = placed->data_layers;
            listed = placed->data_layers;
        }
        return std::make_unique<membership_command>(in ? "Put " + name_of(object) + " in " + name
                                                       : "Take " + name_of(object) + " out of " + name,
                                                    object,
                                                    std::move(before),
                                                    in ? with_layer(listed, name) : without_layer(listed, name));
    }

    std::unique_ptr<command> make_clear_layer_command(const runtime::scene& objects, const std::string& name)
    {
        std::vector<object_edit> edits =
            edit_objects(&objects, name, [&name](const std::string& listed) { return without_layer(listed, name); });
        std::string label = "Clear data layer " + name + objects_suffix(edits.size());
        return std::make_unique<objects_command>(std::move(label), std::move(edits));
    }
} // namespace editor
