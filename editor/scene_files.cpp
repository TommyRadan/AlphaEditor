// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/scene_files.hpp>

#include <algorithm>
#include <exception>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include <assets/asset_database.hpp>
#include <assets/scene_objects.hpp>
#include <assets/world_layout.hpp>
#include <assets/world_partition.hpp>
#include <core/guid.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/string_id.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scene_serializer.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        // Unloads every project scene but @p keep.
        void
        unload_others(runtime::scene_manager& scenes, const runtime::scene& keep, const runtime::scene* editor_scene)
        {
            for (runtime::scene* scene : project_scenes(scenes, editor_scene))
            {
                if (scene != &keep)
                {
                    scenes.unload(*scene);
                }
            }
        }
    } // namespace

    std::vector<runtime::scene*> project_scenes(runtime::scene_manager& scenes, const runtime::scene* editor_scene)
    {
        std::vector<runtime::scene*> found;
        const runtime::scene& persistent = scenes.persistent_scene();
        for (std::size_t i = 0; i < scenes.scene_count(); ++i)
        {
            runtime::scene& scene = scenes.scene_at(i);
            if (&scene != &persistent && &scene != editor_scene)
            {
                found.push_back(&scene);
            }
        }
        return found;
    }

    save_report save_project_scenes(runtime::scene_manager& scenes,
                                    const runtime::scene* editor_scene,
                                    const std::vector<const runtime::scene*>& held)
    {
        save_report report;
        for (runtime::scene* scene : project_scenes(scenes, editor_scene))
        {
            if (std::find(held.begin(), held.end(), scene) != held.end())
            {
                continue;
            }
            const std::filesystem::path path = runtime::default_scene_path(*scene, scenes.name_of(*scene).view());
            if (save_scene_as(*scene, path))
            {
                report.saved.push_back(path);
            }
            else
            {
                ++report.failed;
            }
        }
        return report;
    }

    bool save_scene_as(runtime::scene& scene, const std::filesystem::path& path)
    {
        if (!runtime::save_scene(scene, path))
        {
            return false;
        }
        scene.set_source_path(path);
        return true;
    }

    std::optional<std::filesystem::path>
    convert_scene(runtime::scene_manager& scenes, runtime::scene& scene, runtime::scene_layout layout)
    {
        std::filesystem::path path = runtime::default_scene_path(scene, scenes.name_of(scene).view());
        if (!runtime::save_scene(scene, path, layout))
        {
            return std::nullopt;
        }
        scene.set_source_path(path);
        if (layout == runtime::scene_layout::whole)
        {
            // The save emptied the object directory; removing a directory
            // that still holds anything fails and leaves it be.
            std::error_code ignored;
            std::filesystem::remove(core::default_vfs().resolve(assets::scene_objects_directory(path)), ignored);
        }
        return path;
    }

    std::vector<saved_object> saved_objects_of(runtime::scene& scene)
    {
        std::vector<saved_object> objects;
        std::set<core::guid> known;
        for (runtime::node* object : scene.root.children())
        {
            const runtime::scene_document saved = runtime::save_subtree(*object);
            if (saved.node_count() == 0)
            {
                continue;
            }
            core::guid id = object->object_id();
            if (id.is_nil() || known.contains(id))
            {
                id = core::guid::generate();
            }
            known.insert(id);
            objects.push_back({.object = object->handle(), .id = id, .text = saved.to_string()});
        }
        return objects;
    }

    assets::scene_object_source object_file_of(const core::guid& id, std::string_view text, std::size_t order)
    {
        json document = json::parse(text);
        json file = json::object();
        file["format"] = std::string{assets::scene_object_format};
        file["version"] = document.at("version");
        file["guid"] = id.to_string();
        file["order"] = order;
        file["nodes"] = std::move(document.at("nodes"));
        return {id.to_string() + std::string{assets::scene_object_extension},
                file.dump(-1, ' ', false, json::error_handler_t::replace)};
    }

    std::vector<object_file> object_files_of(runtime::scene& scene)
    {
        std::vector<object_file> files;
        for (const saved_object& saved : saved_objects_of(scene))
        {
            files.push_back({.object = saved.object.get(), .file = object_file_of(saved.id, saved.text, files.size())});
        }
        return files;
    }

    std::string content_name_of(const std::filesystem::path& content_root, const std::filesystem::path& path)
    {
        std::filesystem::path relative = path.lexically_normal();
        if (relative.is_absolute())
        {
            relative = relative.lexically_relative(content_root.lexically_normal());
            if (relative.empty() || *relative.begin() == "..")
            {
                return {};
            }
        }
        return core::os::generic_path_to_utf8(relative);
    }

    std::vector<std::string> partition_worlds_of(const assets::asset_database& database,
                                                 const std::vector<std::filesystem::path>& saved,
                                                 const std::vector<std::string>& done,
                                                 std::vector<std::string>* problems)
    {
        // A scene opened from the Assets panel saves to its absolute path, the startup scene to its path under the
        // content root; both are compared as the content names them.
        std::vector<std::string> saved_paths;
        for (const std::filesystem::path& path : saved)
        {
            if (std::string name = content_name_of(database.root(), path); !name.empty())
            {
                saved_paths.push_back(std::move(name));
            }
        }
        std::vector<std::string> partitioned;
        for (const assets::asset_record& record : database.records())
        {
            if (record.importer != "world" || record.path.starts_with("engine:") ||
                std::find(done.begin(), done.end(), record.path) != done.end())
            {
                continue;
            }
            std::string text;
            if (!core::os::read_text_file(database.root() / core::os::utf8_path(record.path), text))
            {
                continue;
            }
            const std::optional<assets::world_layout> layout = assets::parse_world_layout(text);
            if (!layout || layout->objects.empty())
            {
                continue;
            }
            const std::string objects = content_name_of(database.root(), core::os::utf8_path(layout->objects));
            if (std::find(saved_paths.begin(), saved_paths.end(), objects) == saved_paths.end())
            {
                continue;
            }
            std::string error;
            if (partition_world(database.root(), record.path, error))
            {
                LOG_INF("editor: partitioned the world %s", record.path.c_str());
                partitioned.push_back(record.path);
            }
            else
            {
                LOG_ERR("editor: the world %s could not be partitioned: %s", record.path.c_str(), error.c_str());
                if (problems != nullptr)
                {
                    problems->push_back("The world " + record.path + " could not be partitioned: " + error +
                                        ". Its objects are saved, but it streams them as they were before until a "
                                        "save partitions it.");
                }
            }
        }
        return partitioned;
    }

    bool partition_world(const std::filesystem::path& content_root, const std::string& world, std::string& error)
    {
        try
        {
            return assets::partition_world_file(content_root, world, {}, &error);
        }
        catch (const std::exception& failure)
        {
            error = world + ": " + failure.what();
            return false;
        }
    }

    runtime::scene*
    open_scene(runtime::scene_manager& scenes, const std::filesystem::path& path, const runtime::scene* editor_scene)
    {
        // Additive: a single load would unload the editor's scene too.
        runtime::scene* opened = runtime::load_scene(scenes, path, true);
        if (opened == nullptr)
        {
            return nullptr;
        }
        unload_others(scenes, *opened, editor_scene);
        scenes.set_active_scene(*opened);
        LOG_INF("editor: opened %s", core::os::path_to_utf8(path).c_str());
        return opened;
    }

    runtime::scene&
    new_scene(runtime::scene_manager& scenes, const std::string& name, const runtime::scene* editor_scene)
    {
        const core::string_id id{name};
        if (runtime::scene* existing = scenes.find(id); existing != nullptr)
        {
            scenes.unload(*existing);
        }
        runtime::scene& created = scenes.load(id, runtime::load_mode::additive);
        unload_others(scenes, created, editor_scene);
        scenes.set_active_scene(created);
        return created;
    }
} // namespace editor
