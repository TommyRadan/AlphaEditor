// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file particle_effect_panel.cpp
 * @brief The Particle Effect panel: a particle effect
 *        (assets/particle_effect.hpp) edited as its parameters and emitters,
 *        an inspector for the selected emitter's emission, shape, start
 *        values, curves over life, forces, collision, rendering and
 *        bindings, and a live preview of the effect on a stage of the
 *        editor's scene, which also plays, when asked, on the scenes' nodes
 *        that play the effect's file.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <assets/mesh_generators.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/time.hpp>
#include <rendering_engine/camera/perspective_camera.hpp>
#include <rendering_engine/lighting/point_light.hpp>
#include <rendering_engine/material_library.hpp>
#include <rendering_engine/materials/material.hpp>
#include <rendering_engine/render_stats.hpp>
#include <rendering_engine/render_texture.hpp>
#include <rendering_engine/renderer.hpp>
#include <rendering_engine/resources/asset_cache.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/light_component.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/components/particle_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        namespace math = core::math;

        constexpr uint32_t k_preview_size = 320;
        // The preview's stage stands far below the scene, apart from the material preview's.
        constexpr math::vec3 k_stage_position{-1000.0f, 0.0f, -100000.0f};
        constexpr float k_curve_height = 90.0f;
        constexpr float k_key_radius = 5.0f;
        // A one-shot effect the preview repeats starts again after it has been dead this long, in seconds.
        constexpr float k_repeat_pause = 0.5f;
        // Frames the rehearsal waits for the preview to show the rebuilt effect's particles.
        constexpr int k_rehearsal_timeout = 600;

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            field.fill('\0');
            value.copy(field.data(), N - 1);
        }

        const assets::particle_emitter& emitter_defaults()
        {
            static const assets::particle_emitter defaults{};
            return defaults;
        }

        float read_number(const particle_effect_document& document,
                          std::size_t emitter,
                          std::string_view path,
                          float fallback)
        {
            const json* value = document.emitter_value(emitter, path);
            return value != nullptr && value->is_number() ? value->get<float>() : fallback;
        }

        bool
        read_flag(const particle_effect_document& document, std::size_t emitter, std::string_view path, bool fallback)
        {
            const json* value = document.emitter_value(emitter, path);
            return value != nullptr && value->is_boolean() ? value->get<bool>() : fallback;
        }

        std::string read_text(const particle_effect_document& document,
                              std::size_t emitter,
                              std::string_view path,
                              std::string_view fallback)
        {
            const json* value = document.emitter_value(emitter, path);
            return value != nullptr && value->is_string() ? value->get<std::string>() : std::string{fallback};
        }

        math::vec3 read_vec3(const particle_effect_document& document,
                             std::size_t emitter,
                             std::string_view path,
                             math::vec3 fallback)
        {
            const json* value = document.emitter_value(emitter, path);
            if (value != nullptr && value->is_array() && value->size() == 3)
            {
                for (int i = 0; i < 3; ++i)
                {
                    const json& item = (*value)[static_cast<std::size_t>(i)];
                    fallback.data()[i] = item.is_number() ? item.get<float>() : fallback.data()[i];
                }
            }
            return fallback;
        }

        math::vec4 vec4_from(const json& value, math::vec4 fallback)
        {
            if (value.is_array() && value.size() == 4)
            {
                for (int i = 0; i < 4; ++i)
                {
                    const json& item = value[static_cast<std::size_t>(i)];
                    fallback.data()[i] = item.is_number() ? item.get<float>() : fallback.data()[i];
                }
            }
            return fallback;
        }

        assets::particle_range read_range(const particle_effect_document& document,
                                          std::size_t emitter,
                                          std::string_view path,
                                          assets::particle_range fallback)
        {
            const json* value = document.emitter_value(emitter, path);
            if (value == nullptr)
            {
                return fallback;
            }
            if (value->is_number())
            {
                return {value->get<float>(), value->get<float>()};
            }
            if (value->is_array() && value->size() == 2 && (*value)[0].is_number() && (*value)[1].is_number())
            {
                return {(*value)[0].get<float>(), (*value)[1].get<float>()};
            }
            return fallback;
        }

        // The start colours: the one colour twice, or the two to draw between.
        std::pair<math::vec4, math::vec4> read_color(const particle_effect_document& document, std::size_t emitter)
        {
            const json* value = document.emitter_value(emitter, "color");
            const math::vec4 white{1.0f};
            if (value == nullptr || !value->is_array())
            {
                return {white, white};
            }
            if (value->size() == 2 && (*value)[0].is_array())
            {
                return {vec4_from((*value)[0], white), vec4_from((*value)[1], white)};
            }
            const math::vec4 one = vec4_from(*value, white);
            return {one, one};
        }

        // -- Widgets writing straight into the selected emitter ------------------------------------------------

        void edit_number(particle_effect_document& document,
                         std::size_t emitter,
                         const char* label,
                         std::string_view path,
                         float fallback,
                         float speed,
                         float min,
                         float max)
        {
            float value = read_number(document, emitter, path, fallback);
            if (ImGui::DragFloat(label, &value, speed, min, max, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            {
                document.set_emitter_number(emitter, path, value);
            }
        }

        void edit_count(particle_effect_document& document,
                        std::size_t emitter,
                        const char* label,
                        std::string_view path,
                        uint32_t fallback,
                        int min,
                        int max)
        {
            int value = static_cast<int>(read_number(document, emitter, path, static_cast<float>(fallback)));
            if (ImGui::DragInt(label, &value, 1.0f, min, max, "%d", ImGuiSliderFlags_AlwaysClamp))
            {
                document.set_emitter_value(emitter, path, std::max(value, min));
            }
        }

        void edit_flag(particle_effect_document& document,
                       std::size_t emitter,
                       const char* label,
                       std::string_view path,
                       bool fallback)
        {
            bool value = read_flag(document, emitter, path, fallback);
            if (ImGui::Checkbox(label, &value))
            {
                document.set_emitter_value(emitter, path, value);
                document.settle();
            }
        }

        void edit_range(particle_effect_document& document,
                        std::size_t emitter,
                        const char* label,
                        std::string_view path,
                        assets::particle_range fallback,
                        float speed,
                        float min)
        {
            const assets::particle_range range = read_range(document, emitter, path, fallback);
            std::array<float, 2> values{range.min, range.max};
            if (ImGui::DragFloat2(label, values.data(), speed, min, 1.0e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            {
                // The maximum never falls below the minimum, which the engine refuses.
                values[1] = std::max(values[1], values[0]);
                document.set_emitter_range(emitter, path, {values[0], values[1]});
            }
        }

        void edit_vec3(particle_effect_document& document,
                       std::size_t emitter,
                       const char* label,
                       std::string_view path,
                       math::vec3 fallback,
                       float speed,
                       float min = -1.0e6f)
        {
            math::vec3 value = read_vec3(document, emitter, path, fallback);
            if (ImGui::DragFloat3(label, &value.x, speed, min, 1.0e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            {
                document.set_emitter_vec3(emitter, path, value);
            }
        }

        // A combo of the names @p name gives the enum's @p count values; writes the chosen name.
        template<typename Enum, typename Name>
        void edit_choice(particle_effect_document& document,
                         std::size_t emitter,
                         const char* label,
                         std::string_view path,
                         Enum fallback,
                         int count,
                         Name name)
        {
            const std::string current = read_text(document, emitter, path, name(fallback));
            if (ImGui::BeginCombo(label, current.c_str()))
            {
                for (int i = 0; i < count; ++i)
                {
                    const std::string_view option = name(static_cast<Enum>(i));
                    if (ImGui::Selectable(std::string{option}.c_str(), option == current))
                    {
                        document.set_emitter_value(emitter, path, std::string{option});
                        document.settle();
                    }
                }
                ImGui::EndCombo();
            }
        }

        void edit_text(particle_effect_document& document,
                       std::size_t emitter,
                       const char* label,
                       const char* hint,
                       std::string_view path)
        {
            std::array<char, 256> buffer{};
            fill(buffer, read_text(document, emitter, path, {}));
            if (ImGui::InputTextWithHint(label, hint, buffer.data(), buffer.size()))
            {
                const std::string text{buffer.data()};
                document.set_emitter_value(emitter, path, text.empty() ? json{} : json(text));
            }
        }

        ImU32 colour_u32(const math::vec4& colour)
        {
            return ImGui::ColorConvertFloat4ToU32(ImVec4{std::clamp(colour.x, 0.0f, 1.0f),
                                                         std::clamp(colour.y, 0.0f, 1.0f),
                                                         std::clamp(colour.z, 0.0f, 1.0f),
                                                         1.0f});
        }

        // The preview's stage: a ground, the effect's node, a light and a camera drawing into @p target. Each part
        // is placed in the stage's frame.
        runtime::node_handle make_stage(runtime::scene& scene,
                                        rendering_engine::asset_cache& cache,
                                        rendering_engine::material_library& materials,
                                        const std::shared_ptr<rendering_engine::render_texture>& target,
                                        runtime::node_handle& effect_node)
        {
            runtime::node& stage = scene.create_node("Particle preview stage");
            stage.transform.set_position(k_stage_position);

            if (std::shared_ptr<rendering_engine::material> ground = materials.create_shared_material("standard"))
            {
                runtime::node& floor = scene.create_node("Particle preview ground", &stage);
                floor.add_component(runtime::mesh_component{
                    std::move(ground), cache.get_or_create_mesh(assets::mesh_generators::plane{8.0f, 8.0f, 1, 1})});
            }

            runtime::node& effect = scene.create_node("Particle preview effect", &stage);
            effect.add_component(runtime::particle_component{});
            effect_node = effect.handle();

            runtime::node& camera = scene.create_node("Particle preview camera", &stage);
            auto lens = std::make_unique<rendering_engine::perspective_camera>(0.9f, 1.0f, 0.05f, 60.0f);
            lens->set_target(target);
            camera.add_component<runtime::camera_component>(runtime::camera_component{std::move(lens)});
            camera.transform.set_position(math::vec3{0.0f, -6.0f, 2.4f});
            camera.transform.look_at(math::vec3{0.0f, 0.0f, 1.2f});

            runtime::node& light = scene.create_node("Particle preview light", &stage);
            auto point = std::make_unique<rendering_engine::point_light>();
            point->range = 16.0f;
            point->intensity = 30.0f;
            light.add_component<runtime::light_component>(runtime::light_component{std::move(point)});
            light.transform.set_position(math::vec3{-2.0f, -3.0f, 4.0f});
            return stage.handle();
        }
    } // namespace

    void editor_layer::open_particle_effect(const std::string& path)
    {
        particle_effect_state& state = m_particle_effect;
        std::string error;
        if (state.document.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
        }
        else
        {
            state.message = error;
        }
        m_show.particle_effect = true;
        ImGui::SetWindowFocus("###Particle Effect");
    }

    void editor_layer::check_particle_effect()
    {
        particle_effect_state& state = m_particle_effect;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label =
            state.document.path().empty() ? std::string{"untitled.particles.json"} : state.document.path();
        state.parsed = state.document.parse(label, state.diagnostic);
        if (!state.parsed.has_value() || !state.apply_to_scene || state.document.path().empty() ||
            ImGui::IsAnyItemActive() || m_engine->scenes == nullptr)
        {
            return;
        }
        // The scenes' nodes that play the effect's file take the edit, so it is seen where it is used.
        const auto effect = std::make_shared<const assets::particle_effect>(*state.parsed);
        runtime::scene_manager& scenes = *m_engine->scenes;
        for (std::size_t i = 0; i < scenes.scene_count(); ++i)
        {
            runtime::scene& scene = scenes.scene_at(i);
            if (&scene == m_scene_view.scene)
            {
                continue;
            }
            scene.each<runtime::particle_component>(
                [&](runtime::node&, runtime::particle_component& particles)
                {
                    if (particles.effect_path() == state.document.path())
                    {
                        const bool playing = particles.is_playing();
                        particles.set_effect(effect, state.document.path(), m_engine->assets.get());
                        if (playing)
                        {
                            particles.play();
                        }
                    }
                });
        }
    }

    void editor_layer::release_particle_effect_preview()
    {
        particle_effect_state& state = m_particle_effect;
        if (runtime::node* stage = state.stage.get(); stage != nullptr && stage->scene() != nullptr)
        {
            stage->set_active(false);
            stage->scene()->destroy_node(*stage);
        }
        state.stage = {};
        state.effect_node = {};
        state.target.reset();
        state.previewed_revision = static_cast<std::size_t>(-1);
    }

    void editor_layer::update_particle_effect_preview()
    {
        particle_effect_state& state = m_particle_effect;
        const bool wanted = state.preview && (m_show.particle_effect || state.rehearsal_frame >= 0);
        if (!wanted)
        {
            if (state.stage.get() != nullptr)
            {
                release_particle_effect_preview();
            }
            return;
        }
        runtime::scene* scene = m_scene_view.scene;
        if (scene == nullptr || m_engine->renderer == nullptr || m_engine->assets == nullptr ||
            m_engine->gpu == nullptr)
        {
            return;
        }
        if (state.stage.get() == nullptr)
        {
            state.target =
                std::make_shared<rendering_engine::render_texture>(*m_engine->gpu, k_preview_size, k_preview_size);
            state.stage =
                make_stage(*scene, *m_engine->assets, m_engine->renderer->materials(), state.target, state.effect_node);
            state.previewed_revision = static_cast<std::size_t>(-1);
        }
        runtime::node* node = state.effect_node.get();
        auto* particles = node != nullptr ? node->get_component<runtime::particle_component>() : nullptr;
        if (particles == nullptr)
        {
            return;
        }
        // The effect as it parses, once no widget is held: a new effect starts its particles over, which a drag
        // would do every frame.
        const bool held = ImGui::IsAnyItemActive() && state.rehearsal_frame < 0;
        if (state.parsed.has_value() && state.previewed_revision != state.document.revision() && !held)
        {
            state.previewed_revision = state.document.revision();
            particles->set_effect(
                std::make_shared<const assets::particle_effect>(*state.parsed), {}, m_engine->assets.get());
            for (const auto& [name, value] : state.parameters)
            {
                if (!particles->set_parameter(name, value))
                {
                    particles->set_parameter(name, value.x);
                }
            }
            particles->play();
            state.dead_for = 0.0f;
        }
        // The engine moves effects on by game time, which stands still in edit mode; the preview runs on real
        // time, adding what the game's clock leaves out.
        const core::time& time = *m_engine->time;
        particles->advance(std::max(0.0, time.unscaled_delta_time() - time.delta_time()));
        if (state.repeat && particles->effect() != nullptr && !particles->is_alive())
        {
            state.dead_for += static_cast<float>(time.unscaled_delta_time());
            if (state.dead_for >= k_repeat_pause)
            {
                particles->play();
                state.dead_for = 0.0f;
            }
        }
    }

    void editor_layer::draw_particle_effect_window()
    {
        particle_effect_state& state = m_particle_effect;
        if (state.document.content().is_null())
        {
            state.document.reset();
            state.document.add_emitter("emitter");
            state.document.settle();
        }
        check_particle_effect();
        update_particle_effect_preview();
        if (!m_show.particle_effect)
        {
            return;
        }
        const std::string title =
            std::string{"Particle Effect"} + (state.document.is_dirty() ? " *" : "") + "###Particle Effect";
        ImGui::SetNextWindowSize(ImVec2{1180.0f, 620.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.particle_effect))
        {
            ImGui::End();
            return;
        }
        draw_particle_effect_toolbar();
        if (ImGui::BeginChild("particle_list", ImVec2{260.0f, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_particle_effect_list();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        const float preview_width = static_cast<float>(k_preview_size) + 24.0f;
        if (ImGui::BeginChild("particle_inspector", ImVec2{-preview_width, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_particle_emitter_inspector();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("particle_preview", ImVec2{0.0f, 0.0f}))
        {
            draw_particle_effect_preview();
        }
        ImGui::EndChild();
        // A drag, or a dragged number, is one undo step.
        if (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            state.document.settle();
            state.drag_curve = -1;
        }
        // Focused, the panel's own history takes Ctrl+Z, Ctrl+Y and Delete from the scene's.
        claim_edit_shortcuts();
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
        {
            const bool control = ImGui::GetIO().KeyCtrl;
            if (control && ImGui::IsKeyPressed(ImGuiKey_Z) && !ImGui::GetIO().KeyShift)
            {
                state.document.undo();
            }
            else if (control &&
                     (ImGui::IsKeyPressed(ImGuiKey_Y) || (ImGui::IsKeyPressed(ImGuiKey_Z) && ImGui::GetIO().KeyShift)))
            {
                state.document.redo();
            }
        }
        ImGui::End();
    }

    void editor_layer::draw_particle_effect_toolbar()
    {
        particle_effect_state& state = m_particle_effect;
        particle_effect_document& document = state.document;
        if (ImGui::Button("New"))
        {
            document.reset();
            document.add_emitter("emitter");
            document.settle();
            state.message = "new effect";
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint(
            "##particle_path", "particles/<name>.particles.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_particle_effect(state.path.data());
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(document.path().empty());
        if (ImGui::Button("Save"))
        {
            std::string error;
            state.message = document.save(error) ? "saved " + document.path() : error;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Save As"))
        {
            std::string error;
            state.message = document.save_as(state.path.data(), error) ? "saved " + document.path() : error;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!document.can_undo());
        if (ImGui::Button("Undo"))
        {
            document.undo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!document.can_redo());
        if (ImGui::Button("Redo"))
        {
            document.redo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Checkbox("Apply to the scene", &state.apply_to_scene);
        ImGui::SetItemTooltip("Plays each edit on the scenes' nodes whose particle component plays this file.");
        if (!state.message.empty())
        {
            ImGui::TextDisabled("%s", state.message.c_str());
        }
        if (!state.diagnostic.message.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.4f, 1.0f}, "%s", state.diagnostic.message.c_str());
        }
    }

    void editor_layer::draw_particle_effect_list()
    {
        particle_effect_state& state = m_particle_effect;
        particle_effect_document& document = state.document;

        ImGui::SeparatorText("Parameters");
        std::optional<std::size_t> remove;
        for (std::size_t i = 0; i < document.parameter_count(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            std::array<char, 64> name{};
            fill(name, document.parameter_name(i));
            ImGui::SetNextItemWidth(90.0f);
            if (ImGui::InputText("##name", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (!document.rename_parameter(i, name.data()))
                {
                    state.message = "a parameter's name is not empty and is its own";
                }
                document.settle();
            }
            ImGui::SameLine();
            math::vec4 value = document.parameter_value(i);
            ImGui::SetNextItemWidth(110.0f);
            bool changed = false;
            switch (document.parameter_kind(i))
            {
            case assets::particle_parameter_kind::number:
                changed = ImGui::DragFloat("##value", &value.x, 0.01f);
                break;
            case assets::particle_parameter_kind::vector:
                changed = ImGui::DragFloat3("##value", &value.x, 0.01f);
                break;
            case assets::particle_parameter_kind::color:
                changed = ImGui::ColorEdit4("##value", &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                break;
            }
            if (changed)
            {
                document.set_parameter_value(i, value);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                remove = i;
            }
            ImGui::PopID();
        }
        if (remove.has_value())
        {
            document.remove_parameter(*remove);
            document.settle();
        }
        static constexpr std::array<const char*, 3> k_kinds{"number", "vector", "colour"};
        ImGui::SetNextItemWidth(90.0f);
        ImGui::InputTextWithHint("##new_parameter", "name", state.new_parameter.data(), state.new_parameter.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80.0f);
        ImGui::Combo("##new_kind", &state.new_parameter_kind, k_kinds.data(), static_cast<int>(k_kinds.size()));
        ImGui::SameLine();
        if (ImGui::Button("Add##parameter"))
        {
            const auto kind = static_cast<assets::particle_parameter_kind>(state.new_parameter_kind);
            const math::vec4 initial =
                kind == assets::particle_parameter_kind::vector ? math::vec4{0.0f} : math::vec4{1.0f};
            if (document.add_parameter(state.new_parameter.data(), kind, initial))
            {
                state.new_parameter.fill('\0');
            }
            else
            {
                state.message = "a parameter needs a name of its own";
            }
            document.settle();
        }

        ImGui::SeparatorText("Emitters");
        const std::optional<std::size_t> selected = document.selected();
        for (std::size_t i = 0; i < document.emitter_count(); ++i)
        {
            const bool faulty = state.diagnostic.emitter == i;
            if (faulty)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{1.0f, 0.45f, 0.4f, 1.0f});
            }
            const std::string label = document.emitter_name(i) + "##emitter" + std::to_string(i);
            if (ImGui::Selectable(label.c_str(), selected == i))
            {
                document.select(i);
            }
            if (faulty)
            {
                ImGui::PopStyleColor();
            }
        }
        if (ImGui::Button("Add##emitter"))
        {
            if (!document.add_emitter("emitter").has_value())
            {
                state.message =
                    "an effect holds at most " + std::to_string(assets::max_particle_emitters) + " emitters";
            }
            document.settle();
        }
        ImGui::BeginDisabled(!selected.has_value());
        ImGui::SameLine();
        if (ImGui::Button("Duplicate"))
        {
            document.duplicate_emitter(*selected);
            document.settle();
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove"))
        {
            document.remove_emitter(*selected);
            document.settle();
        }
        ImGui::BeginDisabled(!selected.has_value() || *selected == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up))
        {
            document.move_emitter(*selected, *selected - 1);
            document.settle();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!selected.has_value() || *selected + 1 >= document.emitter_count());
        if (ImGui::ArrowButton("##down", ImGuiDir_Down))
        {
            document.move_emitter(*selected, *selected + 1);
            document.settle();
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }

    void editor_layer::draw_particle_emitter_inspector()
    {
        particle_effect_state& state = m_particle_effect;
        particle_effect_document& document = state.document;
        if (!document.selected().has_value())
        {
            ImGui::TextDisabled("Add an emitter, or select one.");
            return;
        }
        const std::size_t e = *document.selected();
        const assets::particle_emitter& defaults = emitter_defaults();
        ImGui::PushItemWidth(-150.0f);

        if (ImGui::CollapsingHeader("Emission", ImGuiTreeNodeFlags_DefaultOpen))
        {
            edit_text(document, e, "Name", "emitter", "name");
            edit_count(document,
                       e,
                       "Max particles",
                       "max_particles",
                       defaults.max_particles,
                       1,
                       static_cast<int>(assets::max_particles_per_emitter));
            edit_number(document, e, "Duration", "duration", defaults.duration, 0.01f, 0.001f, 1.0e6f);
            edit_flag(document, e, "Looping", "looping", defaults.looping);
            edit_number(document, e, "Start delay", "start_delay", defaults.start_delay, 0.01f, 0.0f, 1.0e6f);
            edit_number(document, e, "Rate", "rate", defaults.rate, 1.0f, 0.0f, 1.0e6f);
            const json* bursts = document.emitter_value(e, "bursts");
            const std::size_t burst_count = bursts != nullptr && bursts->is_array() ? bursts->size() : 0;
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < burst_count; ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                const std::string path = "bursts." + std::to_string(i);
                ImGui::Text("Burst %zu", i + 1);
                ImGui::SameLine();
                if (ImGui::SmallButton("Remove"))
                {
                    remove = i;
                }
                const assets::particle_burst fallback{};
                edit_number(document, e, "Time##burst", path + ".time", fallback.time, 0.01f, 0.0f, 1.0e6f);
                edit_count(document,
                           e,
                           "Count",
                           path + ".count",
                           fallback.count,
                           0,
                           static_cast<int>(assets::max_particles_per_emitter));
                edit_count(document, e, "Cycles", path + ".cycles", fallback.cycles, 1, 1000000);
                edit_number(document, e, "Interval", path + ".interval", fallback.interval, 0.01f, 0.0f, 1.0e6f);
                ImGui::PopID();
            }
            if (remove.has_value())
            {
                document.remove_emitter_item(e, "bursts", *remove);
                document.settle();
            }
            ImGui::BeginDisabled(burst_count >= assets::max_particle_bursts);
            if (ImGui::Button("Add burst"))
            {
                document.add_emitter_item(e, "bursts", json{{"time", 0.0}, {"count", 10}});
                document.settle();
            }
            ImGui::EndDisabled();
        }

        if (ImGui::CollapsingHeader("Shape", ImGuiTreeNodeFlags_DefaultOpen))
        {
            edit_choice(document, e, "Type", "shape.type", defaults.shape.type, 5, particle_shape_name);
            edit_number(document, e, "Radius", "shape.radius", defaults.shape.radius, 0.01f, 0.0f, 1.0e6f);
            edit_vec3(document, e, "Extents", "shape.extents", defaults.shape.extents, 0.01f, 0.0f);
            edit_flag(document, e, "On its surface", "shape.surface", defaults.shape.surface);
            edit_number(document, e, "Spread", "shape.spread", defaults.shape.spread, 0.5f, 0.0f, 180.0f);
            edit_flag(document, e, "Radial", "shape.radial", defaults.shape.radial);
        }

        if (ImGui::CollapsingHeader("Start values", ImGuiTreeNodeFlags_DefaultOpen))
        {
            edit_range(document, e, "Lifetime", "lifetime", defaults.lifetime, 0.01f, 0.001f);
            edit_range(document, e, "Speed", "speed", defaults.speed, 0.01f, -1.0e6f);
            edit_range(document, e, "Size", "size", defaults.size, 0.005f, 0.0f);
            edit_range(document, e, "Rotation", "rotation", defaults.rotation, 1.0f, -1.0e6f);
            edit_range(document, e, "Angular velocity", "angular_velocity", defaults.angular_velocity, 1.0f, -1.0e6f);
            auto [min, max] = read_color(document, e);
            const ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR;
            bool changed = ImGui::ColorEdit4("Colour", &min.x, flags);
            changed = ImGui::ColorEdit4("Colour (to)", &max.x, flags) || changed;
            ImGui::SetItemTooltip("A particle draws its start colour between the two; RGB past 1 glows.");
            if (changed)
            {
                document.set_emitter_color(e, min, max);
            }
        }

        if (ImGui::CollapsingHeader("Over life", ImGuiTreeNodeFlags_DefaultOpen))
        {
            for (const particle_curve curve : {particle_curve::color, particle_curve::size})
            {
                ImGui::PushID(static_cast<int>(curve));
                const bool colour = curve == particle_curve::color;
                ImGui::TextUnformatted(colour ? "Colour over life" : "Size over life");
                const std::size_t count = document.curve_key_count(e, curve);
                float top = 1.0f;
                for (std::size_t k = 0; k < count; ++k)
                {
                    const math::vec4 value = document.curve_key_value(e, curve, k);
                    top = std::max(top, colour ? value.w : value.x);
                }
                top *= 1.25f;

                // The canvas: the curve's keys over the particle's life, left to right; a key is dragged, a
                // double-click adds one, a right click removes one.
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                const float width = std::max(ImGui::GetContentRegionAvail().x - 150.0f, 120.0f);
                ImGui::InvisibleButton("curve", ImVec2{width, k_curve_height});
                ImDrawList* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled(
                    origin, ImVec2{origin.x + width, origin.y + k_curve_height}, IM_COL32(30, 30, 34, 255));
                const auto point_of = [&](float time, float value)
                { return ImVec2{origin.x + time * width, origin.y + k_curve_height * (1.0f - value / top)}; };
                for (std::size_t k = 0; k + 1 < count; ++k)
                {
                    const float t0 = document.curve_key_time(e, curve, k);
                    const float t1 = document.curve_key_time(e, curve, k + 1);
                    const math::vec4 v0 = document.curve_key_value(e, curve, k);
                    const math::vec4 v1 = document.curve_key_value(e, curve, k + 1);
                    if (colour)
                    {
                        draw->AddRectFilledMultiColor(ImVec2{origin.x + t0 * width, origin.y + k_curve_height - 10.0f},
                                                      ImVec2{origin.x + t1 * width, origin.y + k_curve_height},
                                                      colour_u32(v0),
                                                      colour_u32(v1),
                                                      colour_u32(v1),
                                                      colour_u32(v0));
                    }
                    draw->AddLine(point_of(t0, colour ? v0.w : v0.x),
                                  point_of(t1, colour ? v1.w : v1.x),
                                  IM_COL32(220, 220, 220, 255),
                                  2.0f);
                }
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                std::optional<std::size_t> hovered;
                for (std::size_t k = 0; k < count; ++k)
                {
                    const math::vec4 value = document.curve_key_value(e, curve, k);
                    const ImVec2 at = point_of(document.curve_key_time(e, curve, k), colour ? value.w : value.x);
                    const float dx = mouse.x - at.x;
                    const float dy = mouse.y - at.y;
                    if (dx * dx + dy * dy <= (k_key_radius + 3.0f) * (k_key_radius + 3.0f))
                    {
                        hovered = k;
                    }
                    draw->AddCircleFilled(at, k_key_radius, colour ? colour_u32(value) : IM_COL32(120, 190, 240, 255));
                    draw->AddCircle(at, k_key_radius, IM_COL32(255, 255, 255, 200));
                }
                const float time_at = std::clamp((mouse.x - origin.x) / width, 0.0f, 1.0f);
                const float value_at = std::max(0.0f, (1.0f - (mouse.y - origin.y) / k_curve_height) * top);
                if (ImGui::IsItemActivated() && hovered.has_value())
                {
                    state.drag_curve = static_cast<int>(curve);
                    state.drag_key = *hovered;
                }
                if (ImGui::IsItemActive() && state.drag_curve == static_cast<int>(curve) && state.drag_key < count)
                {
                    math::vec4 value = document.curve_key_value(e, curve, state.drag_key);
                    (colour ? value.w : value.x) = colour ? std::min(value_at, 1.0f) : value_at;
                    const std::optional<std::size_t> moved =
                        document.set_curve_key(e, curve, state.drag_key, time_at, value);
                    state.drag_key = moved.value_or(state.drag_key);
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                    !hovered.has_value())
                {
                    math::vec4 value{1.0f};
                    if (state.parsed.has_value() && e < state.parsed->emitters.size())
                    {
                        const assets::particle_emitter& parsed = state.parsed->emitters[e];
                        value =
                            colour
                                ? assets::sample_particle_curve(parsed.color_over_life, time_at)
                                : math::vec4{
                                      assets::sample_particle_curve(parsed.size_over_life, time_at), 0.0f, 0.0f, 0.0f};
                    }
                    document.add_curve_key(e, curve, time_at, value);
                    document.settle();
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && hovered.has_value())
                {
                    document.remove_curve_key(e, curve, *hovered);
                    document.settle();
                }

                // The keys as numbers: time and value.
                std::optional<std::size_t> remove;
                for (std::size_t k = 0; k < document.curve_key_count(e, curve); ++k)
                {
                    ImGui::PushID(static_cast<int>(k));
                    float time = document.curve_key_time(e, curve, k);
                    math::vec4 value = document.curve_key_value(e, curve, k);
                    ImGui::SetNextItemWidth(70.0f);
                    bool changed = ImGui::DragFloat("##time", &time, 0.005f, 0.0f, 1.0f, "%.3f");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(220.0f);
                    changed = (colour ? ImGui::ColorEdit4(
                                            "##value", &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)
                                      : ImGui::DragFloat("##value", &value.x, 0.01f, 0.0f, 1.0e6f, "%.3f")) ||
                              changed;
                    if (changed)
                    {
                        document.set_curve_key(e, curve, k, time, value);
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("x"))
                    {
                        remove = k;
                    }
                    ImGui::PopID();
                }
                if (remove.has_value())
                {
                    document.remove_curve_key(e, curve, *remove);
                    document.settle();
                }
                ImGui::BeginDisabled(document.curve_key_count(e, curve) >= assets::max_particle_curve_keys);
                if (ImGui::SmallButton("Add key"))
                {
                    const std::size_t keys = document.curve_key_count(e, curve);
                    const float time = keys == 0 ? 0.0f : 1.0f;
                    document.add_curve_key(e, curve, time, math::vec4{1.0f});
                    document.settle();
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
        }

        if (ImGui::CollapsingHeader("Forces"))
        {
            edit_vec3(document, e, "Gravity", "forces.gravity", defaults.gravity, 0.05f);
            edit_number(document, e, "Drag", "forces.drag", defaults.drag, 0.01f, 0.0f, 1000.0f);
            edit_number(document,
                        e,
                        "Noise strength",
                        "forces.noise.strength",
                        defaults.noise.strength,
                        0.05f,
                        -1.0e6f,
                        1.0e6f);
            edit_number(document,
                        e,
                        "Noise frequency",
                        "forces.noise.frequency",
                        defaults.noise.frequency,
                        0.01f,
                        0.0f,
                        1000.0f);
            edit_number(
                document, e, "Noise scroll", "forces.noise.scroll", defaults.noise.scroll, 0.01f, -1.0e6f, 1.0e6f);
            const json* attractors = document.emitter_value(e, "forces.attractors");
            const std::size_t count = attractors != nullptr && attractors->is_array() ? attractors->size() : 0;
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < count; ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                const std::string path = "forces.attractors." + std::to_string(i);
                const assets::particle_attractor fallback{};
                ImGui::Text("Attractor %zu", i + 1);
                ImGui::SameLine();
                if (ImGui::SmallButton("Remove"))
                {
                    remove = i;
                }
                edit_vec3(document, e, "Position", path + ".position", fallback.position, 0.05f);
                edit_number(document, e, "Strength", path + ".strength", fallback.strength, 0.05f, -1.0e6f, 1.0e6f);
                edit_number(document, e, "Reach", path + ".radius", fallback.radius, 0.05f, 0.0f, 1.0e6f);
                ImGui::PopID();
            }
            if (remove.has_value())
            {
                document.remove_emitter_item(e, "forces.attractors", *remove);
                document.settle();
            }
            ImGui::BeginDisabled(count >= assets::max_particle_attractors);
            if (ImGui::Button("Add attractor"))
            {
                document.add_emitter_item(e, "forces.attractors", json{{"strength", 1.0}});
                document.settle();
            }
            ImGui::EndDisabled();
        }

        if (ImGui::CollapsingHeader("Collision and space"))
        {
            edit_flag(document, e, "Collide with the scene", "collision.enabled", defaults.collision.enabled);
            edit_number(document, e, "Bounce", "collision.bounce", defaults.collision.bounce, 0.01f, 0.0f, 1.0f);
            edit_number(document, e, "Friction", "collision.friction", defaults.collision.friction, 0.01f, 0.0f, 1.0f);
            edit_number(document,
                        e,
                        "Radius scale",
                        "collision.radius_scale",
                        defaults.collision.radius_scale,
                        0.01f,
                        0.0f,
                        100.0f);
            edit_choice(document,
                        e,
                        "Collide with",
                        "collision.mode",
                        defaults.collision.mode,
                        2,
                        particle_collision_mode_name);
            edit_choice(document, e, "Space", "space", defaults.space, 2, particle_space_name);
        }

        if (ImGui::CollapsingHeader("Rendering", ImGuiTreeNodeFlags_DefaultOpen))
        {
            edit_choice(document, e, "Mode", "render.mode", defaults.render.mode, 4, particle_render_mode_name);
            edit_text(document, e, "Texture", "a soft dot", "render.texture");
            edit_text(document, e, "Mesh", "for the mesh mode", "render.mesh");
            edit_choice(document, e, "Blend", "render.blend", defaults.render.blend, 3, particle_blend_name);
            edit_flag(document, e, "Lit", "render.lit", defaults.render.lit);
            edit_number(document, e, "Softness", "render.softness", defaults.render.softness, 0.01f, 0.0f, 1000.0f);
            edit_flag(document, e, "Sort back to front", "render.sort", defaults.render.sort);
            edit_number(document, e, "Stretch", "render.stretch", defaults.render.stretch, 0.005f, 0.0f, 100.0f);
            edit_count(
                document, e, "Flipbook columns", "render.flipbook.columns", defaults.render.flipbook.columns, 1, 64);
            edit_count(document, e, "Flipbook rows", "render.flipbook.rows", defaults.render.flipbook.rows, 1, 64);
            edit_number(
                document, e, "Flipbook fps", "render.flipbook.fps", defaults.render.flipbook.fps, 0.5f, 0.0f, 1000.0f);
            edit_flag(
                document, e, "Flipbook over life", "render.flipbook.over_life", defaults.render.flipbook.over_life);
            edit_flag(document,
                      e,
                      "Flipbook random start",
                      "render.flipbook.random_start",
                      defaults.render.flipbook.random_start);
        }

        if (ImGui::CollapsingHeader("Bindings"))
        {
            for (uint32_t p = 0; p < assets::particle_property_count; ++p)
            {
                const auto property = static_cast<assets::particle_property>(p);
                const std::string name{assets::particle_property_name(property)};
                const std::string bound = document.binding(e, property);
                if (ImGui::BeginCombo(name.c_str(), bound.empty() ? "(none)" : bound.c_str()))
                {
                    if (ImGui::Selectable("(none)", bound.empty()))
                    {
                        document.set_binding(e, property, {});
                        document.settle();
                    }
                    for (std::size_t i = 0; i < document.parameter_count(); ++i)
                    {
                        if (document.parameter_kind(i) != assets::particle_property_kind(property))
                        {
                            continue;
                        }
                        const std::string parameter = document.parameter_name(i);
                        if (ImGui::Selectable(parameter.c_str(), parameter == bound))
                        {
                            document.set_binding(e, property, parameter);
                            document.settle();
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            edit_count(document, e, "Seed", "seed", defaults.seed, 0, 1 << 30);
        }
        ImGui::PopItemWidth();
    }

    void editor_layer::draw_particle_effect_preview()
    {
        particle_effect_state& state = m_particle_effect;
        ImGui::Checkbox("Preview", &state.preview);
        ImGui::SameLine();
        ImGui::Checkbox("Repeat", &state.repeat);
        ImGui::SetItemTooltip("Plays the effect again once every particle has died.");
        runtime::node* node = state.effect_node.get();
        auto* particles = node != nullptr ? node->get_component<runtime::particle_component>() : nullptr;
        if (!state.preview || state.target == nullptr || particles == nullptr)
        {
            ImGui::TextDisabled("The preview is off.");
            return;
        }
        const rendering_engine::gpu::overlay_texture shown = show_texture(state.target->texture());
        const float side = static_cast<float>(k_preview_size);
        if (shown.id != 0)
        {
            ImGui::Image(static_cast<ImTextureID>(shown.id), ImVec2{side, side});
        }
        if (ImGui::Button("Play"))
        {
            particles->play();
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop"))
        {
            particles->stop();
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear"))
        {
            particles->clear();
        }
        ImGui::SameLine();
        ImGui::TextDisabled(particles->is_alive() ? "alive" : "done");
        const rendering_engine::particle_stats& stats = m_engine->renderer->get_particle_stats();
        ImGui::Text("Live particles: %u (all effects)", stats.alive);
        ImGui::Text("Reserved: %u of %u", stats.reserved, stats.budget);
        if (!state.parsed.has_value())
        {
            ImGui::TextDisabled("The preview plays the effect as it last read.");
        }

        // The parameters, set on the preview alone: the file keeps their defaults.
        particle_effect_document& document = state.document;
        if (document.parameter_count() > 0)
        {
            ImGui::SeparatorText("Parameters (preview)");
        }
        for (std::size_t i = 0; i < document.parameter_count(); ++i)
        {
            const std::string name = document.parameter_name(i);
            const auto found = state.parameters.find(name);
            math::vec4 value = found != state.parameters.end() ? found->second : document.parameter_value(i);
            bool changed = false;
            switch (document.parameter_kind(i))
            {
            case assets::particle_parameter_kind::number:
                changed = ImGui::DragFloat(name.c_str(), &value.x, 0.01f);
                if (changed)
                {
                    particles->set_parameter(name, value.x);
                }
                break;
            case assets::particle_parameter_kind::vector:
                changed = ImGui::DragFloat3(name.c_str(), &value.x, 0.01f);
                break;
            case assets::particle_parameter_kind::color:
                changed =
                    ImGui::ColorEdit4(name.c_str(), &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                break;
            }
            if (changed)
            {
                if (document.parameter_kind(i) != assets::particle_parameter_kind::number)
                {
                    particles->set_parameter(name, value);
                }
                state.parameters[name] = value;
            }
        }
        if (!state.parameters.empty() && ImGui::Button("Reset parameters"))
        {
            state.parameters.clear();
            particles->reset_parameters();
        }
    }

    void editor_layer::rehearse_particle_effect()
    {
        particle_effect_state& state = m_particle_effect;
        if (state.rehearsal_frame < 0 || state.rehearsal_finished)
        {
            return;
        }
        if (++state.rehearsal_frame < 20)
        {
            return;
        }
        const std::optional<std::string> directory =
            core::os::environment_variable("ALPHAENGINE_EDITOR_PARTICLE_REHEARSAL");
        if (!directory.has_value() || directory->empty())
        {
            state.rehearsal_finished = true;
            return;
        }
        const auto fail = [&state](const std::string& why)
        {
            LOG_ERR("editor: particle rehearsal: %s", why.c_str());
            state.rehearsal_finished = true;
        };
        enum step : int
        {
            find = 0,
            rebuild,
            watch,
        };
        switch (state.rehearsal_step)
        {
        case find:
            for (const assets::asset_record& record : m_context->asset_database().records())
            {
                if (record.importer == "particle_effect" && record.path.find(':') == std::string::npos)
                {
                    state.rehearsal_files.push_back(record.path);
                }
            }
            if (state.rehearsal_files.empty())
            {
                fail("the content holds no particle effect");
                return;
            }
            LOG_INF("editor: particle rehearsal: %zu particle effects to rebuild", state.rehearsal_files.size());
            m_show.particle_effect = true;
            state.rehearsal_step = rebuild;
            return;
        case rebuild:
        {
            if (state.rehearsal_file >= state.rehearsal_files.size())
            {
                LOG_INF("editor: particle rehearsal: every effect was rebuilt from an empty one and matches");
                state.rehearsal_finished = true;
                return;
            }
            const std::string& source = state.rehearsal_files[state.rehearsal_file];
            // The effect the content holds, read as the engine reads it, which the rebuilt one must equal.
            particle_effect_document original;
            std::string error;
            if (!original.open(source, error))
            {
                fail(error);
                return;
            }
            particle_effect_diagnostic diagnostic;
            const std::optional<assets::particle_effect> target = original.parse(source, diagnostic);
            if (!target.has_value())
            {
                fail(source + ": " + diagnostic.message);
                return;
            }
            rebuild_particle_effect(state.document, *target);
            const std::string name = std::filesystem::path{source}.filename().string();
            const std::string output = core::os::path_to_utf8(core::os::utf8_path(*directory) / name);
            if (!state.document.save_as(output, error))
            {
                fail(error);
                return;
            }
            particle_effect_document saved;
            if (!saved.open(output, error))
            {
                fail(error);
                return;
            }
            const std::optional<assets::particle_effect> reread = saved.parse(output, diagnostic);
            if (!reread.has_value() || *reread != *target)
            {
                fail(source + ": the effect rebuilt in the panel and saved does not read back as the content's" +
                     (reread.has_value() ? std::string{} : ": " + diagnostic.message));
                return;
            }
            LOG_INF("editor: particle rehearsal: rebuilt %s from an empty effect (%zu emitters, %zu parameters) "
                    "and saved it to %s, which reads back as the content's",
                    source.c_str(),
                    target->emitters.size(),
                    target->parameters.size(),
                    output.c_str());
            state.rehearsal_waited = 0;
            state.rehearsal_step = watch;
            return;
        }
        case watch:
        {
            // The preview plays the rebuilt effect: its node holds it and it is alive.
            runtime::node* node = state.effect_node.get();
            const auto* particles = node != nullptr ? node->get_component<runtime::particle_component>() : nullptr;
            const bool playing = particles != nullptr && particles->effect() != nullptr && state.parsed.has_value() &&
                                 *particles->effect() == *state.parsed &&
                                 state.previewed_revision == state.document.revision() && particles->is_alive();
            if (playing && ++state.rehearsal_waited >= 30)
            {
                LOG_INF("editor: particle rehearsal: the preview plays %s; %u particles live",
                        state.rehearsal_files[state.rehearsal_file].c_str(),
                        m_engine->renderer->get_particle_stats().alive);
                ++state.rehearsal_file;
                state.rehearsal_step = rebuild;
                return;
            }
            if (!playing && ++state.rehearsal_waited > k_rehearsal_timeout)
            {
                fail("the preview never played " + state.rehearsal_files[state.rehearsal_file]);
            }
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif
