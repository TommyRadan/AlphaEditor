// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/hlod_preview.hpp>

#include <algorithm>
#include <exception>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include <assets/asset_database.hpp>
#include <assets/gltf_importer.hpp>
#include <assets/mesh_data.hpp>
#include <assets/mesh_generators.hpp>
#include <assets/scene_objects.hpp>
#include <assets/texture_decode.hpp>
#include <assets/world_partition.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/hidden_nodes.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/resources/mesh_asset.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_assets.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        // How often the files an HLOD shown was built from are looked at.
        constexpr std::chrono::seconds k_look_interval{1};

        constexpr std::string_view k_gltf_prefix = "gltf:";
        constexpr std::string_view k_split_scene =
            R"({"format": "alphaengine.scene", "version": 4, "layout": "split"})";

        std::optional<std::filesystem::file_time_type> written_at(const std::filesystem::path& file)
        {
            std::error_code missing;
            const std::filesystem::file_time_type written = std::filesystem::last_write_time(file, missing);
            return missing ? std::nullopt : std::optional{written};
        }

        // Whether the partition may cut the object in @p file into a part for each cell it reaches.
        bool reaches_across_cells(const assets::scene_object_source& file)
        {
            const json object = json::parse(file.text);
            const json& root = object.at("nodes").at(0);
            const auto components = root.find("components");
            return components != root.end() && std::any_of(components->begin(),
                                                           components->end(),
                                                           [](const json& component)
                                                           {
                                                               const std::string type =
                                                                   component.value("type", std::string{});
                                                               return type == "terrain" || type == "foliage";
                                                           });
        }

        // The box of each mesh @p scene draws, by the reference a scene file names it by.
        std::map<std::string, core::math::aabb> mesh_bounds_of(runtime::scene& scene)
        {
            std::map<std::string, core::math::aabb> bounds;
            scene.each<runtime::mesh_component>(
                [&bounds](runtime::node&, const runtime::mesh_component& drawn)
                {
                    if (drawn.mesh() != nullptr)
                    {
                        bounds.emplace(runtime::mesh_reference(*drawn.mesh()), drawn.mesh()->bounds);
                    }
                });
            return bounds;
        }

        // An object's box as the partition takes it, from the boxes of @p bounds and, for a mesh not among them, its
        // geometry from @p load.
        assets::world_object_bounds_fn object_bounds(const std::map<std::string, core::math::aabb>& bounds,
                                                     assets::hlod_mesh_loader load)
        {
            auto boxes = std::make_shared<std::map<std::string, assets::mesh_data>>();
            for (const auto& [reference, box] : bounds)
            {
                (*boxes)[reference].bounds = box;
            }
            return assets::mesh_object_bounds(
                [boxes, load = std::move(load)](const std::string& reference, const std::string& guid)
                {
                    const auto known = boxes->find(reference);
                    return known != boxes->end() ? &known->second : load(reference, guid);
                });
        }

        // Whether the two worlds sort the same objects into the same cells.
        bool same_grids(const assets::world_layout& a, const assets::world_layout& b)
        {
            return a.objects == b.objects && std::equal(a.grids.begin(),
                                                        a.grids.end(),
                                                        b.grids.begin(),
                                                        b.grids.end(),
                                                        [](const assets::world_grid& x, const assets::world_grid& y)
                                                        { return x.name == y.name && x.cell_size == y.cell_size; });
        }

        // Reads what the objects name from the files of the content, each once, as the cook's loaders do.
        class content_reader
        {
        public:
            content_reader(const content_files& files, const std::atomic<bool>& cancelled)
                : m_files{files}, m_cancelled{cancelled}
            {
            }

            content_reader(const content_reader&) = delete;
            content_reader& operator=(const content_reader&) = delete;

            // Good as long as the reader is.
            assets::hlod_loaders loaders()
            {
                return assets::hlod_loaders{
                    .mesh = [this](const std::string& reference, const std::string& guid)
                    { return mesh(reference, guid); },
                    .texture = [this](const std::string& path, const std::string& guid) { return texture(path, guid); },
                    .file = [this](const std::string& path, const std::string& guid) { return file(path, guid); }};
            }

            // Has @p made, a file of the partition's, read as one of the content's.
            void add(assets::world_partition_file made)
            {
                if (made.path.ends_with(".png"))
                {
                    std::optional<assets::image>& texture = m_textures[made.path];
                    try
                    {
                        texture =
                            assets::image{reinterpret_cast<const std::uint8_t*>(made.bytes.data()), made.bytes.size()};
                    }
                    catch (const std::exception&)
                    {
                        texture.reset();
                    }
                }
                m_bytes[made.path] = std::move(made.bytes);
            }

            // The files read, with the time each had before it was.
            std::map<std::filesystem::path, std::optional<std::filesystem::file_time_type>> take_read()
            {
                return std::move(m_read);
            }

        private:
            const assets::mesh_data* mesh(const std::string& reference, const std::string& guid)
            {
                if (m_cancelled)
                {
                    return nullptr;
                }
                const std::size_t hash = reference.rfind('#');
                if (!reference.starts_with(k_gltf_prefix) || hash == std::string::npos)
                {
                    const auto [entry, made] = m_meshes.try_emplace(reference);
                    if (made)
                    {
                        entry->second = assets::mesh_generators::generate_from_cache_key(reference);
                    }
                    return entry->second ? &*entry->second : nullptr;
                }
                const std::string named = reference.substr(k_gltf_prefix.size(), hash - k_gltf_prefix.size());
                const std::string model = m_files.current_path(named, guid);
                if (m_models.insert(model).second)
                {
                    import(model);
                }
                const auto found = m_meshes.find(model + reference.substr(hash));
                return found != m_meshes.end() && found->second ? &*found->second : nullptr;
            }

            void import(const std::string& model)
            {
                try
                {
                    assets::gltf_document document = assets::import_gltf(noted(model));
                    for (assets::gltf_primitive& primitive : document.primitives)
                    {
                        const std::size_t at = primitive.key.rfind('#');
                        if (at != std::string::npos)
                        {
                            m_meshes[model + primitive.key.substr(at)] = std::move(primitive.geometry);
                        }
                    }
                }
                catch (const std::exception& failure)
                {
                    LOG_WRN("editor: an HLOD preview leaves out the model %s, which could not be imported: %s",
                            model.c_str(),
                            failure.what());
                }
            }

            const assets::image* texture(const std::string& path, const std::string& guid)
            {
                if (m_cancelled)
                {
                    return nullptr;
                }
                const std::string name = m_files.current_path(path, guid);
                const auto [entry, made] = m_textures.try_emplace(name);
                if (made)
                {
                    std::string problem;
                    entry->second = decode(noted(name), problem);
                    if (!problem.empty())
                    {
                        LOG_WRN("editor: an HLOD preview leaves out the texture %s, which could not be read: %s",
                                name.c_str(),
                                problem.c_str());
                    }
                }
                return entry->second ? &*entry->second : nullptr;
            }

            // The texels in @p file; none for a file with levels of its own, whose blocks no HLOD is baked from.
            static std::optional<assets::image> decode(const std::filesystem::path& file, std::string& problem)
            {
                std::vector<std::byte> bytes;
                if (!core::os::read_file(file, bytes, &problem))
                {
                    return std::nullopt;
                }
                try
                {
                    assets::decoded_texture decoded = assets::decode_texture_bytes(bytes.data(),
                                                                                   bytes.size(),
                                                                                   file,
                                                                                   assets::color_space::srgb,
                                                                                   assets::compressed_format_support{});
                    if (!decoded.has_levels() && decoded.image.get_width() > 0)
                    {
                        return std::move(decoded.image);
                    }
                }
                catch (const std::exception& failure)
                {
                    problem = failure.what();
                }
                return std::nullopt;
            }

            const std::vector<std::byte>* file(const std::string& path, const std::string& guid)
            {
                if (m_cancelled)
                {
                    return nullptr;
                }
                const std::string name = m_files.current_path(path, guid);
                const auto [entry, made] = m_bytes.try_emplace(name);
                std::vector<std::byte> bytes;
                if (made && core::os::read_file(noted(name), bytes))
                {
                    entry->second = std::move(bytes);
                }
                return entry->second ? &*entry->second : nullptr;
            }

            // The native file of the asset at @p path, noted as one about to be read.
            std::filesystem::path noted(const std::string& path)
            {
                std::filesystem::path file = m_files.file_of(path);
                m_read.try_emplace(file, written_at(file));
                return file;
            }

            const content_files& m_files;
            const std::atomic<bool>& m_cancelled;
            std::map<std::string, std::optional<assets::mesh_data>> m_meshes;
            std::set<std::string> m_models;
            std::map<std::string, std::optional<assets::image>> m_textures;
            std::map<std::string, std::optional<std::vector<std::byte>>> m_bytes;
            std::map<std::filesystem::path, std::optional<std::filesystem::file_time_type>> m_read;
        };

        // A source's objects as the partition takes them: the file of each, or those it is cut into.
        struct partition_input
        {
            std::vector<assets::scene_object_source> files;
            // The object each file is of, an index into the source's.
            std::vector<std::size_t> owners;
            std::map<std::string, assets::world_object_bounds> bounds;
        };

        // Cuts the objects one by one, so that what one is cut into is known to be of it. Nullopt, with why, when the
        // cook could not.
        std::optional<partition_input>
        cut_objects(const hlod_source& source, content_reader& reader, std::string& problem)
        {
            partition_input input;
            const assets::hlod_file_loader load_file = reader.loaders().file;
            for (std::size_t index = 0; index < source.objects.size(); ++index)
            {
                std::optional<assets::streamed_objects> cut = assets::cut_streamed_objects(
                    source.layout,
                    {object_file_of(source.objects[index].id, source.objects[index].text, index)},
                    load_file,
                    "hlod_preview",
                    &problem);
                if (!cut)
                {
                    return std::nullopt;
                }
                for (assets::scene_object_source& file : cut->objects)
                {
                    input.files.push_back(std::move(file));
                    input.owners.push_back(index);
                }
                for (assets::world_partition_file& made : cut->files)
                {
                    reader.add(std::move(made));
                }
                input.bounds.merge(cut->bounds);
            }
            return input;
        }

        // The cell of @p source with the files in it of @p input; none, with why, when no object is in it.
        std::optional<assets::partitioned_cell>
        find_cell(const hlod_source& source, const partition_input& input, content_reader& reader, std::string& problem)
        {
            std::string reason;
            const assets::world_object_bounds_fn bounds =
                assets::streamed_object_bounds(input.bounds, object_bounds(source.mesh_bounds, reader.loaders().mesh));
            std::optional<assets::world_partition> partition =
                assets::partition_world(source.layout, input.files, bounds, &reason);
            if (!partition)
            {
                problem = "The world cannot be partitioned: " + reason;
                return std::nullopt;
            }
            const auto cell =
                std::find_if(partition->cells.begin(),
                             partition->cells.end(),
                             [&source](const assets::partitioned_cell& each) { return each.cell.name == source.cell; });
            if (cell == partition->cells.end())
            {
                problem = "No object is in the cell any more.";
                return std::nullopt;
            }
            return std::move(*cell);
        }

        // The files of the objects @p source's cell draws its HLOD of, with all the cell's objects noted in
        // @p result; none, with why, when there are none.
        std::vector<assets::scene_object_source>
        cell_files(const hlod_source& source, content_reader& reader, hlod_result& result)
        {
            std::vector<assets::scene_object_source> files;
            if (source.layout.objects.empty())
            {
                for (std::size_t index = 0; index < source.objects.size(); ++index)
                {
                    files.push_back(object_file_of(source.objects[index].id, source.objects[index].text, index));
                    result.members.push_back(index);
                }
                return files;
            }

            std::string reason;
            std::optional<partition_input> input = cut_objects(source, reader, reason);
            if (!input)
            {
                result.problem = "The world cannot be partitioned: " + reason;
                return files;
            }
            const std::optional<assets::partitioned_cell> cell = find_cell(source, *input, reader, result.problem);
            if (!cell)
            {
                return files;
            }
            // How many files each object has in the cell, against those it has in all.
            std::map<std::size_t, std::size_t> held;
            for (const std::size_t file : cell->objects)
            {
                ++held[input->owners[file]];
            }
            for (const assets::partitioned_part& part : cell->parts)
            {
                for (const std::size_t file : part.objects)
                {
                    ++held[input->owners[file]];
                }
            }
            for (const auto& [object, count] : held)
            {
                result.members.push_back(object);
                if (static_cast<std::size_t>(std::count(input->owners.begin(), input->owners.end(), object)) != count)
                {
                    result.shared.push_back(object);
                }
            }
            for (const std::size_t file : cell->objects)
            {
                files.push_back(std::move(input->files[file]));
            }
            if (files.empty())
            {
                result.problem = "The cell holds objects of data layers alone, which are in no HLOD.";
            }
            return files;
        }
    } // namespace

    std::string content_files::current_path(const std::string& path, const std::string& guid) const
    {
        if (const std::optional<core::guid> id = core::guid::parse(guid))
        {
            if (const auto found = paths.find(*id); found != paths.end())
            {
                return found->second;
            }
        }
        return path;
    }

    std::filesystem::path content_files::file_of(const std::string& path) const
    {
        const auto found = elsewhere.find(path);
        return found != elsewhere.end() ? found->second : root / core::os::utf8_path(path);
    }

    content_files content_files_of(const assets::asset_database& database)
    {
        content_files files;
        files.root = database.root();
        for (const assets::asset_record& record : database.records())
        {
            files.paths.emplace(record.guid, record.path);
            const std::optional<std::filesystem::path> file = database.source_path(record.path);
            if (file && *file != files.file_of(record.path))
            {
                files.elsewhere.emplace(record.path, *file);
            }
        }
        return files;
    }

    hlod_source make_hlod_source(runtime::scene& objects,
                                 hidden_nodes& hidden,
                                 assets::world_layout layout,
                                 const assets::world_cell& cell,
                                 content_files files)
    {
        hidden.lift();
        hlod_source source;
        source.cell = cell.name;
        source.scene = layout.objects.empty() ? cell.scene : layout.objects;
        source.layout = std::move(layout);
        source.objects = saved_objects_of(objects);
        source.mesh_bounds = mesh_bounds_of(objects);
        source.files = std::move(files);
        return source;
    }

    hlod_result build_hlod(const hlod_source& source, const std::atomic<bool>& cancelled)
    {
        hlod_result result;
        content_reader reader{source.files, cancelled};
        const std::vector<assets::scene_object_source> files = cell_files(source, reader, result);
        if (!files.empty() && !cancelled)
        {
            std::vector<std::string> problems;
            const std::optional<std::string> scene =
                assets::join_scene_objects(k_split_scene, files, false, problems, &result.problem);
            if (scene && problems.empty())
            {
                result.hlod = assets::build_textured_cell_hlod(*scene, reader.loaders(), {}, {}, &result.problem);
            }
            else if (!problems.empty())
            {
                result.problem = problems.front();
            }
        }
        if (!result.hlod && result.problem.empty())
        {
            result.problem = "The cell holds nothing an HLOD is made of: opaque meshes, terrain and trees, active and "
                             "at rest.";
        }
        result.files = reader.take_read();
        return result;
    }

    // What the preview and its job share: the source is there before the job starts, the result before done is set.
    struct hlod_preview::job
    {
        explicit job(hlod_source built_from) : source{std::move(built_from)} {}

        const hlod_source source;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> done{false};
        hlod_result result;
    };

    hlod_preview::~hlod_preview()
    {
        turn_off();
    }

    double hlod_preview::seconds() const
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_started).count();
    }

    void hlod_preview::build(std::string world,
                             const runtime::scene& objects,
                             hlod_source source,
                             std::uint64_t revision,
                             const dispatcher& dispatch)
    {
        turn_off();
        m_stage = stage::building;
        m_world = std::move(world);
        m_cell = source.cell;
        m_scene_path = source.scene;
        m_scene = &objects;
        m_revision = revision;
        m_started = std::chrono::steady_clock::now();
        m_job = std::make_shared<job>(std::move(source));
        dispatch(
            [asked = m_job]
            {
                try
                {
                    asked->result = build_hlod(asked->source, asked->cancelled);
                }
                catch (const std::exception& failure)
                {
                    asked->result = hlod_result{};
                    asked->result.problem = failure.what();
                }
                asked->done.store(true, std::memory_order_release);
            });
    }

    void hlod_preview::update(runtime::scene* objects,
                              const assets::world_layout* layout,
                              std::uint64_t revision,
                              hidden_nodes& hidden)
    {
        if (m_stage == stage::off)
        {
            return;
        }
        if (objects == nullptr || objects != m_scene)
        {
            turn_off("The scene of the cell's objects was closed.");
            return;
        }
        if (layout != nullptr && !same_grids(*layout, m_job->source.layout))
        {
            turn_off("The grids of the world have changed.");
            return;
        }
        if (m_stage == stage::building && !m_job->done.load(std::memory_order_acquire))
        {
            return;
        }
        const bool built = m_stage == stage::building;
        if (built && !m_job->result.hlod)
        {
            turn_off(m_job->result.problem);
            return;
        }
        const bool edited = revision != m_revision;
        const auto now = std::chrono::steady_clock::now();
        if (built || edited || now - m_looked >= k_look_interval)
        {
            m_looked = now;
            m_revision = revision;
            if (edited && cell_changed(*objects, layout != nullptr ? *layout : m_job->source.layout, hidden))
            {
                turn_off("The objects of the cell have changed.");
                return;
            }
            if (files_changed())
            {
                turn_off("A file that the HLOD was built from has changed.");
                return;
            }
        }
        if (built)
        {
            show();
        }
    }

    void hlod_preview::show()
    {
        const hlod_result& result = m_job->result;
        m_stage = stage::shown;
        m_summary.triangles = result.hlod->mesh.indices.size() / 3;
        m_summary.source_triangles = result.hlod->source_triangles;
        m_summary.objects = result.members.size();
        for (const std::size_t object : result.shared)
        {
            if (const runtime::node* shared = m_job->source.objects[object].object.get(); shared != nullptr)
            {
                m_summary.shared.emplace_back(shared->name().view());
            }
        }
    }

    void hlod_preview::turn_off(std::string why)
    {
        if (m_job != nullptr)
        {
            m_job->cancelled = true;
            m_job.reset();
        }
        m_stage = stage::off;
        m_world.clear();
        m_cell.clear();
        m_scene_path.clear();
        m_message = std::move(why);
        m_scene = nullptr;
        m_summary = hlod_summary{};
    }

    std::optional<assets::cell_hlod> hlod_preview::take_hlod()
    {
        return m_stage == stage::shown ? std::exchange(m_job->result.hlod, std::nullopt) : std::nullopt;
    }

    std::vector<runtime::node*> hlod_preview::objects_to_hide() const
    {
        std::vector<runtime::node*> hidden;
        if (m_stage == stage::shown)
        {
            for (const std::size_t member : m_job->result.members)
            {
                if (runtime::node* object = m_job->source.objects[member].object.get(); object != nullptr)
                {
                    hidden.push_back(object);
                }
            }
        }
        return hidden;
    }

    bool hlod_preview::files_changed() const
    {
        return std::any_of(m_job->result.files.begin(),
                           m_job->result.files.end(),
                           [](const auto& file) { return written_at(file.first) != file.second; });
    }

    bool
    hlod_preview::cell_changed(runtime::scene& objects, const assets::world_layout& layout, hidden_nodes& hidden) const
    {
        const hlod_source& source = m_job->source;
        const std::vector<std::size_t>& members = m_job->result.members;
        std::unordered_map<std::uint32_t, std::size_t> before;
        for (std::size_t index = 0; index < source.objects.size(); ++index)
        {
            before.emplace(source.objects[index].object.slot, index);
        }

        // The cell's own objects have to be the same ones, in the same order and as they were; the rest, those new or
        // no longer as they were, may be in the cell now.
        hidden.lift();
        std::size_t next = 0;
        std::vector<saved_object> others;
        for (saved_object& now : saved_objects_of(objects))
        {
            const auto found = before.find(now.object.slot);
            const saved_object* old = found != before.end() ? &source.objects[found->second] : nullptr;
            const bool same = old != nullptr && old->object == now.object && old->text == now.text;
            if (old != nullptr && std::binary_search(members.begin(), members.end(), found->second))
            {
                if (!same || members[next] != found->second)
                {
                    return true;
                }
                ++next;
            }
            else if (!same)
            {
                others.push_back(std::move(now));
            }
        }
        if (next != members.size())
        {
            return true;
        }
        if (others.empty() || layout.objects.empty())
        {
            return !others.empty();
        }

        // Where the partition would put each of the others. One it refuses is in no cell.
        const std::atomic<bool> never{false};
        content_reader reader{source.files, never};
        const assets::world_object_bounds_fn bounds = object_bounds(mesh_bounds_of(objects), reader.loaders().mesh);
        return std::any_of(others.begin(),
                           others.end(),
                           [&](const saved_object& each)
                           {
                               const assets::scene_object_source file = object_file_of(each.id, each.text, 0);
                               if (reaches_across_cells(file))
                               {
                                   return true;
                               }
                               const std::optional<assets::world_partition> partition =
                                   assets::partition_world(layout, {file}, bounds);
                               return partition && std::any_of(partition->cells.begin(),
                                                               partition->cells.end(),
                                                               [&source](const assets::partitioned_cell& cell)
                                                               { return cell.cell.name == source.cell; });
                           });
    }
} // namespace editor
