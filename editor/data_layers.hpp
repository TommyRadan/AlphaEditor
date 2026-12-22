// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file data_layers.hpp
 * @brief The data layers of a world as the World panel edits them: the
 *        world file's list of them, edited in memory and written on Save
 *        (@ref editor::world_layers), the layers the objects of the
 *        world's objects scene name, and the undoable edits of both.
 *
 * A world file lists its layers (assets/world_layout.hpp) and an object
 * names those it belongs to in its @c runtime::world_object_component, so a
 * layer renamed or removed is an edit of two files. Each such edit here is
 * one command over both, and saving it saves both and partitions the world
 * again, checked first (@ref editor::scene_save_problem) so that an edit
 * its objects do not allow keeps both files from being written.
 *
 * Device-free and ImGui-free: the unit tests drive it on scenes with no
 * engine.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <assets/scene_objects.hpp>
#include <assets/world_layout.hpp>
#include <editor/command_stack.hpp>

namespace runtime
{
    struct node;
    struct scene;
    struct scene_manager;
} // namespace runtime

namespace editor
{
    /** @brief The layers a @c world_object_component's @c data_layers names, in order, each once, without spaces. */
    std::vector<std::string> listed_layers(std::string_view listed);

    /** @brief Whether @p listed names the layer @p name. */
    bool lists_layer(std::string_view listed, std::string_view name);

    /** @brief @p listed with the layer @p name after its others, unless it names it already. */
    std::string with_layer(std::string_view listed, std::string_view name);

    /** @brief @p listed without the layer @p name. */
    std::string without_layer(std::string_view listed, std::string_view name);

    /** @brief @p listed with the layer @p from named @p to. */
    std::string with_layer_renamed(std::string_view listed, std::string_view from, std::string_view to);

    /** @brief A data layer being edited. */
    struct layer_entry
    {
        /** @brief What a command names it by: its own as long as the editor runs, whatever its name. */
        std::uint64_t id{0};
        assets::world_data_layer layer;
        /** @brief Its name in the world file as last read or written; empty for one not in the file. */
        std::string origin;
        /** @brief Whether its objects are hidden in the viewport: the editor's alone, never written. */
        bool hidden{false};
    };

    /**
     * @brief The data layers of one world file, as edited since the file
     *        was read.
     *
     * @ref refresh reads the file, and again whenever it changes on disk.
     * What someone else changed meanwhile is taken in and what was changed
     * here stands: a field changed on both sides keeps the value given
     * here, a layer removed here stays removed, one given the same name on
     * both sides is one layer, and one removed there goes unless it was
     * changed here, where it is a new layer from then on. @ref notice says
     * so.
     */
    class world_layers
    {
    public:
        /** @brief The layers of the world file @p path, as the content names it; none until @ref refresh. */
        explicit world_layers(std::string path) : m_path{std::move(path)} {}

        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief Reads the file if it was not read or has changed since; returns whether it was read. */
        bool refresh();

        /** @brief Why the file could not be read the last time; empty when it was. */
        const std::string& problem() const noexcept
        {
            return m_problem;
        }

        /** @brief What a change on disk did to the layers, until the next save; empty for nothing. */
        const std::string& notice() const noexcept
        {
            return m_notice;
        }

        /** @brief The scene holding the world's objects, by path; empty for a world written cell by cell. */
        const std::string& objects() const noexcept
        {
            return m_objects;
        }

        const std::vector<layer_entry>& layers() const noexcept
        {
            return m_layers;
        }

        const layer_entry* find(std::uint64_t id) const noexcept;
        const layer_entry* find(std::string_view name) const noexcept;

        /** @brief Whether there is something to save: the layers differ from the file's, or its partition is due. */
        bool modified() const;

        /**
         * @brief Whether saving is to partition the world, one edited as
         *        one: a layer of its file is renamed or removed here, or was
         *        by a save whose partition has yet to succeed
         *        (@ref set_partitioned).
         */
        bool partition_due() const;

        /** @brief Tells the layers that the world was partitioned since the last @ref save. */
        void set_partitioned() noexcept
        {
            m_partition_owed = false;
        }

        /**
         * @brief Why no layer may be named @p name, for the person typing
         *        it; empty when one may. @p except is the layer to be
         *        renamed.
         *
         * Beyond what a world file refuses (@c assets::parse_world_layout),
         * a name must be fit for the file name of a cell's part, which
         * carries it, on every platform: so two layers, or one and its
         * name in the file, may not differ by case alone, that of letters
         * beyond ASCII included.
         */
        std::string name_problem(std::string_view name, std::optional<std::uint64_t> except = std::nullopt) const;

        /**
         * @brief Why the layer @p id cannot be removed from the file: a cell
         *        of a world written cell by cell has a part of it. Empty
         *        when it can.
         */
        std::string removal_problem(std::uint64_t id) const;

        /** @brief Hides or shows the objects of the layer @p id. */
        void set_hidden(std::uint64_t id, bool hidden);

        bool any_hidden() const noexcept;

        /** @brief An id no layer has had. */
        static std::uint64_t next_id() noexcept;

        /** @brief Puts @p entry at @p index (past the end appends); false when a layer has its name. */
        bool insert(layer_entry entry, std::size_t index);

        /** @brief Takes the layer @p id out; false when there is none. */
        bool erase(std::uint64_t id);

        /**
         * @brief Sets on the layer @p id each field in which @p after
         *        differs from @p before; false, with nothing set, when there
         *        is no such layer or another has the name.
         */
        bool change(std::uint64_t id, const assets::world_data_layer& before, const assets::world_data_layer& after);

        /**
         * @brief Has the layer named @p name be the layer @p id from now on,
         *        in place of the one that was, if it is still here: for an
         *        edit undone or made again after the world file was given a
         *        layer of the name it gives back.
         */
        void stand_in(const std::string& name, std::uint64_t id);

        /**
         * @brief Why the world, with the layers as edited, could not be
         *        partitioned over @p objects (@c assets::partition_world),
         *        the files of its objects; empty when it could.
         */
        std::string partition_problem(const std::vector<assets::scene_object_source>& objects) const;

        /**
         * @brief Writes the layers into the file as it now stands on disk,
         *        read again first, leaving all else in it as it is, unknown
         *        keys too; false, with @p error set and the file as it was,
         *        when it cannot. The file is replaced in one step, so a
         *        write cut short does it no harm.
         *
         * The parts of its cells follow a rename. Those of a removed layer
         * are left out: a world edited as one is to be partitioned next
         * (@ref save_world_layers), and one written cell by cell is refused.
         */
        bool save(std::string& error);

        /**
         * @brief Puts the file and the layers back as they were before the
         *        last @ref save; false, with @p error set and both as the
         *        save left them, when the file cannot be written.
         */
        bool restore(std::string& error);

    private:
        // The file's text and the world it holds, or why there is none.
        std::optional<assets::world_layout> read(std::string& text, std::string& problem) const;
        // Takes in what the file holds now.
        void take(const assets::world_layout& layout);
        // Whether the layers differ from the file's.
        bool edited() const;
        // Whether a layer of the file has another name here, or is not here.
        bool names_changed() const;
        // The layer of the file whose name differs from @p name by case alone, or null.
        const assets::world_data_layer* clash_in_file(std::string_view name) const;
        // Why the layers cannot be saved under the names they have, one of which clashes with another of the file: an
        // undo gives a layer back a name that nobody typed. Empty when they can.
        std::string clash_problem() const;

        std::string m_path;
        std::string m_problem;
        std::string m_notice;
        std::string m_objects;
        std::vector<layer_entry> m_layers;
        // The file's layers as last read or written.
        std::vector<assets::world_data_layer> m_base;
        // By a layer's name in the file, how many cells have a part of it.
        std::map<std::string, std::size_t> m_cells_naming;
        std::optional<std::filesystem::file_time_type> m_written;
        bool m_read{false};
        // Whether a save renamed or removed a layer of the file and the world was not partitioned since. Kept apart
        // from the names, which are the file's own once they are written.
        bool m_partition_owed{false};
        // What the last save replaced.
        std::string m_replaced;
        std::vector<layer_entry> m_replaced_layers;
        std::vector<assets::world_data_layer> m_replaced_base;
        bool m_replaced_owed{false};
    };

    /**
     * @brief Why @p objects, the open objects scene of the world @p layers
     *        are of, is not to be saved now, @p split when as one file per
     *        object: saving would partition the world, for a layer renamed
     *        or removed, and it could not be, so its objects would be left
     *        in layers the world has not. Empty when it can be saved.
     *
     * It finds what the objects and the grids do not allow. What else a
     * partition can fail for, a full disk or a streamed terrain whose file
     * is missing, only @ref save_world_layers finds.
     */
    std::string scene_save_problem(world_layers& layers, runtime::scene& objects, bool split);

    /** @brief How @ref save_world_layers partitions a world: as @ref partition_world does. */
    using partition_world_fn =
        std::function<bool(const std::filesystem::path& content_root, const std::string& world, std::string& error)>;

    /** @brief What @ref save_world_layers did. */
    struct layer_save_report
    {
        /** @brief The worlds partitioned, or tried and left as they were, which need no partition again. */
        std::vector<std::string> partitioned;
        /** @brief Why each world that could not be saved was not, naming it. */
        std::vector<std::string> problems;
    };

    /**
     * @brief Saves the layers of each of @p worlds that has something to
     *        save (@ref world_layers::modified), after the scenes were
     *        saved.
     *
     * A world edited as one, with a layer renamed or removed, is
     * partitioned again under @p content_root in the same step, by
     * @p partition or, without one, @ref partition_world. When that fails
     * the world file is put back as it was and the edits stay unsaved, the
     * partition tried again by every save. The objects are not put back:
     * those saved before name the layers as edited, which the world file
     * has not, until a save succeeds or the edits are undone and saved, and
     * the problem reported says so.
     */
    layer_save_report save_world_layers(const std::filesystem::path& content_root,
                                        const std::vector<std::shared_ptr<world_layers>>& worlds,
                                        const partition_world_fn& partition = {});

    /**
     * @brief The project scene holding the objects of the world whose
     *        objects scene is @p objects, a path as the content under
     *        @p content_root names it; @c nullptr when it is not open.
     */
    runtime::scene* open_objects_scene(runtime::scene_manager& scenes,
                                       const runtime::scene* editor_scene,
                                       const std::filesystem::path& content_root,
                                       const std::string& objects);

    /** @brief The object @p target is part of: the top-level node over it; @c nullptr for a scene's root. */
    runtime::node* object_of(runtime::node& target);

    /**
     * @brief Why @p object, a top-level node of a world's objects scene,
     *        cannot be put in a layer: it is always loaded, or an instance
     *        of a prefab, whose file holds no component of its own for the
     *        partition to read. Empty when it can.
     */
    std::string membership_problem(runtime::node& object);

    /** @brief How many objects of @p scene name each layer, by name. */
    std::map<std::string, std::size_t> count_layer_objects(const runtime::scene& scene);

    /** @brief @ref count_layer_objects of the scene file @p scene and its object files; empty when unreadable. */
    std::map<std::string, std::size_t> count_layer_objects_in_file(const std::filesystem::path& scene);

    /**
     * @brief Why the layer @p id cannot be renamed or removed while
     *        @p objects, the world's open objects scene, is @c nullptr: that
     *        many objects of the scene's files under @p content_root name
     *        it, and would be left in a layer the world has not. Empty when
     *        it can.
     *
     * Reads every object file, so it is for the moment of the edit rather
     * than for each frame.
     */
    std::string closed_scene_problem(const world_layers& layers,
                                     std::uint64_t id,
                                     const runtime::scene* objects,
                                     const std::filesystem::path& content_root);

    /**
     * @brief The objects of @p scene to hide for the layers of @p layers
     *        that are: those naming any of them, since an object of several
     *        layers is in only while every one is.
     */
    std::vector<runtime::node*> objects_to_hide(const runtime::scene& scene, const world_layers& layers);

    /** @brief Adds @p layer after the others. */
    std::unique_ptr<command> make_add_layer_command(std::shared_ptr<world_layers> layers,
                                                    assets::world_data_layer layer);

    /**
     * @brief Removes the layer @p id and takes the objects of @p objects,
     *        the world's open objects scene or @c nullptr, out of it;
     *        @c nullptr when there is no such layer.
     */
    std::unique_ptr<command>
    make_remove_layer_command(std::shared_ptr<world_layers> layers, std::uint64_t id, const runtime::scene* objects);

    /**
     * @brief Names the layer @p id @p name, in the objects of @p objects
     *        too, the world's open objects scene or @c nullptr; @c nullptr
     *        when there is no such layer.
     */
    std::unique_ptr<command> make_rename_layer_command(std::shared_ptr<world_layers> layers,
                                                       std::uint64_t id,
                                                       const std::string& name,
                                                       const runtime::scene* objects);

    /** @brief Gives the layer @p id the initial state @p state; @c nullptr when there is no such layer. */
    std::unique_ptr<command>
    make_layer_state_command(std::shared_ptr<world_layers> layers, std::uint64_t id, assets::data_layer_state state);

    /** @brief Makes the layer @p id one for editing alone, or not; @c nullptr when there is no such layer. */
    std::unique_ptr<command>
    make_layer_editor_only_command(std::shared_ptr<world_layers> layers, std::uint64_t id, bool editor_only);

    /**
     * @brief Puts @p object, a top-level node of a world's objects scene,
     *        in the layer @p name, or takes it out. An object that said
     *        nothing of where it streams gets the component that does, and
     *        loses it again when undone.
     */
    std::unique_ptr<command> make_layer_membership_command(runtime::node& object, const std::string& name, bool in);

    /** @brief Takes every object of @p objects out of the layer @p name, which the world may not have. */
    std::unique_ptr<command> make_clear_layer_command(const runtime::scene& objects, const std::string& name);
} // namespace editor
