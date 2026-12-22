// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file hlod_preview_panel.cpp
 * @brief The preview of a cell's HLOD in the standalone editor
 *        (@c editor::hlod_preview): what the World panel offers and says of
 *        it, the job that builds it, and the node that draws it in the
 *        editor's own scene, which no save, list, play or bake takes, while
 *        the cell's objects are hidden for it.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <assets/color.hpp>
#include <assets/hlod_build.hpp>
#include <assets/world_layout.hpp>
#include <core/job_pool.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/data_layers.hpp>
#include <editor/hlod_preview.hpp>
#include <editor/world_map.hpp>
#include <rendering_engine/material_library.hpp>
#include <rendering_engine/materials/standard_material.hpp>
#include <rendering_engine/renderer.hpp>
#include <rendering_engine/resources/asset_cache.hpp>
#include <rendering_engine/resources/mesh_asset.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using stage = hlod_preview::stage;

        // The material the cook gives an HLOD's scene: the textures baked for it, or its mean colour.
        std::shared_ptr<rendering_engine::material> make_hlod_material(rendering_engine::renderer& renderer,
                                                                       rendering_engine::asset_cache& cache,
                                                                       const assets::cell_hlod& hlod,
                                                                       const std::string& key)
        {
            std::shared_ptr<rendering_engine::standard_material> material =
                renderer.materials().create_shared_material_as<rendering_engine::standard_material>("standard");
            if (material == nullptr)
            {
                return nullptr;
            }
            material->set_roughness(1.0f);
            if (hlod.textures)
            {
                material->set_metalness(1.0f);
                material->set_albedo_map(cache.load_texture_from_image(
                    key + ":base_color", hlod.textures->base_color, assets::color_space::srgb));
                material->set_normal_map(
                    cache.load_texture_from_image(key + ":normal", hlod.textures->normal, assets::color_space::linear));
                material->set_orm_map(
                    cache.load_texture_from_image(key + ":orm", hlod.textures->orm, assets::color_space::linear));
                return material;
            }
            const auto channel = [](float component)
            { return static_cast<std::uint8_t>(std::lround(std::clamp(component, 0.0f, 1.0f) * 255.0f)); };
            material->set_base_color(assets::color{channel(hlod.base_color.x),
                                                   channel(hlod.base_color.y),
                                                   channel(hlod.base_color.z),
                                                   channel(hlod.base_color.w)});
            return material;
        }

        // @p names in one line.
        std::string listed(const std::vector<std::string>& names)
        {
            std::string text;
            for (const std::string& name : names)
            {
                text += (text.empty() ? "" : ", ") + name;
            }
            return text;
        }
    } // namespace

    assets::world_layout editor_layer::world_as_edited() const
    {
        assets::world_layout layout;
        if (const std::optional<assets::world_layout>& held = m_world.file.layout(); held.has_value())
        {
            layout.objects = held->objects;
            layout.grids = held->grids;
            layout.data_layers = held->data_layers;
            layout.streaming = held->streaming;
        }
        if (const auto edited = m_world.layers.find(m_world.path); edited != m_world.layers.end())
        {
            layout.data_layers.clear();
            for (const layer_entry& each : edited->second->layers())
            {
                layout.data_layers.push_back(each.layer);
            }
        }
        return layout;
    }

    runtime::scene* editor_layer::open_scene_of(const std::string& path) const
    {
        return m_engine->asset_database != nullptr
                   ? open_objects_scene(*m_engine->scenes, m_scene_view.scene, m_engine->asset_database->root(), path)
                   : nullptr;
    }

    void editor_layer::draw_hlod_preview()
    {
        const world_panel_state& state = m_world;
        hlod_preview& preview = m_hlod.preview;
        // As the data layers: the engine's own worlds and those of a running game are for looking at.
        if (m_mode != editor_mode::standalone || m_engine->asset_database == nullptr || m_scene_view.scene == nullptr ||
            !state.file.layout() || state.path.starts_with("engine:"))
        {
            return;
        }
        ImGui::PushID("hlod_preview");
        ImGui::BeginDisabled(playing() || m_lighting.job != nullptr);
        if (preview.state() == stage::building)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Building the HLOD of %s: %.0f s", preview.cell().c_str(), preview.seconds());
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                preview.turn_off();
            }
        }
        else if (preview.state() == stage::shown)
        {
            const hlod_summary& shown = preview.summary();
            if (ImGui::Button("Turn off"))
            {
                preview.turn_off();
            }
            ImGui::SameLine();
            ImGui::Text("HLOD of %s: %zu of %zu triangles, %zu %s hidden",
                        preview.cell().c_str(),
                        shown.triangles,
                        shown.source_triangles,
                        shown.objects,
                        shown.objects == 1 ? "object" : "objects");
            if (!shown.shared.empty())
            {
                ImGui::TextWrapped("Hidden in the cells around it too: %s", listed(shown.shared).c_str());
            }
        }

        const map_cell* cell = state.selected ? &state.map.cells()[*state.selected] : nullptr;
        if (preview.state() != stage::building && cell != nullptr && cell->name != preview.cell())
        {
            draw_hlod_offer(*cell);
        }
        else if (preview.state() == stage::off && cell == nullptr)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Click a cell to preview its HLOD");
        }
        ImGui::EndDisabled();
        if (!preview.message().empty())
        {
            ImGui::TextWrapped("%s", preview.message().c_str());
        }
        ImGui::PopID();
    }

    void editor_layer::draw_hlod_offer(const map_cell& cell)
    {
        const assets::world_layout layout = world_as_edited();
        const std::string& scene = layout.objects.empty() ? cell.scene : layout.objects;
        if (open_scene_of(scene) == nullptr)
        {
            ImGui::TextWrapped("A cell's HLOD is previewed over its objects, in their scene.");
            if (!scene.empty() && ImGui::SmallButton(("Open " + scene).c_str()))
            {
                request(document_state::pending_action::open_scene,
                        core::os::path_to_utf8(m_engine->asset_database->root() / core::os::utf8_path(scene)));
            }
            return;
        }
        if (ImGui::Button(("Preview the HLOD of " + cell.name).c_str()))
        {
            build_hlod_preview(cell);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Builds what stands in for the cell from afar, as the cook does, and draws it in place\n"
                              "of the cell's objects until it is turned off or one of them changes. Models, textures\n"
                              "and terrain are taken as they are saved.");
        }
        if (layout.streaming.hlod_distance <= 0.0f)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(the world has no hlod_distance: its cook makes none)");
        }
    }

    void editor_layer::build_hlod_preview(const map_cell& cell)
    {
        assets::world_layout layout = world_as_edited();
        runtime::scene* objects = open_scene_of(layout.objects.empty() ? cell.scene : layout.objects);
        if (objects == nullptr)
        {
            return;
        }
        // The objects as a save has them: not posed by a sequence, nor half edited.
        end_sequence_preview();
        commit_edits(true);
        const assets::world_cell wanted{.name = cell.name, .scene = cell.scene};
        m_hlod.preview.build(
            m_world.path,
            *objects,
            make_hlod_source(
                *objects, m_hidden_nodes, std::move(layout), wanted, content_files_of(*m_engine->asset_database)),
            m_edits.history.state(),
            [this](std::function<void()> job) { m_engine->jobs->dispatch(std::move(job)); });
    }

    void editor_layer::update_hlod_preview()
    {
        hlod_preview& preview = m_hlod.preview;
        // The edited scenes stand still while a game plays, and a bake lights them as they are saved.
        const bool waits = playing() || m_lighting.job != nullptr;
        if (preview.state() != stage::off && !waits)
        {
            // A sequence that poses an object of the cell shows it, which the HLOD cannot follow.
            const std::vector<runtime::node*> hidden = preview.objects_to_hide();
            const bool posed = std::any_of(
                m_sequencer.saved.begin(),
                m_sequencer.saved.end(),
                [&hidden](const sequencer_state::saved_pose& each)
                {
                    runtime::node* node = each.node.get();
                    return node != nullptr && std::find(hidden.begin(), hidden.end(), object_of(*node)) != hidden.end();
                });
            if (posed)
            {
                preview.turn_off("The sequence previewed moves an object of the cell.");
            }
            const bool known = m_world.path == preview.world() && m_world.file.layout().has_value();
            const assets::world_layout layout = known ? world_as_edited() : assets::world_layout{};
            preview.update(
                open_scene_of(preview.scene()), known ? &layout : nullptr, m_edits.history.state(), m_hidden_nodes);
            if (std::optional<assets::cell_hlod> hlod = preview.take_hlod())
            {
                draw_hlod(std::move(*hlod));
            }
        }

        if (runtime::node* drawn = m_hlod.drawn.get(); drawn != nullptr)
        {
            if (preview.state() != stage::shown)
            {
                release_hlod();
            }
            else if (drawn->is_active() == waits)
            {
                drawn->set_active(!waits);
            }
        }
    }

    void editor_layer::draw_hlod(assets::cell_hlod hlod)
    {
        release_hlod();
        rendering_engine::renderer* renderer = m_engine->renderer.get();
        rendering_engine::asset_cache* cache = m_engine->assets.get();
        std::shared_ptr<rendering_engine::material> material;
        std::shared_ptr<rendering_engine::mesh_asset> mesh;
        if (renderer != nullptr && cache != nullptr)
        {
            // A key for each HLOD built: one before it may still be held by a frame in flight.
            const std::string key = "editor:hlod:" + std::to_string(++m_hlod.drawn_count);
            material = make_hlod_material(*renderer, *cache, hlod, key);
            mesh = cache->get_or_create_mesh(key, [&hlod] { return std::move(hlod.mesh); });
        }
        if (material == nullptr || mesh == nullptr)
        {
            m_hlod.preview.turn_off("The HLOD could not be drawn; the log says why.");
            return;
        }
        // Its vertices are in world space.
        runtime::node& node = m_scene_view.scene->create_node(core::string_id{"hlod:" + m_hlod.preview.cell()});
        node.add_component(runtime::mesh_component{std::move(material), std::move(mesh)});
        m_hlod.drawn = node.handle();
        const hlod_summary& shown = m_hlod.preview.summary();
        LOG_INF("editor: the HLOD of %s: %zu of %zu triangles, for %zu objects",
                m_hlod.preview.cell().c_str(),
                shown.triangles,
                shown.source_triangles,
                shown.objects);
    }

    void editor_layer::release_hlod()
    {
        if (runtime::node* drawn = m_hlod.drawn.get(); drawn != nullptr && drawn->scene() != nullptr)
        {
            drawn->set_active(false);
            drawn->scene()->destroy_node(*drawn);
        }
        m_hlod.drawn = {};
    }
} // namespace editor

#endif
