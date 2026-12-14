// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_designer_panel.cpp
 * @brief The UI Designer panel: a UI document's widget tree, a canvas that
 *        previews it on screens side by side (sizes, scales and safe areas,
 *        its text in a chosen locale), where a widget is selected by a
 *        click and moved by a drag, an inspector for the selected widget's
 *        rect, look and layout, and the document's styles.
 *
 * The canvas draws the document as the runtime places it
 * (@c rendering_engine::ui::place_document): panels as filled rects,
 * labels' text in the editor's font scaled to their size, each clipped as
 * the runtime clips it. Every edit goes through the designer's
 * @c editor::ui_designer, whose history undoes it; a drag or a dragged
 * number is one step, settled once no widget is held.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <core/log.hpp>
#include <core/os/os.hpp>

#include <assets/asset_database.hpp>

#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/layout_rect.hpp>
#include <rendering_engine/ui/stylesheet.hpp>
#include <runtime/components/ui_document_component.hpp>
#include <runtime/reflection.hpp>
#include <runtime/tool.hpp>
#include <runtime/ui_binding.hpp>
#include <runtime/ui_reload.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;
        namespace math = core::math;

        // The most previews the canvas shows side by side.
        constexpr std::size_t k_max_previews = 4;

        struct named_point
        {
            const char* name;
            math::vec2 point;
        };

        const std::array<named_point, 9> named_points = {{
            {"top_left", ui::anchor::top_left},
            {"top", ui::anchor::top},
            {"top_right", ui::anchor::top_right},
            {"left", ui::anchor::left},
            {"center", ui::anchor::center},
            {"right", ui::anchor::right},
            {"bottom_left", ui::anchor::bottom_left},
            {"bottom", ui::anchor::bottom},
            {"bottom_right", ui::anchor::bottom_right},
        }};

        ImU32 to_imgui(const assets::color& value)
        {
            return IM_COL32(value.r, value.g, value.b, value.a);
        }

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            std::snprintf(field.data(), field.size(), "%s", value.c_str());
        }

        // A drop-down of the named points that writes @p point; false when nothing was picked.
        bool point_presets(const char* id, math::vec2& point)
        {
            const char* current = "custom";
            for (const named_point& entry : named_points)
            {
                if (entry.point == point)
                {
                    current = entry.name;
                }
            }
            bool picked = false;
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::BeginCombo(id, current))
            {
                for (const named_point& entry : named_points)
                {
                    if (ImGui::Selectable(entry.name, entry.point == point))
                    {
                        point = entry.point;
                        picked = true;
                    }
                }
                ImGui::EndCombo();
            }
            return picked;
        }

        // A declaration of the widget's own, as a choice or typed, set on Enter; a value the engine's reader refuses
        // goes to @p message.
        void draw_declaration_field(ui::widget& edited, const layout_property& property, std::string& message)
        {
            std::string error;
            const std::string name{property.property};
            ImGui::PushID(name.c_str());
            const std::optional<std::string> current = inline_value(edited, property.property);
            if (!property.choices.empty())
            {
                if (ImGui::BeginCombo(name.c_str(), current.value_or("(unset)").c_str()))
                {
                    if (ImGui::Selectable("(unset)", !current.has_value()))
                    {
                        clear_inline_value(edited, property.property);
                    }
                    for (const std::string_view choice : property.choices)
                    {
                        if (ImGui::Selectable(std::string{choice}.c_str(),
                                              current == std::optional<std::string>{choice}) &&
                            !set_inline_value(edited, property.property, choice, error))
                        {
                            message = error;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            else
            {
                std::array<char, 128> typed{};
                fill(typed, current.value_or(""));
                if (ImGui::InputTextWithHint(
                        name.c_str(), "(unset)", typed.data(), typed.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    if (typed[0] == '\0')
                    {
                        clear_inline_value(edited, property.property);
                    }
                    else if (!set_inline_value(edited, property.property, typed.data(), error))
                    {
                        message = error;
                    }
                }
            }
            ImGui::PopID();
        }

        // The shape @p shape names, drawn into the upright box @p box_min to @p box_max (screen points), filled with
        // @p fill and stroked with @p stroke @p thickness points wide; nothing for no shape. A polygon is filled as a
        // convex one, which a concave polygon only approximates.
        void draw_shape(ImDrawList* draw,
                        const ui::style_shape& shape,
                        const ImVec2& box_min,
                        const ImVec2& box_max,
                        ImU32 fill,
                        ImU32 stroke,
                        float thickness)
        {
            using shape_kind = ui::style_shape::shape_kind;
            const ImVec2 centre{(box_min.x + box_max.x) * 0.5f, (box_min.y + box_max.y) * 0.5f};
            const ImVec2 radius{(box_max.x - box_min.x) * 0.5f, (box_max.y - box_min.y) * 0.5f};
            const auto at = [&](const math::vec2& fraction) {
                return ImVec2{box_min.x + fraction.x * (box_max.x - box_min.x),
                              box_min.y + fraction.y * (box_max.y - box_min.y)};
            };
            switch (shape.kind)
            {
            case shape_kind::none:
            case shape_kind::rect:
                draw->AddRectFilled(box_min, box_max, fill);
                if (thickness > 0.0f)
                {
                    draw->AddRect(box_min, box_max, stroke, 0.0f, 0, thickness);
                }
                break;
            case shape_kind::ellipse:
                draw->AddEllipseFilled(centre, radius, fill);
                if (thickness > 0.0f)
                {
                    draw->AddEllipse(centre, radius, stroke, 0.0f, 0, thickness);
                }
                break;
            case shape_kind::arc:
            {
                // Clockwise from up, as far as the value takes the sweep; drawn as its stroke, a ring's track.
                constexpr int k_segments = 48;
                const float sweep = shape.arc_sweep * std::clamp(shape.value, 0.0f, 1.0f);
                std::vector<ImVec2> points;
                points.reserve(k_segments + 1);
                for (int step = 0; step <= k_segments; ++step)
                {
                    const float angle = shape.arc_start + sweep * static_cast<float>(step) / k_segments;
                    points.push_back(
                        ImVec2{centre.x + std::sin(angle) * radius.x, centre.y - std::cos(angle) * radius.y});
                }
                draw->AddPolyline(points.data(),
                                  static_cast<int>(points.size()),
                                  thickness > 0.0f ? stroke : fill,
                                  0,
                                  std::max(thickness, 2.0f));
                break;
            }
            case shape_kind::line:
            case shape_kind::polygon:
            {
                std::vector<ImVec2> points;
                points.reserve(shape.points.size());
                for (const math::vec2& point : shape.points)
                {
                    points.push_back(at(point));
                }
                if (points.size() < 2)
                {
                    break;
                }
                const bool closed = shape.kind == shape_kind::polygon;
                if (closed)
                {
                    draw->AddConvexPolyFilled(points.data(), static_cast<int>(points.size()), fill);
                }
                if (thickness > 0.0f || !closed)
                {
                    draw->AddPolyline(points.data(),
                                      static_cast<int>(points.size()),
                                      thickness > 0.0f ? stroke : fill,
                                      closed ? ImDrawFlags_Closed : 0,
                                      std::max(thickness, 1.0f));
                }
                break;
            }
            }
        }

        // The corners of @p rect resolved against @p drawable and turned about its pivot, in UI pixels.
        std::array<math::vec2, 4> corners(const ui::layout_rect& rect, const ui::rect& drawable)
        {
            const ui::rect upright = rect.resolve(drawable);
            const math::vec2 pivot = rect.resolved_pivot(drawable);
            const float c = std::cos(rect.rotation);
            const float s = std::sin(rect.rotation);
            const std::array<math::vec2, 4> points = {
                upright.min,
                math::vec2{upright.max.x, upright.min.y},
                upright.max,
                math::vec2{upright.min.x, upright.max.y},
            };
            std::array<math::vec2, 4> turned{};
            for (std::size_t index = 0; index < points.size(); ++index)
            {
                const math::vec2 relative = points[index] - pivot;
                turned[index] = pivot + math::vec2{c * relative.x - s * relative.y, s * relative.x + c * relative.y};
            }
            return turned;
        }
    } // namespace

    void editor_layer::open_ui_document(const std::string& path)
    {
        ui_designer_state& state = m_ui_designer;
        std::string error;
        if (state.design.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
            state.fields_valid = false;
        }
        else
        {
            state.message = error;
        }
        m_show.ui_designer = true;
        ImGui::SetWindowFocus("###UI Designer");
    }

    void editor_layer::draw_ui_designer_window()
    {
        if (!m_show.ui_designer)
        {
            return;
        }
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 640.0f}, ImGuiCond_FirstUseEver);
        const std::string title = std::string{"UI Designer"} + (design.is_dirty() ? " *" : "") + "###UI Designer";
        if (!ImGui::Begin(title.c_str(), &m_show.ui_designer, ImGuiWindowFlags_MenuBar))
        {
            ImGui::End();
            return;
        }

        if (ImGui::BeginMenuBar())
        {
            if (ImGui::BeginMenu("File"))
            {
                if (ImGui::MenuItem("New"))
                {
                    design.reset();
                    state.path = {};
                    state.fields_valid = false;
                    state.message = "new document";
                }
                if (ImGui::MenuItem("Save", nullptr, false, !design.path().empty()))
                {
                    std::string error;
                    state.message = design.save(error) ? saved_ui_document() : error;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Edit"))
            {
                if (ImGui::MenuItem("Undo", nullptr, false, design.can_undo()))
                {
                    design.undo();
                    state.fields_valid = false;
                }
                if (ImGui::MenuItem("Redo", nullptr, false, design.can_redo()))
                {
                    design.redo();
                    state.fields_valid = false;
                }
                ImGui::Separator();
                if (ImGui::BeginMenu("Add"))
                {
                    for (const ui::widget_kind kind : widget_palette())
                    {
                        if (ImGui::MenuItem(std::string{ui::kind_name(kind)}.c_str()))
                        {
                            design.add_widget(kind);
                        }
                    }
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem("Duplicate", nullptr, false, design.selected() != nullptr))
                {
                    design.duplicate_selected();
                }
                if (ImGui::MenuItem("Delete", nullptr, false, design.selected() != nullptr))
                {
                    design.remove_selected();
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View"))
            {
                if (ImGui::BeginMenu("Preview on"))
                {
                    for (const ui_preview& preset : preview_presets())
                    {
                        if (ImGui::MenuItem(preset.name.c_str(),
                                            nullptr,
                                            state.previews.size() == 1 && state.previews[0] == preset))
                        {
                            state.previews = {preset};
                        }
                    }
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Add preview", state.previews.size() < k_max_previews))
                {
                    for (const ui_preview& preset : preview_presets())
                    {
                        if (ImGui::MenuItem(preset.name.c_str()))
                        {
                            state.previews.push_back(preset);
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                ImGui::MenuItem("Outline groups and labels", nullptr, &state.show_boxes);
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        // The file: a VFS path (relative to the content root) or an absolute one.
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##path", "ui/hud.ui.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_ui_document(state.path.data());
        }
        ImGui::SameLine();
        if (ImGui::Button("Save As"))
        {
            std::string error;
            state.message = design.save_as(state.path.data(), error) ? saved_ui_document() : error;
        }
        ImGui::SameLine();
        if (ImGui::Button("Previews"))
        {
            ImGui::OpenPopup("ui_designer_previews");
        }
        if (ImGui::BeginPopup("ui_designer_previews"))
        {
            draw_ui_designer_previews();
            ImGui::EndPopup();
        }
        if (!state.message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", state.message.c_str());
        }

        // Focused, the panel's own history takes Ctrl+Z, Ctrl+Y and Delete from the scene's.
        claim_edit_shortcuts();
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
        {
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
            {
                ImGui::GetIO().KeyShift ? design.redo() : design.undo();
                state.fields_valid = false;
            }
            else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
            {
                design.redo();
                state.fields_valid = false;
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            {
                // The timeline's selected key, when the timeline has the focus; else the selected widget.
                const ui::ui_animation* shown = find_animation(design.doc(), state.animation);
                if (shown != nullptr && state.timeline_focused && state.selected_track.has_value())
                {
                    // A selection the document no longer holds removes nothing, and leaves no step.
                    if (*state.selected_track < shown->tracks.size() &&
                        state.selected_key < shown->tracks[*state.selected_track].keys.size())
                    {
                        remove_key(*find_animation(design.modify(), state.animation),
                                   *state.selected_track,
                                   state.selected_key);
                        design.settle();
                    }
                    state.selected_track.reset();
                }
                else
                {
                    design.remove_selected();
                }
            }
        }

        // The hierarchy, canvas and inspector above the animation timeline.
        constexpr float k_timeline_height = 230.0f;
        ImGui::BeginChild("designer", ImVec2{0.0f, -k_timeline_height});
        if (ImGui::BeginTable("ui_designer", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("hierarchy", ImGuiTableColumnFlags_WidthFixed, 220.0f);
            ImGui::TableSetupColumn("canvas", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("inspector", ImGuiTableColumnFlags_WidthFixed, 320.0f);
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            if (ImGui::BeginChild("hierarchy"))
            {
                if (ImGui::Button("+ Panel"))
                {
                    design.add_widget(ui::widget_kind::panel);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ Label"))
                {
                    design.add_widget(ui::widget_kind::label);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ Group"))
                {
                    design.add_widget(ui::widget_kind::group);
                }
                ImGui::Separator();
                widget_path path;
                draw_ui_designer_hierarchy(design.doc().widgets, path);
                // Dropped on the empty space below the tree: to the end of the top level.
                ImGui::Dummy(
                    ImVec2{ImGui::GetContentRegionAvail().x, std::max(ImGui::GetContentRegionAvail().y, 24.0f)});
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ui_widget"))
                    {
                        const auto* data = static_cast<const std::size_t*>(payload->Data);
                        const widget_path from(data, data + payload->DataSize / sizeof(std::size_t));
                        design.move_widget(from, {}, design.doc().widgets.size());
                    }
                    ImGui::EndDragDropTarget();
                }
                if (ImGui::IsItemClicked())
                {
                    design.select({});
                }
            }
            ImGui::EndChild();

            ImGui::TableSetColumnIndex(1);
            draw_ui_designer_canvas();

            ImGui::TableSetColumnIndex(2);
            if (ImGui::BeginChild("inspector"))
            {
                draw_ui_designer_inspector();
                ImGui::Separator();
                draw_ui_designer_computed_style();
                draw_ui_designer_styles();
                draw_ui_designer_stylesheets();
            }
            ImGui::EndChild();
            ImGui::EndTable();
        }
        ImGui::EndChild();
        if (ImGui::BeginChild("animations"))
        {
            draw_ui_designer_animations();
        }
        ImGui::EndChild();
        ImGui::End();

        // A change held across frames (a drag, a dragged number) is one undo step, ended once nothing is held.
        if (!ImGui::IsAnyItemActive() && !state.dragging && !state.key_dragging)
        {
            design.settle();
        }
    }

    bool editor_layer::draw_ui_designer_hierarchy(const std::vector<ui::widget>& widgets, widget_path& path)
    {
        ui_designer& design = m_ui_designer.design;
        for (std::size_t index = 0; index < widgets.size(); ++index)
        {
            const ui::widget& entry = widgets[index];
            path.push_back(index);
            ImGui::PushID(static_cast<int>(index));
            ImGuiTreeNodeFlags flags =
                ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (entry.children.empty())
            {
                flags |= ImGuiTreeNodeFlags_Leaf;
            }
            if (design.selection() == path)
            {
                flags |= ImGuiTreeNodeFlags_Selected;
            }
            const std::string label = entry.name + "  [" + std::string{ui::kind_name(entry.kind)} + "]";
            const bool open = ImGui::TreeNodeEx("widget", flags, "%s", label.c_str());
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            {
                design.select(path);
            }
            if (ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload("ui_widget", path.data(), path.size() * sizeof(std::size_t));
                ImGui::TextUnformatted(entry.name.c_str());
                ImGui::EndDragDropSource();
            }
            // Dropped on a widget: its last child.
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ui_widget"))
                {
                    const auto* data = static_cast<const std::size_t*>(payload->Data);
                    const widget_path from(data, data + payload->DataSize / sizeof(std::size_t));
                    design.move_widget(from, path, entry.children.size());
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("widget_menu"))
            {
                design.select(path);
                if (ImGui::BeginMenu("Add"))
                {
                    for (const ui::widget_kind kind : widget_palette())
                    {
                        if (ImGui::MenuItem(std::string{ui::kind_name(kind)}.c_str()))
                        {
                            design.add_widget(kind);
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Move up"))
                {
                    design.move_selected(-1);
                }
                if (ImGui::MenuItem("Move down"))
                {
                    design.move_selected(1);
                }
                if (path.size() > 1 && ImGui::MenuItem("Move to the top level"))
                {
                    design.move_widget(path, {}, design.doc().widgets.size());
                }
                if (ImGui::MenuItem("Duplicate"))
                {
                    design.duplicate_selected();
                }
                if (ImGui::MenuItem("Delete"))
                {
                    design.remove_selected();
                }
                ImGui::EndPopup();
            }
            // An edit above may have changed the tree under this loop, which then stops drawing it for this frame.
            bool unchanged = ui::widget_at(design.doc(), path) == &entry;
            if (open)
            {
                if (unchanged)
                {
                    unchanged = draw_ui_designer_hierarchy(entry.children, path);
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
            path.pop_back();
            if (!unchanged)
            {
                return false;
            }
        }
        return true;
    }

    void editor_layer::draw_ui_designer_animations()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        ImGui::SeparatorText("Animations");

        // The animation shown: picked, made, renamed, deleted; its length and whether it loops.
        const ui::ui_animation* animation = find_animation(design.doc(), state.animation);
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::BeginCombo("##animation", animation != nullptr ? state.animation.c_str() : "(none)"))
        {
            for (const ui::ui_animation& each : design.doc().animations)
            {
                if (ImGui::Selectable(each.name.c_str(), each.name == state.animation))
                {
                    state.animation = each.name;
                    state.animation_time = 0.0f;
                    state.selected_track.reset();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("New##animation"))
        {
            ui::document& edited = design.modify();
            const std::string name = unique_animation_name(edited, "animation");
            edited.animations.push_back(ui::ui_animation{name, 1.0f, false, {}, {}});
            design.settle();
            state.animation = name;
            state.animation_time = 0.0f;
            state.selected_track.reset();
            return;
        }
        animation = find_animation(design.doc(), state.animation);
        if (animation == nullptr)
        {
            ImGui::SameLine();
            ImGui::TextDisabled(
                "A document's animations key its widgets' styles over time; the game plays one by name.");
            state.animation_playing = false;
            return;
        }
        ImGui::SameLine();
        std::array<char, 64> name{};
        fill(name, animation->name);
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::InputText("name##animation", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            std::string error;
            ui::document edited = design.doc();
            if (state.animation == name.data())
            {
                // Its own name: nothing to do.
            }
            else if (rename_animation(edited, state.animation, name.data(), error))
            {
                design.modify() = std::move(edited);
                design.settle();
                state.animation = name.data();
            }
            else
            {
                state.animation_message = error;
            }
            return;
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete##animation"))
        {
            std::erase_if(design.modify().animations,
                          [&state](const ui::ui_animation& each) { return each.name == state.animation; });
            design.settle();
            state.animation.clear();
            state.selected_track.reset();
            return;
        }
        ImGui::SameLine();
        float duration = animation->duration;
        ImGui::SetNextItemWidth(80.0f);
        if (ImGui::DragFloat("length (s)", &duration, 0.01f, last_key_time(*animation), 600.0f, "%.2f"))
        {
            // Never shorter than its last key or event.
            set_animation_length(*find_animation(design.modify(), state.animation), duration);
        }
        ImGui::SameLine();
        bool loop = animation->loop;
        if (ImGui::Checkbox("loop", &loop))
        {
            find_animation(design.modify(), state.animation)->loop = loop;
            design.settle();
        }
        animation = find_animation(design.doc(), state.animation);
        const float length = std::max(animation_length(*animation), 0.01f);
        // The playhead stays within the length however it changed (a drag, an undo, another document).
        state.animation_time = std::clamp(state.animation_time, 0.0f, length);

        // The transport: play in the canvas's preview, scrub, and whether the canvas shows the animation at all.
        if (ImGui::Button(state.animation_playing ? "Pause##animation" : "Play##animation"))
        {
            state.animation_playing = !state.animation_playing;
            if (state.animation_playing && state.animation_time >= length)
            {
                state.animation_time = 0.0f;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop##animation"))
        {
            state.animation_playing = false;
            state.animation_time = 0.0f;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SliderFloat("##time", &state.animation_time, 0.0f, length, "%.2f s");
        ImGui::SameLine();
        ImGui::Checkbox("preview in the canvas", &state.animation_preview);
        if (state.animation_playing)
        {
            state.animation_time += ImGui::GetIO().DeltaTime;
            if (state.animation_time >= length)
            {
                state.animation_time = animation->loop ? std::fmod(state.animation_time, length) : length;
                state.animation_playing = animation->loop;
            }
        }

        // Keying: the selected widget's property as the canvas shows it now, at the playhead.
        const std::span<const std::string_view> properties = ui::transitioned_properties();
        state.animation_property = std::min(state.animation_property, properties.size() - 1);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::BeginCombo("##property", std::string{properties[state.animation_property]}.c_str()))
        {
            for (std::size_t index = 0; index < properties.size(); ++index)
            {
                if (ImGui::Selectable(std::string{properties[index]}.c_str(), index == state.animation_property))
                {
                    state.animation_property = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        const ui::widget* selected = design.selected();
        ImGui::BeginDisabled(selected == nullptr);
        const bool keyed = ImGui::Button("Key the selected widget");
        ImGui::EndDisabled();
        if (keyed)
        {
            key_ui_designer_widget(std::string{properties[state.animation_property]});
            return;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputTextWithHint("##event", "event name", state.new_event.data(), state.new_event.size());
        ImGui::SameLine();
        if (ImGui::Button("Add event") && state.new_event[0] != '\0')
        {
            ui::ui_animation& edited = *find_animation(design.modify(), state.animation);
            add_event(edited, state.animation_time, state.new_event.data());
            design.settle();
            state.new_event[0] = '\0';
            return;
        }
        if (!state.animation_message.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.35f, 1.0f}, "%s", state.animation_message.c_str());
        }

        // The timeline: a ruler that scrubs, a row per track with its keys as diamonds and a row of events. A move of
        // a key ends with the button that drove it.
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsAnyItemActive())
        {
            state.key_moving.reset();
        }
        constexpr float k_label = 190.0f;
        constexpr float k_row = 20.0f;
        const float lane = std::max(ImGui::GetContentRegionAvail().x - k_label - 8.0f, 64.0f);
        const std::size_t rows = animation->tracks.size() + 2;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("timeline", ImVec2{k_label + lane, k_row * static_cast<float>(rows)});
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            state.timeline_focused = hovered;
        }
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float lane_x = origin.x + k_label;
        const auto x_of = [&](float time) { return lane_x + time / length * lane; };
        const auto time_of = [&](float x) { return std::clamp((x - lane_x) / lane * length, 0.0f, length); };
        const ImVec2 mouse = ImGui::GetMousePos();
        const int row_under = static_cast<int>(std::floor((mouse.y - origin.y) / k_row));

        // The ruler, every tenth of the length marked.
        draw->AddRectFilled(
            ImVec2{lane_x, origin.y}, ImVec2{lane_x + lane, origin.y + k_row}, IM_COL32(40, 44, 52, 255));
        for (int tick = 0; tick <= 10; ++tick)
        {
            const float x = lane_x + lane * static_cast<float>(tick) / 10.0f;
            draw->AddLine(
                ImVec2{x, origin.y + k_row * 0.5f}, ImVec2{x, origin.y + k_row}, IM_COL32(150, 150, 160, 255));
            std::array<char, 16> label{};
            std::snprintf(label.data(), label.size(), "%.2f", static_cast<double>(length * tick / 10.0f));
            if (tick < 10)
            {
                draw->AddText(ImVec2{x + 2.0f, origin.y}, IM_COL32(150, 150, 160, 255), label.data());
            }
        }
        draw->AddText(ImVec2{origin.x, origin.y}, IM_COL32(200, 200, 200, 255), "time");

        const auto diamond = [&](float x, float y, ImU32 colour)
        {
            const float r = 5.0f;
            draw->AddQuadFilled(ImVec2{x, y - r}, ImVec2{x + r, y}, ImVec2{x, y + r}, ImVec2{x - r, y}, colour);
        };
        std::optional<std::size_t> removed_track;
        for (std::size_t index = 0; index < animation->tracks.size(); ++index)
        {
            const ui::ui_animation_track& track = animation->tracks[index];
            const float y = origin.y + k_row * static_cast<float>(index + 1);
            const bool known = ui::find_widget(design.doc(), track.widget) != nullptr;
            draw->AddText(ImVec2{origin.x, y + 2.0f},
                          known ? IM_COL32(220, 220, 220, 255) : IM_COL32(255, 120, 100, 255),
                          (track.widget + "." + track.property).c_str());
            draw->AddLine(
                ImVec2{lane_x, y + k_row * 0.5f}, ImVec2{lane_x + lane, y + k_row * 0.5f}, IM_COL32(70, 74, 84, 255));
            for (std::size_t key = 0; key < track.keys.size(); ++key)
            {
                const bool chosen = state.selected_track == index && state.selected_key == key;
                diamond(x_of(track.keys[key].time),
                        y + k_row * 0.5f,
                        chosen ? IM_COL32(255, 200, 40, 255) : IM_COL32(120, 190, 255, 255));
            }
            if (hovered && row_under == static_cast<int>(index + 1) && mouse.x < lane_x &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                removed_track = index;
            }
        }
        const float events_y = origin.y + k_row * static_cast<float>(rows - 1);
        draw->AddText(ImVec2{origin.x, events_y + 2.0f}, IM_COL32(200, 200, 200, 255), "events");
        for (const ui::ui_animation_event& event : animation->events)
        {
            const float x = x_of(event.time);
            draw->AddTriangleFilled(ImVec2{x - 5.0f, events_y + 2.0f},
                                    ImVec2{x + 5.0f, events_y + 2.0f},
                                    ImVec2{x, events_y + 12.0f},
                                    IM_COL32(120, 220, 120, 255));
            draw->AddText(ImVec2{x + 6.0f, events_y + 2.0f}, IM_COL32(180, 220, 180, 255), event.name.c_str());
        }
        // The playhead.
        const float head = x_of(std::min(state.animation_time, length));
        draw->AddLine(ImVec2{head, origin.y},
                      ImVec2{head, origin.y + k_row * static_cast<float>(rows)},
                      IM_COL32(255, 90, 90, 255),
                      2.0f);

        // A click on the ruler scrubs; on a key, selects it, and a drag from there moves it.
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mouse.x >= lane_x)
        {
            if (row_under == 0)
            {
                state.animation_scrubbing = true;
            }
            else if (row_under >= 1 && static_cast<std::size_t>(row_under) <= animation->tracks.size())
            {
                const std::size_t index = static_cast<std::size_t>(row_under - 1);
                const ui::ui_animation_track& track = animation->tracks[index];
                state.selected_track.reset();
                for (std::size_t key = 0; key < track.keys.size(); ++key)
                {
                    if (std::abs(x_of(track.keys[key].time) - mouse.x) <= 6.0f)
                    {
                        state.selected_track = index;
                        state.selected_key = key;
                        state.key_moving.reset();
                        state.key_dragging = true;
                    }
                }
            }
        }
        if (state.animation_scrubbing)
        {
            state.animation_scrubbing = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            state.animation_time = time_of(mouse.x);
            state.animation_playing = false;
        }
        if (state.key_dragging)
        {
            state.key_dragging = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            if (state.key_dragging && state.selected_track.has_value() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            {
                // Snapped to a hundredth of a second unless Alt is held.
                float time = time_of(mouse.x);
                if (!ImGui::GetIO().KeyAlt)
                {
                    time = std::round(time * 100.0f) / 100.0f;
                }
                move_ui_designer_key(time);
            }
        }
        if (removed_track.has_value())
        {
            ui::ui_animation* edited = find_animation(design.modify(), state.animation);
            edited->tracks.erase(edited->tracks.begin() + static_cast<std::ptrdiff_t>(*removed_track));
            design.settle();
            state.selected_track.reset();
            return;
        }

        // The selected key: its time, its value and the curve it is eased in along; deleted with its button.
        animation = find_animation(design.doc(), state.animation);
        if (!state.selected_track.has_value() || *state.selected_track >= animation->tracks.size() ||
            state.selected_key >= animation->tracks[*state.selected_track].keys.size())
        {
            state.selected_track.reset();
            ImGui::TextDisabled("Right-click a track's name to remove it; drag a key to move it (Alt: unsnapped).");
            return;
        }
        const ui::ui_animation_track& track = animation->tracks[*state.selected_track];
        ui::ui_animation_key key = track.keys[state.selected_key];
        ImGui::Text("%s.%s, key %zu", track.widget.c_str(), track.property.c_str(), state.selected_key + 1);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80.0f);
        float time = key.time;
        const bool moved = ImGui::DragFloat("time##key", &time, 0.01f, 0.0f, length, "%.2f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        const int components = static_cast<int>(property_components(track.property));
        // A colour's channels run to 255; the other properties are fractions, points or degrees.
        const bool colour =
            track.property.find("color") != std::string::npos || track.property.find("tint") != std::string::npos;
        const bool valued =
            ImGui::DragScalarN("value##key", ImGuiDataType_Float, key.value.data(), components, colour ? 1.0f : 0.01f);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        bool eased = false;
        if (ImGui::BeginCombo("easing##key", std::string{core::math::easing_name(key.curve)}.c_str()))
        {
            for (const core::math::easing curve : easing_curves())
            {
                if (ImGui::Selectable(std::string{core::math::easing_name(curve)}.c_str(), curve == key.curve))
                {
                    key.curve = curve;
                    eased = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        const bool deleted = ImGui::Button("Delete key");
        if (!moved && !valued && !eased && !deleted)
        {
            return;
        }
        ui::ui_animation_track& edited =
            find_animation(design.modify(), state.animation)->tracks[*state.selected_track];
        if (deleted)
        {
            remove_key(*find_animation(design.modify(), state.animation), *state.selected_track, state.selected_key);
            design.settle();
            state.selected_track.reset();
            return;
        }
        if (valued || eased)
        {
            edited.keys[state.selected_key].value = key.value;
            edited.keys[state.selected_key].curve = key.curve;
            if (eased)
            {
                design.settle();
            }
        }
        if (moved)
        {
            move_ui_designer_key(time);
        }
    }

    void editor_layer::move_ui_designer_key(float time)
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const ui::ui_animation* shown = find_animation(design.doc(), state.animation);
        if (shown == nullptr || !state.selected_track.has_value() || *state.selected_track >= shown->tracks.size())
        {
            return;
        }
        // A move of the key selected now: one left from a key of another track is not carried over to it.
        if (!state.key_moving.has_value() || state.key_moving->track != *state.selected_track)
        {
            state.key_moving =
                key_move{*state.selected_track, shown->tracks[*state.selected_track], state.selected_key};
        }
        state.selected_key = apply_key_move(*find_animation(design.modify(), state.animation), *state.key_moving, time);
    }

    std::vector<ui::computed_style> editor_layer::ui_designer_canvas_styles()
    {
        const ui_designer_state& state = m_ui_designer;
        const ui_designer& design = state.design;
        std::vector<ui::computed_style> styles =
            preview_styles(design.doc(), state.sheets, design.selection(), state.forced_states);
        // The animation shown in the timeline, at its playhead, over the styles.
        if (const ui::ui_animation* animation = find_animation(design.doc(), state.animation);
            animation != nullptr && state.animation_preview)
        {
            styles = animated_styles(design.doc(), std::move(styles), *animation, state.animation_time);
        }
        return styles;
    }

    void editor_layer::key_ui_designer_widget(const std::string& property)
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const ui::widget* selected = design.selected();
        if (selected == nullptr || find_animation(design.doc(), state.animation) == nullptr)
        {
            return;
        }
        // The value the canvas shows it with now: the animation at the playhead over its styles.
        const std::vector<const ui::widget*> widgets = ui::document_widgets(design.doc());
        const auto found = std::find(widgets.begin(), widgets.end(), selected);
        const std::vector<ui::computed_style> styles = ui_designer_canvas_styles();
        const std::size_t index = static_cast<std::size_t>(found - widgets.begin());
        const std::optional<ui::style_values> value =
            index < styles.size() ? ui::style_property_values(styles[index], property) : std::nullopt;
        if (!value.has_value())
        {
            state.animation_message =
                "'" + property + "' of " + selected->name + " has no value to key (a size in auto?)";
            return;
        }
        const std::string widget = selected->name;
        std::string error;
        // Tried on a copy first, so a property no animation keys leaves no step in the history.
        ui::ui_animation tried = *find_animation(design.doc(), state.animation);
        if (ensure_track(tried, widget, property, error) == nullptr)
        {
            state.animation_message = error;
            return;
        }
        ui::ui_animation* animation = find_animation(design.modify(), state.animation);
        ui::ui_animation_track* track = ensure_track(*animation, widget, property, error);
        // A new key eases in along the curve of the key it follows, linear for the first.
        const core::math::easing curve = track->keys.empty() ? core::math::easing::linear : track->keys.back().curve;
        state.selected_key = set_key(*track, clamp_to_animation(*animation, state.animation_time), *value, curve);
        state.selected_track = static_cast<std::size_t>(track - animation->tracks.data());
        design.settle();
        state.animation_message.clear();
    }

    void editor_layer::draw_ui_designer_previews()
    {
        ui_designer_state& state = m_ui_designer;
        if (!state.tables.has_value() && m_context != nullptr)
        {
            state.tables = load_string_tables(m_context->asset_database());
        }
        ImGui::SetNextItemWidth(200.0f);
        const std::string shown = state.preview_locale.empty() ? "(own text)" : state.preview_locale;
        if (ImGui::BeginCombo("text in", shown.c_str()))
        {
            if (ImGui::Selectable("(own text)", state.preview_locale.empty()))
            {
                state.preview_locale.clear();
            }
            const std::vector<std::string> locales =
                state.tables.has_value() ? table_locales(*state.tables) : std::vector<std::string>{};
            for (const std::string& locale : locales)
            {
                const std::string label = right_to_left_locale(locale) ? locale + " (rtl)" : locale;
                if (ImGui::Selectable(label.c_str(), locale == state.preview_locale))
                {
                    state.preview_locale = locale;
                }
            }
            ImGui::EndCombo();
        }
        std::optional<std::size_t> removed;
        for (std::size_t index = 0; index < state.previews.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            ui_preview edited = state.previews[index];
            ImGui::SeparatorText(preview_label(edited).c_str());
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::BeginCombo("preset", edited.name.empty() ? "(custom)" : edited.name.c_str()))
            {
                for (const ui_preview& preset : preview_presets())
                {
                    if (ImGui::Selectable(preset.name.c_str(), preset == edited))
                    {
                        edited = preset;
                    }
                }
                ImGui::EndCombo();
            }
            std::array<float, 2> size{edited.width, edited.height};
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::DragFloat2("size (px)", size.data(), 1.0f, 16.0f, 16384.0f, "%.0f"))
            {
                edited.width = size[0];
                edited.height = size[1];
                edited.name.clear();
            }
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::DragFloat("scale", &edited.scale, 0.05f, 0.25f, 8.0f, "%.2fx"))
            {
                edited.name.clear();
            }
            std::array<float, 4> safe{
                edited.safe_area.top, edited.safe_area.right, edited.safe_area.bottom, edited.safe_area.left};
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::DragFloat4("safe area (px)", safe.data(), 1.0f, 0.0f, 4096.0f, "%.0f"))
            {
                edited.safe_area = ui::box_sides{safe[0], safe[1], safe[2], safe[3]};
                edited.name.clear();
            }
            ImGui::SetItemTooltip("Top, right, bottom and left: the pixels of each edge outside the safe area.");
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::DragFloat("safe area margin (pt)", &edited.safe_area_margin, 0.5f, 0.0f, 256.0f, "%.0f"))
            {
                edited.name.clear();
            }
            state.previews[index] = clamped(std::move(edited));
            if (state.previews.size() > 1 && ImGui::SmallButton("Remove"))
            {
                removed = index;
            }
            ImGui::PopID();
        }
        if (removed.has_value())
        {
            state.previews.erase(state.previews.begin() + static_cast<std::ptrdiff_t>(*removed));
        }
        ImGui::Separator();
        ImGui::BeginDisabled(state.previews.size() >= k_max_previews);
        if (ImGui::Button("Add preview"))
        {
            state.previews.push_back(state.previews.back());
        }
        ImGui::EndDisabled();
    }

    void editor_layer::draw_ui_designer_canvas()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        if (state.previews.empty())
        {
            state.previews.push_back(preview_presets()[0]);
        }
        load_ui_designer_stylesheets(false);
        if (!state.preview_locale.empty() && !state.tables.has_value() && m_context != nullptr)
        {
            state.tables = load_string_tables(m_context->asset_database());
        }
        const string_tables* tables =
            state.preview_locale.empty() || !state.tables.has_value() ? nullptr : &*state.tables;
        std::vector<ui::computed_style> styles = ui_designer_canvas_styles();

        // The previews side by side, each fitted into its share of the space left, under its name.
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImVec2 region{std::max(available.x, 64.0f), std::max(available.y, 64.0f)};
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("canvas", region);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float caption = ImGui::GetTextLineHeightWithSpacing();
        const float share = region.x / static_cast<float>(state.previews.size());
        const ImVec2 mouse = ImGui::GetMousePos();
        for (std::size_t index = 0; index < state.previews.size(); ++index)
        {
            const ui_preview& preview = state.previews[index];
            const math::vec2 drawable_size = preview_drawable(preview);
            const ui::rect drawable = ui::drawable_rect(drawable_size);
            const ImVec2 cell{origin.x + share * static_cast<float>(index), origin.y};
            const ImVec2 cell_size{share, region.y};
            const float fit = std::max(
                std::min((cell_size.x - 16.0f) / drawable_size.x, (cell_size.y - 16.0f - caption) / drawable_size.y),
                0.01f);
            const ImVec2 top_left{cell.x + (cell_size.x - drawable_size.x * fit) * 0.5f,
                                  cell.y + caption + (cell_size.y - caption - drawable_size.y * fit) * 0.5f};
            const auto to_screen = [&](const math::vec2& point)
            { return ImVec2{top_left.x + point.x * fit, top_left.y + point.y * fit}; };
            const auto to_ui = [&](const ImVec2& point)
            { return math::vec2{(point.x - top_left.x) / fit, (point.y - top_left.y) / fit}; };
            const ImVec2 screen_max{top_left.x + drawable_size.x * fit, top_left.y + drawable_size.y * fit};
            const bool over = hovered && mouse.x >= top_left.x && mouse.y >= top_left.y && mouse.x < screen_max.x &&
                              mouse.y < screen_max.y;

            std::string title = preview_label(preview);
            if (!state.preview_locale.empty())
            {
                title += "  " + state.preview_locale + (right_to_left_locale(state.preview_locale) ? " (rtl)" : "");
            }
            draw->AddText(ImVec2{top_left.x, top_left.y - caption}, IM_COL32(200, 200, 200, 220), title.c_str());
            draw->AddRectFilled(top_left, screen_max, IM_COL32(48, 52, 60, 255));
            draw->AddRect(top_left, screen_max, IM_COL32(120, 120, 130, 255));

            // Text at the preview's scale: each line in the direction it reads, a right-to-left one aligned to the
            // block's right edge, as a label draws it; the block's pivot at @p pivot_point.
            const auto draw_text = [&](const ui::widget& source,
                                       float font_size,
                                       const ImVec2& pivot_point,
                                       const math::vec2& pivot,
                                       ImU32 colour)
            {
                const preview_text shown = widget_preview_text(source, tables, state.preview_locale);
                std::vector<float> widths;
                widths.reserve(shown.lines.size());
                float block_width = 0.0f;
                for (const preview_line& line : shown.lines)
                {
                    widths.push_back(ImGui::GetFont()->CalcTextSizeA(font_size, FLT_MAX, 0.0f, line.text.c_str()).x);
                    block_width = std::max(block_width, widths.back());
                }
                const float block_height = font_size * static_cast<float>(shown.lines.size());
                const ImVec2 at{pivot_point.x - pivot.x * block_width, pivot_point.y - pivot.y * block_height};
                for (std::size_t line = 0; line < shown.lines.size(); ++line)
                {
                    const float x = shown.lines[line].right_to_left ? at.x + block_width - widths[line] : at.x;
                    draw->AddText(ImGui::GetFont(),
                                  font_size,
                                  ImVec2{x, at.y + font_size * static_cast<float>(line)},
                                  colour,
                                  shown.lines[line].text.c_str());
                }
            };

            const std::vector<ui::placed_widget> placed = place_preview(design.doc(), styles, preview);
            for (const ui::placed_widget& entry : placed)
            {
                ImVec2 clip_min = top_left;
                ImVec2 clip_max = screen_max;
                if (entry.clip)
                {
                    const ui::rect clip = entry.clip->resolve(drawable);
                    clip_min = ImVec2{std::max(clip_min.x, to_screen(clip.min).x),
                                      std::max(clip_min.y, to_screen(clip.min).y)};
                    clip_max = ImVec2{std::min(clip_max.x, to_screen(clip.max).x),
                                      std::min(clip_max.y, to_screen(clip.max).y)};
                }
                draw->PushClipRect(clip_min, clip_max, true);
                const std::array<math::vec2, 4> box = corners(entry.rect, drawable);
                const ImVec2 quad[4] = {to_screen(box[0]), to_screen(box[1]), to_screen(box[2]), to_screen(box[3])};
                const float font_size = entry.font_size * preview.scale * fit;
                switch (entry.source->kind)
                {
                case ui::widget_kind::panel:
                    draw->AddQuadFilled(quad[0], quad[1], quad[2], quad[3], to_imgui(entry.color));
                    break;
                case ui::widget_kind::shape:
                {
                    // Drawn upright in its box: the shape its style names, its border the stroke.
                    const ui::rect upright = entry.rect.resolve(drawable);
                    const assets::color stroke = entry.style.border_color.value_or(entry.color);
                    // Its value, when it has one, is the share of an arc it draws, as the runtime sets it.
                    ui::style_shape shape = entry.style.shape;
                    if (entry.source->value.has_value())
                    {
                        shape.value = std::clamp(*entry.source->value, 0.0f, 1.0f);
                    }
                    draw_shape(draw,
                               shape,
                               to_screen(upright.min),
                               to_screen(upright.max),
                               to_imgui(entry.color),
                               to_imgui(stroke),
                               entry.style.border_width * preview.scale * fit);
                    break;
                }
                case ui::widget_kind::label:
                    // The text as the label sets it: its block's pivot at the label's pivot point.
                    draw_text(*entry.source,
                              font_size,
                              to_screen(entry.rect.resolved_pivot(drawable)),
                              entry.rect.pivot,
                              to_imgui(entry.color));
                    if (state.show_boxes)
                    {
                        draw->AddQuad(quad[0], quad[1], quad[2], quad[3], IM_COL32(255, 255, 255, 60));
                    }
                    break;
                case ui::widget_kind::group:
                    if (state.show_boxes)
                    {
                        draw->AddQuad(quad[0], quad[1], quad[2], quad[3], IM_COL32(160, 200, 255, 90));
                    }
                    break;
                case ui::widget_kind::button:
                case ui::widget_kind::toggle:
                case ui::widget_kind::slider:
                case ui::widget_kind::progress_bar:
                case ui::widget_kind::image:
                case ui::widget_kind::scroll_view:
                case ui::widget_kind::list_view:
                case ui::widget_kind::tab_view:
                case ui::widget_kind::dropdown:
                case ui::widget_kind::dialog:
                case ui::widget_kind::text_field:
                {
                    // An interactive widget's parts are the game's to draw; the preview shows its box in its
                    // colour, outlined, with its text, if any, centred in it.
                    draw->AddQuadFilled(quad[0], quad[1], quad[2], quad[3], to_imgui(entry.color));
                    draw->AddQuad(quad[0], quad[1], quad[2], quad[3], IM_COL32(20, 20, 24, 200));
                    if (!entry.source->text.empty() || !entry.source->text_key.empty())
                    {
                        const ImVec2 centre{(quad[0].x + quad[1].x + quad[2].x + quad[3].x) * 0.25f,
                                            (quad[0].y + quad[1].y + quad[2].y + quad[3].y) * 0.25f};
                        draw_text(*entry.source, font_size, centre, ui::anchor::center, IM_COL32(20, 20, 24, 255));
                    }
                    break;
                }
                }
                draw->PopClipRect();
            }

            // The display's safe area, and inside it where a safe-area widget keeps to.
            if (preview.safe_area != ui::box_sides{})
            {
                const ui::rect safe = safe_area_rect(preview);
                draw->AddRect(to_screen(safe.min), to_screen(safe.max), IM_COL32(255, 110, 110, 200));
                const ui::rect content = safe_area_content_rect(preview);
                if (content.min != safe.min || content.max != safe.max)
                {
                    draw->AddRect(to_screen(content.min), to_screen(content.max), IM_COL32(255, 110, 110, 90));
                }
            }

            // The selection: its rect, its pivot and its anchors.
            if (const ui::widget* selected = design.selected())
            {
                for (const ui::placed_widget& entry : placed)
                {
                    if (entry.source != selected)
                    {
                        continue;
                    }
                    const std::array<math::vec2, 4> box = corners(entry.rect, drawable);
                    draw->AddQuad(to_screen(box[0]),
                                  to_screen(box[1]),
                                  to_screen(box[2]),
                                  to_screen(box[3]),
                                  IM_COL32(255, 200, 40, 255),
                                  2.0f);
                    draw->AddCircleFilled(
                        to_screen(entry.rect.resolved_pivot(drawable)), 4.0f, IM_COL32(255, 200, 40, 255));
                    const math::vec2 anchor_min = entry.rect.anchor_min * drawable_size;
                    const math::vec2 anchor_max = entry.rect.anchor_max * drawable_size;
                    draw->AddTriangleFilled(to_screen(anchor_min),
                                            ImVec2{to_screen(anchor_min).x - 6.0f, to_screen(anchor_min).y - 10.0f},
                                            ImVec2{to_screen(anchor_min).x + 6.0f, to_screen(anchor_min).y - 10.0f},
                                            IM_COL32(120, 220, 120, 255));
                    if (anchor_max != anchor_min)
                    {
                        draw->AddTriangleFilled(to_screen(anchor_max),
                                                ImVec2{to_screen(anchor_max).x - 6.0f, to_screen(anchor_max).y + 10.0f},
                                                ImVec2{to_screen(anchor_max).x + 6.0f, to_screen(anchor_max).y + 10.0f},
                                                IM_COL32(120, 220, 120, 255));
                    }
                }
            }

            if (!over)
            {
                continue;
            }
            // A click selects what is under it on this preview; a drag from there moves it, in UI points.
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const std::optional<widget_path> hit = preview_hit_test(placed, preview, to_ui(mouse));
                design.select(hit.value_or(widget_path{}));
                if (const ui::widget* selected = design.selected())
                {
                    state.dragging = true;
                    state.drag_start_x = mouse.x;
                    state.drag_start_y = mouse.y;
                    state.drag_position = selected->rect.position;
                    state.drag_scale = fit * preview.scale;
                }
            }
            const math::vec2 at = to_ui(mouse);
            const math::vec2 points = at / preview.scale;
            std::array<char, 64> coordinates{};
            std::snprintf(coordinates.data(),
                          coordinates.size(),
                          "%.0f, %.0f px  (%.0f, %.0f pt)",
                          at.x,
                          at.y,
                          points.x,
                          points.y);
            draw->AddText(
                ImVec2{cell.x + 4.0f, origin.y + region.y - caption}, IM_COL32(200, 200, 200, 200), coordinates.data());
        }

        if (state.dragging)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || design.selected() == nullptr)
            {
                state.dragging = false;
            }
            else
            {
                const math::vec2 moved{(mouse.x - state.drag_start_x) / state.drag_scale,
                                       (mouse.y - state.drag_start_y) / state.drag_scale};
                const math::vec2 position{std::round(state.drag_position.x + moved.x),
                                          std::round(state.drag_position.y + moved.y)};
                if (position != design.selected()->rect.position)
                {
                    ui::widget_at(design.modify(), design.selection())->rect.position = position;
                }
            }
        }
    }

    void editor_layer::draw_ui_designer_inspector()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const ui::widget* selected = design.selected();
        if (selected == nullptr)
        {
            ImGui::TextDisabled("Select a widget to edit it.");
            return;
        }
        if (!state.fields_valid || state.fields_for != design.selection())
        {
            fill(state.name, selected->name);
            fill(state.text, selected->text);
            fill(state.font, selected->font.value_or(""));
            state.fields_for = design.selection();
            state.fields_valid = true;
            state.bindings_stale = true;
        }

        // Every field edits a copy of the widget, written back as one change when it differs.
        ui::widget edited = *selected;
        edited.children.clear();

        if (ImGui::InputText("name", state.name.data(), state.name.size(), ImGuiInputTextFlags_EnterReturnsTrue) ||
            ImGui::IsItemDeactivatedAfterEdit())
        {
            std::string error;
            if (!design.rename_selected(state.name.data(), error))
            {
                state.message = error;
                fill(state.name, selected->name);
            }
            return;
        }

        if (ImGui::BeginCombo("type", std::string{ui::kind_name(edited.kind)}.c_str()))
        {
            for (const ui::widget_kind kind : widget_palette())
            {
                if (ImGui::Selectable(std::string{ui::kind_name(kind)}.c_str(), kind == edited.kind))
                {
                    edited.kind = kind;
                    if (edited.kind == ui::widget_kind::label)
                    {
                        edited.rect.anchor_max = edited.rect.anchor_min;
                    }
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SeparatorText("Rect");
        const bool stretched = edited.rect.anchor_min != edited.rect.anchor_max;
        if (!stretched || edited.kind == ui::widget_kind::label)
        {
            math::vec2 anchor = edited.rect.anchor_min;
            if (point_presets("##anchor_preset", anchor))
            {
                edited.rect.anchor_min = anchor;
                edited.rect.anchor_max = anchor;
            }
            ImGui::SameLine();
            if (ImGui::DragFloat2("anchor", &anchor.x, 0.01f, 0.0f, 1.0f))
            {
                edited.rect.anchor_min = anchor;
                edited.rect.anchor_max = anchor;
            }
            if (edited.kind != ui::widget_kind::label && ImGui::Button("Stretch with the parent"))
            {
                edited.rect.anchor_min = ui::anchor::top_left;
                edited.rect.anchor_max = ui::anchor::bottom_right;
                edited.rect.pivot = ui::anchor::center;
                edited.rect.position = math::vec2{0.0f, 0.0f};
                edited.rect.size = math::vec2{0.0f, 0.0f};
            }
        }
        else
        {
            ImGui::DragFloat2("anchor min", &edited.rect.anchor_min.x, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat2("anchor max", &edited.rect.anchor_max.x, 0.01f, 0.0f, 1.0f);
            if (ImGui::Button("Pin to one point"))
            {
                edited.rect.anchor_max = edited.rect.anchor_min;
            }
        }
        point_presets("##pivot_preset", edited.rect.pivot);
        ImGui::SameLine();
        ImGui::DragFloat2("pivot", &edited.rect.pivot.x, 0.01f, 0.0f, 1.0f);
        ImGui::DragFloat2("position", &edited.rect.position.x, 1.0f);
        ImGui::DragFloat2(stretched ? "size (added to the span)" : "size", &edited.rect.size.x, 1.0f);
        float degrees = edited.rect.rotation * 57.2957795f;
        if (ImGui::DragFloat("rotation (degrees)", &degrees, 0.5f))
        {
            edited.rect.rotation = degrees / 57.2957795f;
        }

        ImGui::SeparatorText("Look");
        const char* current_style = edited.style.empty() ? "(none)" : edited.style.c_str();
        if (ImGui::BeginCombo("style", current_style))
        {
            if (ImGui::Selectable("(none)", edited.style.empty()))
            {
                edited.style.clear();
            }
            for (const auto& [name, style] : design.doc().styles)
            {
                if (ImGui::Selectable(name.c_str(), edited.style == name))
                {
                    edited.style = name;
                }
            }
            ImGui::EndCombo();
        }
        bool own_color = edited.color.has_value();
        if (ImGui::Checkbox("own colour", &own_color))
        {
            edited.color = own_color ? std::optional<assets::color>{assets::color{255, 255, 255, 255}} : std::nullopt;
        }
        if (edited.color)
        {
            ImGui::SameLine();
            std::array<float, 4> rgba = {
                edited.color->r / 255.0f, edited.color->g / 255.0f, edited.color->b / 255.0f, edited.color->a / 255.0f};
            if (ImGui::ColorEdit4("##color", rgba.data(), ImGuiColorEditFlags_AlphaBar))
            {
                const auto byte = [](float value)
                { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
                edited.color = assets::color{byte(rgba[0]), byte(rgba[1]), byte(rgba[2]), byte(rgba[3])};
            }
        }
        if (edited.kind == ui::widget_kind::label)
        {
            if (ImGui::InputTextMultiline("text", state.text.data(), state.text.size(), ImVec2{0.0f, 48.0f}))
            {
                edited.text = state.text.data();
            }
            if (ImGui::InputTextWithHint("font", "(the style's, or the game's)", state.font.data(), state.font.size()))
            {
                edited.font = state.font[0] != '\0' ? std::optional<std::string>{state.font.data()} : std::nullopt;
            }
            bool own_size = edited.font_size.has_value();
            if (ImGui::Checkbox("own font size", &own_size))
            {
                edited.font_size = own_size ? std::optional<float>{16.0f} : std::nullopt;
            }
            if (edited.font_size)
            {
                ImGui::SameLine();
                ImGui::DragFloat("##font_size", &*edited.font_size, 0.5f, 1.0f, 512.0f);
            }
        }

        draw_ui_designer_widget_fields(edited);
        draw_ui_designer_layout(edited);

        ImGui::SeparatorText("Children");
        int direction = static_cast<int>(edited.layout.direction);
        const char* directions[] = {"placed by their own rects", "stacked vertically", "stacked horizontally"};
        if (ImGui::Combo("layout", &direction, directions, 3))
        {
            edited.layout.direction = static_cast<ui::layout_direction>(direction);
        }
        if (edited.layout.direction != ui::layout_direction::none)
        {
            ImGui::DragFloat("spacing", &edited.layout.spacing, 0.5f);
            ImGui::DragFloat("padding", &edited.layout.padding, 0.5f);
        }
        ImGui::Checkbox("clip children to this rect", &edited.clip_children);

        // Written back only when a field changed it: the copy compares field by field.
        const auto same = [](const ui::widget& a, const ui::widget& b)
        {
            return a.kind == b.kind && a.rect == b.rect && a.style == b.style &&
                   a.color.has_value() == b.color.has_value() &&
                   (!a.color || (a.color->r == b.color->r && a.color->g == b.color->g && a.color->b == b.color->b &&
                                 a.color->a == b.color->a)) &&
                   a.text == b.text && a.font == b.font && a.font_size == b.font_size && a.layout == b.layout &&
                   a.clip_children == b.clip_children && a.text_key == b.text_key && a.value == b.value &&
                   a.min == b.min && a.max == b.max && a.step == b.step && a.image == b.image && a.items == b.items &&
                   a.tooltip == b.tooltip && a.placeholder == b.placeholder && a.max_length == b.max_length &&
                   a.password == b.password && a.rich == b.rich && a.inline_style == b.inline_style;
        };
        if (!same(edited, *selected))
        {
            ui::widget& target = *ui::widget_at(design.modify(), design.selection());
            edited.children = std::move(target.children);
            target = std::move(edited);
        }

        draw_ui_designer_bindings();
    }

    std::string editor_layer::saved_ui_document()
    {
        ui_designer& design = m_ui_designer.design;
        std::string message = "saved " + design.path();
        if (m_context == nullptr)
        {
            return message;
        }
        // The game's live instances of the file take it at once, restyled in place.
        const runtime::ui_reload_report report = runtime::reload_ui_file(m_context->scenes(), design.path());
        if (report.documents > 0)
        {
            message += ", " + std::to_string(report.documents) + " live instance(s) restyled";
        }
        if (report.refused > 0)
        {
            message += ", " + std::to_string(report.refused) + " kept until instantiated again (their widgets changed)";
        }
        return message;
    }

    editor_layer::ui_designer_model editor_layer::ui_designer_view_model()
    {
        const ui_designer_state& state = m_ui_designer;
        ui_designer_model out;
        // The model a live instance of the document is bound to, while the game runs it.
        if (m_context != nullptr && !state.design.path().empty())
        {
            for (runtime::ui_document_state* live : live_documents(m_context->scenes(), state.design.path()))
            {
                if (live->model != nullptr)
                {
                    out.model = live->model.get();
                    out.source = "the running game's";
                    out.live = true;
                    return out;
                }
            }
        }
        // Else a sample of the type chosen, made anew for each use: a module library's reload unregisters the types
        // it made, and their code goes with it, so nothing of a sample is kept past the frame.
        if (state.view_model_type.empty())
        {
            return out;
        }
        out.sample = make_sample_model(runtime::default_type_registry(), state.view_model_type);
        if (out.sample.has_value())
        {
            out.model = out.sample->model.get();
            out.source = "a new " + state.view_model_type;
        }
        return out;
    }

    void editor_layer::draw_ui_designer_bindings()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const ui::widget* selected = design.selected();
        if (selected == nullptr)
        {
            return;
        }
        ImGui::SeparatorText("Bindings");
        ImGui::TextDisabled("Paths into the view model the game binds the document to; in a row, into its element.");

        // The model the paths are picked from and checked against: the running game's, else a registered type's.
        const ui_designer_model found = ui_designer_view_model();
        const runtime::ui_view_model* model = found.model;
        const std::string& model_source = found.source;
        const bool live_model = found.live;
        if (!live_model)
        {
            ImGui::SetNextItemWidth(-90.0f);
            if (ImGui::BeginCombo("view model",
                                  state.view_model_type.empty() ? "(none)" : state.view_model_type.c_str()))
            {
                if (ImGui::Selectable("(none)", state.view_model_type.empty()))
                {
                    state.view_model_type.clear();
                }
                for (const std::string& type : view_model_types(runtime::default_type_registry()))
                {
                    if (ImGui::Selectable(type.c_str(), type == state.view_model_type))
                    {
                        state.view_model_type = type;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("A registered object type the game makes the document's view model of; a view model "
                                  "a script builds is read from the running game once it plays the document.");
        }
        if (model != nullptr)
        {
            ImGui::TextDisabled("Paths picked from %s view model.", model_source.c_str());
        }
        // A widget in a collection's rows binds into the row's element: the first element's root, ending in a dot.
        const std::string row_root = binding_row_root(design.doc(), design.selection());
        // The fields follow the widget's bindings whenever they no longer match them (another widget, an undo).
        const auto refill = [&state](const ui::widget& widget)
        {
            state.bindings.assign(widget.bindings.size(), ui_designer_state::binding_fields{});
            for (std::size_t index = 0; index < widget.bindings.size(); ++index)
            {
                const ui::widget_binding& binding = widget.bindings[index];
                fill(state.bindings[index].path, binding.path);
                fill(state.bindings[index].format, binding.format);
                fill(state.bindings[index].class_name, binding.class_name);
                fill(state.bindings[index].key, binding.key);
            }
        };
        if (state.bindings_stale || state.bindings.size() != selected->bindings.size())
        {
            refill(*selected);
            state.bindings_stale = false;
            state.binding_message.clear();
        }

        const std::vector<std::string_view> properties = bindable_properties(selected->kind);
        for (std::size_t index = 0; index < selected->bindings.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            ui::widget_binding edited = selected->bindings[index];
            ui_designer_state::binding_fields& fields = state.bindings[index];
            bool changed = false;
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::BeginCombo("##property", edited.property.c_str()))
            {
                for (const std::string_view property : properties)
                {
                    if (ImGui::Selectable(std::string{property}.c_str(), edited.property == property))
                    {
                        edited.property = std::string{property};
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(model != nullptr ? -90.0f : -60.0f);
            if (ImGui::InputTextWithHint("##path", "settings.volume", fields.path.data(), fields.path.size()))
            {
                edited.path = fields.path.data();
                changed = true;
            }
            if (model != nullptr)
            {
                // The fields the property takes, picked into the path, relative to the row's element in a row.
                ImGui::SameLine();
                if (ImGui::SmallButton("..."))
                {
                    ImGui::OpenPopup("fields");
                }
                if (ImGui::BeginPopup("fields"))
                {
                    bool any = false;
                    for (const model_field& field : binding_choices(*model, edited.property, row_root))
                    {
                        any = true;
                        const std::string& relative = field.path;
                        const std::string label = std::string(static_cast<std::size_t>(field.depth) * 2, ' ') +
                                                  relative +
                                                  (field.value.empty() ? std::string{} : "  = " + field.value);
                        if (ImGui::Selectable(label.c_str(), relative == edited.path))
                        {
                            edited.path = relative;
                            fill(fields.path, relative);
                            changed = true;
                        }
                    }
                    if (!any)
                    {
                        ImGui::TextDisabled("The view model holds no field %s takes.", edited.property.c_str());
                    }
                    ImGui::EndPopup();
                }
            }
            ImGui::SameLine();
            const bool removed = ImGui::SmallButton("Remove");
            if (edited.property == "items")
            {
                if (ImGui::InputTextWithHint("key", "(by position)", fields.key.data(), fields.key.size()))
                {
                    edited.key = fields.key.data();
                    changed = true;
                }
            }
            else
            {
                changed |= ImGui::Checkbox("two-way", &edited.two_way);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("invert", &edited.invert);
            }
            if (edited.property == "text")
            {
                ImGui::SameLine();
                changed |= ImGui::Checkbox("text key", &edited.text_key);
                if (ImGui::InputTextWithHint("format", "Volume {:d}", fields.format.data(), fields.format.size()))
                {
                    edited.format = fields.format.data();
                    changed = true;
                }
            }
            if (edited.property == "class" &&
                ImGui::InputTextWithHint("class", "muted", fields.class_name.data(), fields.class_name.size()))
            {
                edited.class_name = fields.class_name.data();
                changed = true;
            }
            ImGui::PopID();
            if (removed)
            {
                design.remove_binding(index);
                state.binding_message.clear();
                refill(*design.selected());
                return;
            }
            if (changed)
            {
                std::string error;
                // A refused edit (a path being retyped, say) stays in the fields until it reads as a binding.
                state.binding_message = design.set_binding(index, edited, error) ? std::string{} : error;
                if (const ui::widget* now = design.selected(); now == nullptr)
                {
                    return;
                }
                selected = design.selected();
            }
        }

        // A new binding of the first property the widget has none of, with its own name as a placeholder path.
        for (const std::string_view property : properties)
        {
            const bool bound =
                std::any_of(selected->bindings.begin(),
                            selected->bindings.end(),
                            [property](const ui::widget_binding& binding) { return binding.property == property; });
            if (bound)
            {
                continue;
            }
            const std::string label = "Bind " + std::string{property};
            if (ImGui::Button(label.c_str()))
            {
                ui::widget_binding added;
                added.property = std::string{property};
                added.path = property == "class" ? "flag" : std::string{property};
                if (property == "class")
                {
                    added.class_name = "active";
                }
                std::string error;
                state.binding_message =
                    design.set_binding(selected->bindings.size(), added, error) ? std::string{} : error;
                refill(*design.selected());
                return;
            }
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (!state.binding_message.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.4f, 1.0f}, "%s", state.binding_message.c_str());
        }
        // The bindings the model would not apply: the selected widget's in full, the document's counted.
        if (model != nullptr)
        {
            const std::vector<binding_problem> problems = binding_problems(design.doc(), *model);
            for (const binding_problem& problem : problems)
            {
                if (design.selected() != nullptr && problem.widget == design.selected()->name)
                {
                    ImGui::TextColored(ImVec4{1.0f, 0.75f, 0.3f, 1.0f},
                                       "%s: '%s': %s",
                                       problem.property.c_str(),
                                       problem.path.c_str(),
                                       problem.reason.c_str());
                }
            }
            if (!problems.empty())
            {
                ImGui::TextDisabled("%zu binding(s) of the document the view model would not apply.", problems.size());
                if (ImGui::BeginItemTooltip())
                {
                    for (const binding_problem& problem : problems)
                    {
                        ImGui::Text("%s.%s: '%s': %s",
                                    problem.widget.c_str(),
                                    problem.property.c_str(),
                                    problem.path.c_str(),
                                    problem.reason.c_str());
                    }
                    ImGui::EndTooltip();
                }
            }
        }
    }

    void editor_layer::draw_ui_designer_styles()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        if (!ImGui::CollapsingHeader("Styles"))
        {
            return;
        }
        std::string removed;
        for (const auto& [name, style] : design.doc().styles)
        {
            ImGui::PushID(name.c_str());
            if (ImGui::TreeNode("style", "%s", name.c_str()))
            {
                ui::widget_style edited = style;
                bool has_color = edited.color.has_value();
                if (ImGui::Checkbox("colour", &has_color))
                {
                    edited.color =
                        has_color ? std::optional<assets::color>{assets::color{255, 255, 255, 255}} : std::nullopt;
                }
                if (edited.color)
                {
                    ImGui::SameLine();
                    std::array<float, 4> rgba = {edited.color->r / 255.0f,
                                                 edited.color->g / 255.0f,
                                                 edited.color->b / 255.0f,
                                                 edited.color->a / 255.0f};
                    if (ImGui::ColorEdit4("##color", rgba.data(), ImGuiColorEditFlags_AlphaBar))
                    {
                        const auto byte = [](float value)
                        { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
                        edited.color = assets::color{byte(rgba[0]), byte(rgba[1]), byte(rgba[2]), byte(rgba[3])};
                    }
                }
                bool has_size = edited.font_size.has_value();
                if (ImGui::Checkbox("font size", &has_size))
                {
                    edited.font_size = has_size ? std::optional<float>{16.0f} : std::nullopt;
                }
                if (edited.font_size)
                {
                    ImGui::SameLine();
                    ImGui::DragFloat("##font_size", &*edited.font_size, 0.5f, 1.0f, 512.0f);
                }
                std::array<char, 512> font{};
                fill(font, edited.font.value_or(""));
                if (ImGui::InputText("font", font.data(), font.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    edited.font = font[0] != '\0' ? std::optional<std::string>{font.data()} : std::nullopt;
                }
                const bool color_changed =
                    edited.color.has_value() != style.color.has_value() ||
                    (edited.color && (edited.color->r != style.color->r || edited.color->g != style.color->g ||
                                      edited.color->b != style.color->b || edited.color->a != style.color->a));
                if (color_changed || edited.font_size != style.font_size || edited.font != style.font)
                {
                    design.modify().styles[name] = edited;
                }
                if (ImGui::SmallButton("Delete style"))
                {
                    removed = name;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (!removed.empty())
        {
            // Widgets naming the style lose it, so the document stays one parse_document reads.
            ui::document& doc = design.modify();
            doc.styles.erase(removed);
            std::vector<ui::widget*> pending;
            pending.reserve(doc.widgets.size());
            for (ui::widget& entry : doc.widgets)
            {
                pending.push_back(&entry);
            }
            while (!pending.empty())
            {
                ui::widget* entry = pending.back();
                pending.pop_back();
                if (entry->style == removed)
                {
                    entry->style.clear();
                }
                for (ui::widget& child : entry->children)
                {
                    pending.push_back(&child);
                }
            }
            design.settle();
        }
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputTextWithHint("##new_style", "style name", state.new_style.data(), state.new_style.size());
        ImGui::SameLine();
        if (ImGui::Button("Add style") && state.new_style[0] != '\0' &&
            design.doc().styles.find(state.new_style.data()) == design.doc().styles.end())
        {
            design.modify().styles[state.new_style.data()] = ui::widget_style{};
            design.settle();
            state.new_style = {};
        }
    }

    void editor_layer::load_ui_designer_stylesheets(bool force)
    {
        ui_designer_state& state = m_ui_designer;
        const std::vector<std::string>& listed = state.design.doc().stylesheets;
        if (!force && state.sheets_loaded && state.sheets_for == listed)
        {
            return;
        }
        state.sheets = load_stylesheets(state.design.doc());
        state.sheets_for = listed;
        state.sheets_loaded = true;
    }

    void editor_layer::draw_ui_designer_computed_style()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        if (design.selected() == nullptr || !ImGui::CollapsingHeader("Computed style"))
        {
            return;
        }
        // The states forced on the selection, previewed on the canvas and in the table below.
        constexpr std::array<std::pair<const char*, ui::state_flags>, 4> states{
            std::pair{"hover", ui::widget_state::hover},
            std::pair{"pressed", ui::widget_state::pressed},
            std::pair{"focus", ui::widget_state::focus},
            std::pair{"disabled", ui::widget_state::disabled}};
        ImGui::TextUnformatted("Force:");
        for (const auto& [name, flag] : states)
        {
            ImGui::SameLine();
            bool forced = (state.forced_states & flag) != 0;
            if (ImGui::Checkbox((std::string{":"} + name).c_str(), &forced))
            {
                state.forced_states = forced ? (state.forced_states | flag) : (state.forced_states & ~flag);
            }
        }
        load_ui_designer_stylesheets(false);
        const std::vector<style_explanation> rows =
            explain_style(design.doc(), state.sheets, design.selection(), state.forced_states);
        if (rows.empty())
        {
            ImGui::TextDisabled("no rule sets anything on it");
            return;
        }
        if (ImGui::BeginTable("computed", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Property");
            ImGui::TableSetupColumn("Value");
            ImGui::TableSetupColumn("From");
            ImGui::TableHeadersRow();
            for (const style_explanation& row : rows)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.property.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.value.c_str());
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", row.origin.c_str());
            }
            ImGui::EndTable();
        }
    }

    void editor_layer::draw_ui_designer_stylesheets()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        if (!ImGui::CollapsingHeader("Stylesheets"))
        {
            return;
        }
        std::string error;
        const auto refuse = [&state](const std::string& why) { state.style_message = why; };

        // The stylesheet files the document lists, in cascade order.
        ImGui::SeparatorText("Files");
        load_ui_designer_stylesheets(false);
        std::optional<std::size_t> dropped;
        for (std::size_t index = 0; index < design.doc().stylesheets.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            ImGui::TextUnformatted(design.doc().stylesheets[index].c_str());
            if (index < state.sheets.size() && !state.sheets[index].error.empty())
            {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.35f, 1.0f}, "%s", state.sheets[index].error.c_str());
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                dropped = index;
            }
            ImGui::PopID();
        }
        if (dropped.has_value())
        {
            std::vector<std::string>& listed = design.modify().stylesheets;
            listed.erase(listed.begin() + static_cast<std::ptrdiff_t>(*dropped));
            design.settle();
        }
        ImGui::SetNextItemWidth(-90.0f);
        ImGui::InputTextWithHint("##new_sheet", "ui/<name>.uistyle", state.new_sheet.data(), state.new_sheet.size());
        ImGui::SameLine();
        if (ImGui::Button("Add file") && state.new_sheet[0] != '\0')
        {
            design.modify().stylesheets.emplace_back(state.new_sheet.data());
            design.settle();
            state.new_sheet[0] = '\0';
        }
        if (ImGui::SmallButton("Reload files"))
        {
            load_ui_designer_stylesheets(true);
        }

        // The document's own rules, after its files in the cascade.
        ImGui::SeparatorText("Rules");
        const ui::stylesheet& rules = design.doc().rules;
        std::optional<std::size_t> removed_rule;
        for (std::size_t rule = 0; rule < rules.rules.size(); ++rule)
        {
            ImGui::PushID(static_cast<int>(rule));
            const std::string selector = selectors_text(design.doc().rules.rules[rule].selectors);
            const bool open = ImGui::TreeNodeEx(
                "rule", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth, "%s", selector.c_str());
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
            if (ImGui::SmallButton("^") && rule > 0)
            {
                move_rule(design.modify().rules, rule, rule - 1);
                design.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("v") && rule + 1 < design.doc().rules.rules.size())
            {
                move_rule(design.modify().rules, rule, rule + 1);
                design.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                removed_rule = rule;
            }
            if (open)
            {
                std::array<char, 256> typed{};
                fill(typed, selector);
                if (ImGui::InputText("Selector", typed.data(), typed.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    ui::stylesheet edited = design.doc().rules;
                    if (set_rule_selectors(edited, rule, typed.data(), error))
                    {
                        design.modify().rules = std::move(edited);
                        design.settle();
                    }
                    else
                    {
                        refuse(error);
                    }
                }
                std::optional<std::size_t> removed_declaration;
                const std::vector<ui::declaration>& declarations = design.doc().rules.rules[rule].declarations;
                for (std::size_t index = 0; index < declarations.size(); ++index)
                {
                    ImGui::PushID(static_cast<int>(index));
                    std::array<char, 64> property{};
                    std::array<char, 256> value{};
                    fill(property, declarations[index].property);
                    fill(value, declarations[index].value);
                    ImGui::SetNextItemWidth(140.0f);
                    const bool property_done = ImGui::InputText(
                        "##property", property.data(), property.size(), ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-30.0f);
                    const bool value_done =
                        ImGui::InputText("##value", value.data(), value.size(), ImGuiInputTextFlags_EnterReturnsTrue);
                    if (property_done || value_done)
                    {
                        ui::stylesheet edited = design.doc().rules;
                        if (set_declaration(edited, rule, index, property.data(), value.data(), error))
                        {
                            // The rules were replaced: the declarations listed are no longer the document's.
                            design.modify().rules = std::move(edited);
                            design.settle();
                            ImGui::PopID();
                            break;
                        }
                        refuse(error);
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("x"))
                    {
                        removed_declaration = index;
                    }
                    ImGui::PopID();
                }
                if (removed_declaration.has_value())
                {
                    remove_declaration(design.modify().rules, rule, *removed_declaration);
                    design.settle();
                }
                if (ImGui::SmallButton("+ declaration"))
                {
                    const std::size_t count = design.doc().rules.rules[rule].declarations.size();
                    set_declaration(design.modify().rules, rule, count, "opacity", "1", error);
                    design.settle();
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (removed_rule.has_value())
        {
            remove_rule(design.modify().rules, *removed_rule);
            design.settle();
        }
        ImGui::SetNextItemWidth(-90.0f);
        const bool rule_done = ImGui::InputTextWithHint("##new_rule",
                                                        "panel.primary:hover",
                                                        state.new_rule.data(),
                                                        state.new_rule.size(),
                                                        ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Add rule") || rule_done) && state.new_rule[0] != '\0')
        {
            ui::stylesheet edited = design.doc().rules;
            if (add_rule(edited, state.new_rule.data(), error).has_value())
            {
                design.modify().rules = std::move(edited);
                design.settle();
                state.new_rule[0] = '\0';
            }
            else
            {
                refuse(error);
            }
        }

        // The :root variables the rules read with var(--name).
        ImGui::SeparatorText("Variables");
        std::optional<std::string> removed_variable;
        for (const auto& [name, value] : design.doc().rules.variables)
        {
            ImGui::PushID(name.c_str());
            std::array<char, 64> typed_name{};
            std::array<char, 256> typed_value{};
            fill(typed_name, name);
            fill(typed_value, value);
            ImGui::SetNextItemWidth(140.0f);
            if (ImGui::InputText("##name", typed_name.data(), typed_name.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                ui::stylesheet edited = design.doc().rules;
                if (rename_variable(edited, name, typed_name.data()))
                {
                    design.modify().rules = std::move(edited);
                    design.settle();
                    ImGui::PopID();
                    break;
                }
                refuse("'" + std::string{typed_name.data()} + "' is empty or another variable's name");
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-30.0f);
            if (ImGui::InputText(
                    "##value", typed_value.data(), typed_value.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                ui::stylesheet edited = design.doc().rules;
                if (set_variable(edited, name, typed_value.data(), error))
                {
                    design.modify().rules = std::move(edited);
                    design.settle();
                    ImGui::PopID();
                    break;
                }
                refuse(error);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                removed_variable = name;
            }
            ImGui::PopID();
        }
        if (removed_variable.has_value())
        {
            remove_variable(design.modify().rules, *removed_variable);
            design.settle();
        }
        ImGui::SetNextItemWidth(-90.0f);
        const bool variable_done = ImGui::InputTextWithHint("##new_variable",
                                                            "--accent",
                                                            state.new_variable.data(),
                                                            state.new_variable.size(),
                                                            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Add variable") || variable_done) && state.new_variable[0] != '\0')
        {
            ui::stylesheet edited = design.doc().rules;
            if (set_variable(edited, state.new_variable.data(), "0", error))
            {
                design.modify().rules = std::move(edited);
                design.settle();
                state.new_variable[0] = '\0';
            }
            else
            {
                refuse(error);
            }
        }
        if (!state.style_message.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.35f, 1.0f}, "%s", state.style_message.c_str());
        }
    }

    void editor_layer::rehearse_ui_styles()
    {
        ui_designer_state& state = m_ui_designer;
        if (state.style_rehearsal_frame < 0)
        {
            return;
        }
        ++state.style_rehearsal_frame;
        ui_designer& design = state.design;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the UI style rehearsal %s", message.c_str());
            state.style_rehearsal_frame = -1;
        };
        const widget_path card{0};
        if (state.style_rehearsal_frame == 10)
        {
            open_ui_document("ui/widgets.ui.json");
            if (design.doc().widgets.empty() || design.doc().stylesheets.empty())
            {
                fail("needs AlphaSamples' ui/widgets.ui.json, a document styled by a stylesheet");
                return;
            }
            design.select(card);
            state.forced_states = ui::widget_state::hover;
            return;
        }
        if (state.style_rehearsal_frame > 30)
        {
            rehearse_ui_inspector();
            return;
        }
        if (state.style_rehearsal_frame != 30)
        {
            return;
        }
        // The card's look comes from the document's stylesheet, as the panel shows it.
        load_ui_designer_stylesheets(true);
        const std::vector<style_explanation> rows =
            explain_style(design.doc(), state.sheets, card, state.forced_states);
        const auto background = std::find_if(
            rows.begin(), rows.end(), [](const style_explanation& row) { return row.property == "background-color"; });
        if (background == rows.end() || background->origin.find("ui/widgets.uistyle") == std::string::npos)
        {
            fail("did not find the card's background colour in its stylesheet");
            return;
        }
        LOG_INF("editor: UI style rehearsal: the card's %zu styled properties, its background %s from %s",
                rows.size(),
                background->value.c_str(),
                background->origin.c_str());

        // A rule for the forced state dims the card in the preview; undone, the card is as it was.
        const float before = preview_styles(design.doc(), state.sheets, card, state.forced_states)[0].opacity;
        std::string error;
        ui::stylesheet edited = design.doc().rules;
        const std::optional<std::size_t> rule = add_rule(edited, "#panel:hover", error);
        if (!rule.has_value() || !set_declaration(edited, *rule, 0, "opacity", "0.25", error))
        {
            fail("could not write a rule for the hovered card: " + error);
            return;
        }
        design.modify().rules = std::move(edited);
        design.settle();
        const float hovered = preview_styles(design.doc(), state.sheets, card, state.forced_states)[0].opacity;
        const float calm = preview_styles(design.doc(), state.sheets, card, 0)[0].opacity;
        design.undo();
        const float undone = preview_styles(design.doc(), state.sheets, card, state.forced_states)[0].opacity;
        LOG_INF("editor: UI style rehearsal: the card's opacity %.2f, %.2f with the :hover rule (%.2f not hovered), "
                "%.2f undone",
                static_cast<double>(before),
                static_cast<double>(hovered),
                static_cast<double>(calm),
                static_cast<double>(undone));
        if (hovered != 0.25f || calm != before || undone != before || !design.doc().rules.rules.empty())
        {
            fail("did not see the forced state's rule change the preview and its undo restore it");
            return;
        }
        state.forced_states = 0;
        LOG_INF("editor: UI style rehearsal: a forced state's rule previewed and undone");
    }

    void editor_layer::rehearse_ui_inspector()
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const int frame = state.style_rehearsal_frame;
        const widget_path card{0};
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the UI inspector rehearsal %s", message.c_str());
            state.style_rehearsal_frame = -1;
        };
        const std::span<const ui::widget_kind> palette = widget_palette();
        constexpr int k_start = 40;
        if (frame == k_start)
        {
            // One widget of every kind of the palette under the card, the first selected.
            const std::size_t before = ui::widget_at(design.doc(), card)->children.size();
            for (const ui::widget_kind kind : palette)
            {
                design.select(card);
                design.add_widget(kind);
            }
            const std::size_t after = ui::widget_at(design.doc(), card)->children.size();
            if (after != before + palette.size())
            {
                fail("did not add a widget of every kind");
                return;
            }
            state.inspector_first_child = before;
            design.select(widget_path{0, before});
            return;
        }
        // Each frame the next one is selected, so the inspector draws every kind's fields.
        const int index = frame - k_start;
        if (index > static_cast<int>(palette.size()) + 2)
        {
            rehearse_ui_previews(index - static_cast<int>(palette.size()) - 2);
            return;
        }
        if (index > 0 && index < static_cast<int>(palette.size()))
        {
            design.select(widget_path{0, state.inspector_first_child + static_cast<std::size_t>(index)});
            return;
        }
        if (index != static_cast<int>(palette.size()) + 2)
        {
            return;
        }
        // The card laid out as a flex column, and a label given a text key shown in German.
        std::string error;
        ui::widget* edited = ui::widget_at(design.modify(), card);
        if (!set_inline_value(*edited, "display", "flex", error) ||
            !set_inline_value(*edited, "flex-direction", "column", error))
        {
            fail("could not lay the card out: " + error);
            return;
        }
        design.settle();
        const std::size_t label_index =
            state.inspector_first_child +
            static_cast<std::size_t>(std::find(palette.begin(), palette.end(), ui::widget_kind::label) -
                                     palette.begin());
        ui::widget* label = ui::widget_at(design.modify(), widget_path{0, label_index});
        label->text_key = "localization.title";
        design.settle();
        if (m_context != nullptr)
        {
            state.tables = load_string_tables(m_context->asset_database());
        }
        const std::optional<std::string> german =
            state.tables.has_value() ? text_for_key(*state.tables, "localization.title", "de") : std::nullopt;
        const std::vector<ui::computed_style> styles = preview_styles(design.doc(), state.sheets, card, 0);
        LOG_INF("editor: UI inspector rehearsal: %zu widget kinds added and inspected, the card laid out as a %s, "
                "the label's text key reading '%s' in German",
                palette.size(),
                styles[0].display == ui::display_mode::flex ? "flex column" : "block",
                german.value_or("(none)").c_str());
        if (!german.has_value() || styles[0].display != ui::display_mode::flex)
        {
            fail("did not lay the card out as a flex container or find the text key's German text");
            return;
        }
        // Undone, the document is as it was opened.
        while (design.can_undo())
        {
            design.undo();
        }
        if (ui::widget_at(design.doc(), card)->children.size() != state.inspector_first_child)
        {
            fail("did not undo the widgets it added");
            return;
        }
        LOG_INF("editor: UI inspector rehearsal: every edit undone");
    }

    void editor_layer::rehearse_ui_previews(int step)
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const widget_path card{0};
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the UI preview rehearsal %s", message.c_str());
            state.style_rehearsal_frame = -1;
        };
        // A phone held sideways with its notch on the left alone, so its safe area is off centre.
        ui_preview phone = preview_presets()[preview_presets().size() - 2];
        phone.name.clear();
        phone.safe_area.right = 0.0f;
        const auto first_label = [&design]() -> std::optional<widget_path>
        {
            for (const ui::placed_widget& entry : ui::place_document(design.doc()))
            {
                if (entry.source->kind == ui::widget_kind::label)
                {
                    return entry.path;
                }
            }
            return std::nullopt;
        };
        if (step == 1)
        {
            // Three screens side by side, the card kept to the safe area, a label's text shown in Arabic.
            ui_preview custom;
            custom.width = 800.0f;
            custom.height = 600.0f;
            custom.scale = 1.5f;
            state.previews = {preview_presets()[0], phone, custom};
            state.preview_locale = "ar";
            std::string error;
            if (!set_inline_value(*ui::widget_at(design.modify(), card), "safe-area", "true", error))
            {
                fail("could not keep the card to the safe area: " + error);
                return;
            }
            design.settle();
            const std::optional<widget_path> label = first_label();
            if (!label.has_value())
            {
                fail("needs a label in the document");
                return;
            }
            ui::widget_at(design.modify(), *label)->text_key = "localization.greeting";
            design.settle();
            design.select(card);
            return;
        }
        if (step > 4)
        {
            rehearse_ui_bindings(step - 4);
            return;
        }
        if (step != 4)
        {
            return;
        }
        // The canvas has drawn them: check what it laid out and showed.
        const std::vector<ui::computed_style> styles = preview_styles(design.doc(), state.sheets, card, 0);
        const std::vector<ui::placed_widget> placed = place_preview(design.doc(), styles, state.previews[1]);
        const ui::rect drawable = ui::drawable_rect(preview_drawable(state.previews[1]));
        const ui::rect card_rect = placed[0].rect.resolve(drawable);
        const ui::rect content = safe_area_content_rect(state.previews[1]);
        const float card_centre = (card_rect.min.x + card_rect.max.x) * 0.5f;
        const float content_centre = (content.min.x + content.max.x) * 0.5f;
        const std::optional<widget_path> label = first_label();
        const preview_text text =
            label.has_value() && state.tables.has_value()
                ? widget_preview_text(*ui::widget_at(design.doc(), *label), &*state.tables, state.preview_locale)
                : preview_text{};
        const bool right_to_left = text.from_key && !text.lines.empty() && text.lines[0].right_to_left;
        LOG_INF("editor: UI preview rehearsal: %zu previews side by side, the card centred at %.1f px in the phone's "
                "safe area (its centre %.1f px), the label's text %s in %s",
                state.previews.size(),
                static_cast<double>(card_centre),
                static_cast<double>(content_centre),
                right_to_left ? "reading right to left" : "not read right to left",
                state.preview_locale.c_str());
        if (std::abs(card_centre - content_centre) > 0.5f || std::abs(card_centre - phone.width * 0.5f) < 1.0f ||
            !right_to_left)
        {
            fail("did not keep the card to the phone's safe area or show the label's text right to left");
            return;
        }
        while (design.can_undo())
        {
            design.undo();
        }
        if (inline_value(*ui::widget_at(design.doc(), card), "safe-area").has_value())
        {
            fail("did not undo the card's safe area");
            return;
        }
        state.previews = {preview_presets()[0]};
        state.preview_locale.clear();
        LOG_INF("editor: UI preview rehearsal: every edit undone");
    }

    void editor_layer::rehearse_ui_bindings(int step)
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        if (m_context == nullptr)
        {
            LOG_ERR("editor: the UI binding rehearsal needs the standalone editor");
            state.style_rehearsal_frame = -1;
            return;
        }
        const std::filesystem::path file = m_context->asset_database().root() / core::os::utf8_path(design.path());
        // A failure after the save puts the file back as it was, so the run leaves the content as it found it.
        const auto fail = [this, &state, &design, &file](const std::string& message)
        {
            LOG_ERR("editor: the UI binding rehearsal %s", message.c_str());
            if (!state.rehearsal_original.empty())
            {
                core::os::write_file(file, state.rehearsal_original.data(), state.rehearsal_original.size());
                state.rehearsal_original.clear();
                runtime::reload_ui_file(m_context->scenes(), design.path());
            }
            if (playing())
            {
                stop_play();
            }
            state.style_rehearsal_frame = -1;
        };
        constexpr int k_play = 1;
        constexpr int k_check = 40;
        constexpr int k_restyled = 43;
        constexpr int k_restored = 46;
        if (step == k_play)
        {
            // The file as it is, put back once the rehearsal has saved over it; then the game plays the document.
            if (!core::os::read_text_file(file, state.rehearsal_original))
            {
                fail("could not read " + design.path());
                return;
            }
            start_play();
            return;
        }
        // The live instances of the document, restyled in place by a save; the card's opacity in each.
        const auto card_opacities = [this, &design]()
        {
            std::vector<float> out;
            for (runtime::ui_document_state* live : live_documents(m_context->scenes(), design.path()))
            {
                if (const runtime::ui_document_state::widget_entry* card = live->find("panel"))
                {
                    out.push_back(card->target.opacity);
                }
            }
            return out;
        };
        if (step == k_check)
        {
            const ui_designer_model found = ui_designer_view_model();
            const runtime::ui_view_model* model = found.model;
            if (model == nullptr || !found.live)
            {
                fail("found no view model of the running game's instance of " + design.path());
                return;
            }
            const std::vector<model_field> fields = list_model_fields(*model);
            std::string listed;
            for (const model_field& field : fields)
            {
                listed += (listed.empty() ? "" : ", ") + field.path;
            }
            const std::vector<binding_problem> problems = binding_problems(design.doc(), *model);
            const bool volume =
                std::any_of(fields.begin(),
                            fields.end(),
                            [](const model_field& field)
                            { return field.path == "audio.volume" && field.kind == model_value::number; });
            LOG_INF("editor: UI binding rehearsal: the running game's view model lists %s; %zu binding(s) it would "
                    "not apply",
                    listed.c_str(),
                    problems.size());
            if (!volume || !problems.empty())
            {
                fail("did not list audio.volume as a number, or found bindings the model would not apply");
                return;
            }
            // A save while it plays: the card made half transparent, which the live instances take in place.
            std::string error;
            if (!set_inline_value(*ui::widget_at(design.modify(), widget_path{0}), "opacity", "0.5", error))
            {
                fail("could not set the card's opacity: " + error);
                return;
            }
            design.settle();
            state.message = design.save(error) ? saved_ui_document() : error;
            LOG_INF("editor: UI binding rehearsal: %s", state.message.c_str());
            return;
        }
        if (step == k_restyled)
        {
            const std::vector<float> opacities = card_opacities();
            if (opacities.empty() || !std::all_of(opacities.begin(),
                                                  opacities.end(),
                                                  [](float value) { return std::abs(value - 0.5f) < 1e-4f; }))
            {
                fail("did not restyle the running game's instances in place after the save");
                return;
            }
            // The file put back as it was, and reloaded into the game; the edit undone in the designer.
            if (!core::os::write_file(file, state.rehearsal_original.data(), state.rehearsal_original.size()))
            {
                fail("could not put " + design.path() + " back");
                return;
            }
            runtime::reload_ui_file(m_context->scenes(), design.path());
            design.undo();
            return;
        }
        if (step == k_restored)
        {
            const std::vector<float> opacities = card_opacities();
            std::string now;
            core::os::read_text_file(file, now);
            const bool restored =
                !opacities.empty() && std::all_of(opacities.begin(),
                                                  opacities.end(),
                                                  [](float value) { return std::abs(value - 0.5f) > 1e-4f; });
            LOG_INF("editor: UI binding rehearsal: %zu live instance(s) restyled at an opacity of 0.5 by the save and "
                    "back to %.2f by the file put back",
                    opacities.size(),
                    opacities.empty() ? 0.0 : static_cast<double>(opacities.front()));
            stop_play();
            const bool unchanged = now == state.rehearsal_original;
            state.rehearsal_original.clear();
            if (!restored || !unchanged)
            {
                fail("did not restyle the instances back, or put the file back as it was");
                return;
            }
            LOG_INF("editor: UI binding rehearsal: the document saved, reloaded live and put back");
            return;
        }
        if (step > k_restored)
        {
            rehearse_ui_animations(step - k_restored);
        }
    }

    void editor_layer::rehearse_ui_animations(int step)
    {
        ui_designer_state& state = m_ui_designer;
        ui_designer& design = state.design;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the UI animation rehearsal %s", message.c_str());
            state.style_rehearsal_frame = -1;
        };
        const widget_path card{0};
        if (step == 2)
        {
            // An animation of the card fading in and rising: each property keyed as it stands at the end, then its
            // start key set, and an event at the end.
            ui::document& edited = design.modify();
            state.animation = unique_animation_name(edited, "open");
            edited.animations.push_back(ui::ui_animation{state.animation, 0.4f, false, {}, {}});
            design.settle();
            design.select(card);
            state.animation_time = 0.4f;
            key_ui_designer_widget("opacity");
            key_ui_designer_widget("translate");
            ui::ui_animation* animation = find_animation(design.modify(), state.animation);
            const std::string widget = ui::widget_at(design.doc(), card)->name;
            ui::ui_animation_track* fade = find_track(*animation, widget, "opacity");
            ui::ui_animation_track* rise = find_track(*animation, widget, "translate");
            if (fade == nullptr || rise == nullptr || fade->keys.size() != 1 || rise->keys.size() != 1)
            {
                design.settle();
                fail("did not key the card's opacity and translation");
                return;
            }
            fade->keys[0].curve = core::math::easing::out_cubic;
            set_key(*fade, 0.0f, ui::style_values{0.0f, 0.0f, 0.0f, 0.0f}, core::math::easing::linear);
            set_key(*rise, 0.0f, ui::style_values{0.0f, 40.0f, 0.0f, 0.0f}, core::math::easing::linear);
            add_event(*animation, 0.4f, "shown");
            design.settle();
            state.animation_time = 0.2f;
            return;
        }
        if (step != 5)
        {
            return;
        }
        // The canvas has previewed it at the playhead: what it shows, as the engine samples the tracks.
        const ui::ui_animation* animation = find_animation(design.doc(), state.animation);
        const std::vector<ui::computed_style> styles = ui_designer_canvas_styles();
        const std::string widget = ui::widget_at(design.doc(), card)->name;
        const ui::ui_animation_track* fade = nullptr;
        for (const ui::ui_animation_track& track : animation->tracks)
        {
            fade = track.widget == widget && track.property == "opacity" ? &track : fade;
        }
        const std::optional<ui::style_values> sampled =
            fade != nullptr ? ui::sample_track(*fade, 0.2f) : std::optional<ui::style_values>{};
        std::string error;
        const std::optional<ui::document> read = ui::parse_document(ui::serialize_document(design.doc()), error);
        const bool round_trip = read.has_value() && find_animation(*read, state.animation) != nullptr &&
                                *find_animation(*read, state.animation) == *animation;
        LOG_INF("editor: UI animation rehearsal: '%s' with %zu tracks and %zu event(s), the card at an opacity of %.3f "
                "and %.1f px down at 0.2 s, read back %s",
                state.animation.c_str(),
                animation->tracks.size(),
                animation->events.size(),
                static_cast<double>(styles[0].opacity),
                static_cast<double>(styles[0].translate_y),
                round_trip ? "the same" : "differently");
        if (!sampled.has_value() || std::abs(styles[0].opacity - (*sampled)[0]) > 1e-5f || styles[0].opacity <= 0.0f ||
            styles[0].opacity >= 1.0f || std::abs(styles[0].translate_y - 20.0f) > 1e-3f || !round_trip)
        {
            fail("did not preview the card as the engine samples the animation, or read it back differently");
            return;
        }
        while (design.can_undo())
        {
            design.undo();
        }
        if (!design.doc().animations.empty())
        {
            fail("did not undo the animation");
            return;
        }
        state.animation.clear();
        state.selected_track.reset();
        LOG_INF("editor: UI animation rehearsal: every edit undone");
        state.style_rehearsal_frame = -1;
    }

    void editor_layer::draw_ui_designer_widget_fields(ui::widget& edited)
    {
        ui_designer_state& state = m_ui_designer;
        using kind = ui::widget_kind;
        const kind type = edited.kind;
        const auto optional_float = [](const char* label, std::optional<float>& value, float fallback)
        {
            bool set = value.has_value();
            if (ImGui::Checkbox((std::string{"##has_"} + label).c_str(), &set))
            {
                value = set ? std::optional<float>{fallback} : std::nullopt;
            }
            ImGui::SameLine();
            if (value.has_value())
            {
                ImGui::DragFloat(label, &*value, 0.01f);
            }
            else
            {
                ImGui::TextDisabled("%s (unset)", label);
            }
        };
        const auto text_field = [](const char* label, std::string& value)
        {
            std::array<char, 256> buffer{};
            fill(buffer, value);
            if (ImGui::InputText(label, buffer.data(), buffer.size()))
            {
                value = buffer.data();
            }
        };
        if (type == kind::group || type == kind::panel)
        {
            text_field("tooltip", edited.tooltip);
            return;
        }
        if (type == kind::shape)
        {
            // The shape it draws, as its own declarations; its value is a shape-value an arc takes.
            ImGui::SeparatorText("shape");
            for (const layout_property& property : shape_properties())
            {
                draw_declaration_field(edited, property, state.style_message);
            }
            optional_float("value", edited.value, 1.0f);
            text_field("tooltip", edited.tooltip);
            return;
        }
        ImGui::SeparatorText(std::string{ui::kind_name(type)}.c_str());
        if (type == kind::button || type == kind::toggle || type == kind::text_field)
        {
            text_field(type == kind::text_field ? "text" : "caption", edited.text);
        }
        if (type == kind::toggle || type == kind::slider || type == kind::progress_bar || type == kind::dropdown ||
            type == kind::dialog || type == kind::tab_view)
        {
            optional_float("value", edited.value, 0.0f);
        }
        if (type == kind::slider)
        {
            optional_float("min", edited.min, 0.0f);
            optional_float("max", edited.max, 1.0f);
            optional_float("step", edited.step, 0.0f);
        }
        if (type == kind::image)
        {
            text_field("image", edited.image);
        }
        if (type == kind::list_view)
        {
            int items = edited.items.value_or(0);
            if (ImGui::InputInt("items", &items))
            {
                edited.items = std::max(items, 0);
            }
        }
        if (type == kind::text_field)
        {
            text_field("placeholder", edited.placeholder);
            int length = edited.max_length.value_or(0);
            if (ImGui::InputInt("max length (0: none)", &length))
            {
                edited.max_length = length > 0 ? std::optional<int>{length} : std::nullopt;
            }
            ImGui::Checkbox("password", &edited.password);
        }
        if (type == kind::label)
        {
            ImGui::Checkbox("rich text", &edited.rich);
            // The text key, and its text in the locale chosen, from the content's string tables.
            text_field("text key", edited.text_key);
            if (!edited.text_key.empty())
            {
                if (!state.tables.has_value() && m_context != nullptr)
                {
                    state.tables = load_string_tables(m_context->asset_database());
                }
                const std::vector<std::string> locales =
                    state.tables.has_value() ? table_locales(*state.tables) : std::vector<std::string>{};
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::BeginCombo("locale", state.locale.c_str()))
                {
                    for (const std::string& locale : locales)
                    {
                        if (ImGui::Selectable(locale.c_str(), locale == state.locale))
                        {
                            state.locale = locale;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reload tables"))
                {
                    state.tables.reset();
                }
                const std::optional<std::string> text = state.tables.has_value()
                                                            ? text_for_key(*state.tables, edited.text_key, state.locale)
                                                            : std::nullopt;
                if (text.has_value())
                {
                    ImGui::TextWrapped("%s", text->c_str());
                }
                else
                {
                    ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.35f, 1.0f}, "no string table holds this key");
                }
            }
        }
        text_field("tooltip", edited.tooltip);
    }

    void editor_layer::draw_ui_designer_layout(ui::widget& edited)
    {
        ui_designer_state& state = m_ui_designer;
        if (!ImGui::CollapsingHeader("Layout"))
        {
            return;
        }
        const std::optional<std::string> display = inline_value(edited, "display");
        using scope = layout_property::scope;
        bool item_heading = false;
        for (const layout_property& property : layout_properties())
        {
            const bool shown = property.applies == scope::container || property.applies == scope::item ||
                               (property.applies == scope::flex && display == std::optional<std::string>{"flex"}) ||
                               (property.applies == scope::grid && display == std::optional<std::string>{"grid"});
            if (!shown)
            {
                continue;
            }
            if (property.applies == scope::item && !item_heading)
            {
                ImGui::SeparatorText("In its parent's layout");
                item_heading = true;
            }
            draw_declaration_field(edited, property, state.style_message);
        }
        if (!state.style_message.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.4f, 0.35f, 1.0f}, "%s", state.style_message.c_str());
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
