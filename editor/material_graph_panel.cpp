// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file material_graph_panel.cpp
 * @brief The Material Graph panel: a node editor for a material graph
 *        (assets/material_graph.hpp) and its live preview.
 *
 * The canvas draws each node as a box with its inputs on the left and its
 * value on the right, and the graph's outputs as one box at the right. A
 * node is selected by a click on its title and moved by a drag of it; a
 * drag from a node's value to an input (or an output) connects them, and a
 * drag from an input to a node's value does the same; a right click on an
 * input disconnects it, and one on the canvas adds a node where it was
 * clicked. The inspector edits the selected node's id, fields and inputs (a
 * node's value, swizzled, or a literal), or the graph's name and outputs.
 * Every edit goes through the panel's @c editor::material_graph_document,
 * whose history undoes it; a drag is one step, settled once no mouse button
 * is held. The generator checks the graph after each edit, and an error is
 * drawn on the node or the output it names.
 *
 * The preview draws the graph on a sphere, through the engine: each edit that
 * generates is written, renamed, to a file of a directory the editor mounts
 * over the content (@c shaders/editor_preview/material.matgraph.json), which
 * the material library registered once; the shader library's hot reload
 * reloads the graph's shaders, and an edit of its parameters, texture slots
 * or keywords registers its template again in place, so the sphere's
 * material draws the edit. The sphere, its camera and a light stand on a
 * stage of the editor's scene far below it, like the Assets panel's
 * thumbnails, and the camera renders into a render texture the panel shows;
 * on request a standard material of the graph's defaults is drawn on a stage
 * beside it, for comparison.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>

#include <assets/color.hpp>
#include <assets/material_graph.hpp>
#include <assets/mesh_generators.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <rendering_engine/camera/perspective_camera.hpp>
#include <rendering_engine/gpu/device.hpp>
#include <rendering_engine/gpu/texture.hpp>
#include <rendering_engine/lighting/point_light.hpp>
#include <rendering_engine/material_library.hpp>
#include <rendering_engine/materials/material.hpp>
#include <rendering_engine/materials/standard_material.hpp>
#include <rendering_engine/render_texture.hpp>
#include <rendering_engine/renderer.hpp>
#include <rendering_engine/resources/asset_cache.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/light_component.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        namespace math = core::math;

        // The preview's graph, under the mounted directory's shaders/, and the template name it registers.
        constexpr const char* k_preview_graph = "editor_preview/material.matgraph.json";
        constexpr const char* k_preview_name = "editor_material_preview";
        // The side of the preview's render textures, in pixels.
        constexpr uint32_t k_preview_size = 256;
        // Where the preview's stages stand: far below the scene, beside the thumbnails' stage, and a light's reach
        // apart from each other.
        constexpr math::vec3 k_stage_position{1000.0f, 0.0f, -100000.0f};
        constexpr math::vec3 k_reference_offset{50.0f, 0.0f, 0.0f};
        // The canvas's node boxes, in points.
        constexpr float k_node_width = 190.0f;
        constexpr float k_title_height = 22.0f;
        constexpr float k_row_height = 20.0f;
        constexpr float k_pin_radius = 5.0f;
        // Frames the rehearsal lets the preview settle before it looks at it, and how long it waits for an edit.
        constexpr int k_settle_frames = 40;
        constexpr int k_edit_timeout_frames = 1200;

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            std::snprintf(field.data(), field.size(), "%s", value.c_str());
        }

        ImVec2 to_imgui(const math::vec2& value)
        {
            return ImVec2{value.x, value.y};
        }

        // What an input or an output holds, as the inspector's field shows it.
        std::string describe(const json& value)
        {
            if (value.is_null())
            {
                return {};
            }
            if (value.is_string())
            {
                return value.get<std::string>();
            }
            return value.dump();
        }

        // A literal typed in a field, or nothing when the text is not one.
        std::optional<json> parse_literal(const std::string& text)
        {
            json parsed = json::parse(text, nullptr, false);
            if (parsed.is_discarded())
            {
                return std::nullopt;
            }
            if (parsed.is_number())
            {
                return parsed;
            }
            if (parsed.is_array() && parsed.size() >= 2 && parsed.size() <= 4 &&
                std::all_of(parsed.begin(), parsed.end(), [](const json& component) { return component.is_number(); }))
            {
                return parsed;
            }
            return std::nullopt;
        }

        // The reference typed in a field, or nothing when it does not name a node of @p document.
        std::optional<material_graph_reference> parse_reference(const material_graph_document& document,
                                                                const std::string& text)
        {
            std::optional<material_graph_reference> reference = parse_material_graph_reference(json(text));
            if (!reference || document.node(reference->node) == nullptr)
            {
                return std::nullopt;
            }
            return reference;
        }

        // The node's one-line summary under its title: what its fields say.
        std::string summary(const json& node)
        {
            std::string type = node.value("type", std::string{});
            if (type == "parameter")
            {
                return node.value("value_type", std::string{"float"}) + " " + node.value("name", std::string{});
            }
            if (type == "texture")
            {
                std::string text = node.value("slot", std::string{});
                if (node.value("dimension", std::string{"2d"}) == "cube")
                {
                    text += " (cube)";
                }
                if (node.contains("keyword"))
                {
                    text += " " + node.value("keyword", std::string{});
                }
                return text;
            }
            if (type == "keyword_switch")
            {
                return node.value("keyword", std::string{});
            }
            if (type == "constant" && node.contains("value"))
            {
                return node["value"].dump();
            }
            return type;
        }

        // The graph's parameter default named @p name as a 0-1 colour, or @p fallback.
        assets::color
        default_color(const material_graph_document& document, const std::string& name, const assets::color& fallback)
        {
            for (const std::string& id : document.node_ids())
            {
                const json* node = document.node(id);
                if (node == nullptr || node->value("type", std::string{}) != "parameter" ||
                    node->value("name", std::string{}) != name || !node->contains("default"))
                {
                    continue;
                }
                const json& value = (*node)["default"];
                std::array<float, 4> components{1.0f, 1.0f, 1.0f, 1.0f};
                if (value.is_number())
                {
                    components = {value.get<float>(), value.get<float>(), value.get<float>(), 1.0f};
                }
                else if (value.is_array())
                {
                    for (std::size_t index = 0; index < std::min<std::size_t>(value.size(), 4); ++index)
                    {
                        components[index] = value[index].get<float>();
                    }
                }
                const auto channel = [](float component)
                { return static_cast<uint8_t>(std::lround(std::clamp(component, 0.0f, 1.0f) * 255.0f)); };
                return assets::color{
                    channel(components[0]), channel(components[1]), channel(components[2]), channel(components[3])};
            }
            return fallback;
        }

        // The graph's float parameter default named @p name, or @p fallback.
        float default_float(const material_graph_document& document, const std::string& name, float fallback)
        {
            for (const std::string& id : document.node_ids())
            {
                const json* node = document.node(id);
                if (node != nullptr && node->value("type", std::string{}) == "parameter" &&
                    node->value("name", std::string{}) == name && node->contains("default") &&
                    (*node)["default"].is_number())
                {
                    return (*node)["default"].get<float>();
                }
            }
            return fallback;
        }

        // The standard material's values the graph's parameters of the same names give, as the reference shows.
        void apply_standard_values(const material_graph_document& document, rendering_engine::material& material)
        {
            auto* standard = dynamic_cast<rendering_engine::standard_material*>(&material);
            if (standard == nullptr)
            {
                return;
            }
            standard->set_base_color(default_color(document, "base_color", assets::color{255, 255, 255, 255}));
            standard->set_metalness(default_float(document, "metalness", 0.0f));
            standard->set_roughness(default_float(document, "roughness", 1.0f));
            standard->set_occlusion_strength(default_float(document, "occlusion_strength", 1.0f));
            standard->set_emissive(default_color(document, "emissive", assets::color{0, 0, 0, 255}));
            standard->set_emissive_intensity(default_float(document, "emissive_intensity", 1.0f));
        }

        // The largest and the mean difference of a channel between two pictures of the same size.
        struct picture_difference
        {
            int largest{0};
            double mean{0.0};
            bool read{false};
        };

        picture_difference compare_pictures(rendering_engine::gpu::device& device,
                                            const rendering_engine::render_texture& a,
                                            const rendering_engine::render_texture& b)
        {
            namespace gpu = rendering_engine::gpu;
            gpu::texture_copy_region region{};
            region.width = k_preview_size;
            region.height = k_preview_size;
            const std::size_t size = gpu::texture_region_bytes(rendering_engine::render_texture::format, region);
            std::vector<uint8_t> first(size);
            std::vector<uint8_t> second(size);
            picture_difference difference;
            if (!device.read_texture(a.texture(), region, first.data(), size) ||
                !device.read_texture(b.texture(), region, second.data(), size))
            {
                return difference;
            }
            difference.read = true;
            double total = 0.0;
            for (std::size_t index = 0; index < size; ++index)
            {
                const int channel = std::abs(static_cast<int>(first[index]) - static_cast<int>(second[index]));
                difference.largest = std::max(difference.largest, channel);
                total += channel;
            }
            difference.mean = total / static_cast<double>(size);
            return difference;
        }

        // A stage at @p position with a sphere drawn with @p material and a camera rendering it into @p target.
        runtime::node_handle make_stage(runtime::scene& scene,
                                        rendering_engine::asset_cache& cache,
                                        const math::vec3& position,
                                        const std::shared_ptr<rendering_engine::material>& material,
                                        const std::shared_ptr<rendering_engine::render_texture>& target,
                                        const char* name)
        {
            runtime::node& stage = scene.create_node(name);
            stage.transform.set_position(position);

            runtime::node& sphere = scene.create_node("Material preview sphere", &stage);
            sphere.add_component(
                runtime::mesh_component{material, cache.get_or_create_mesh(assets::mesh_generators::sphere{})});

            runtime::node& camera = scene.create_node("Material preview camera", &stage);
            auto lens = std::make_unique<rendering_engine::perspective_camera>(0.6f, 1.0f, 0.05f, 12.0f);
            lens->set_target(target);
            camera.add_component<runtime::camera_component>(runtime::camera_component{std::move(lens)});
            const math::vec3 eye{-1.6f, -2.6f, 1.1f};
            camera.transform.set_position(position + eye);
            camera.transform.look_at(position);

            runtime::node& light = scene.create_node("Material preview light", &stage);
            auto point = std::make_unique<rendering_engine::point_light>();
            point->range = 12.0f;
            point->intensity = 24.0f;
            light.add_component<runtime::light_component>(runtime::light_component{std::move(point)});
            light.transform.set_position(position + math::vec3{-2.0f, -2.5f, 2.8f});
            return stage.handle();
        }

        void destroy_stage(runtime::node_handle& handle)
        {
            if (runtime::node* stage = handle.get(); stage != nullptr && stage->scene() != nullptr)
            {
                stage->set_active(false);
                stage->scene()->destroy_node(*stage);
            }
            handle = {};
        }
    } // namespace

    void editor_layer::open_material_graph(const std::string& path)
    {
        material_graph_state& state = m_material_graph;
        std::string error;
        if (state.document.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
            state.fields_for.clear();
        }
        else
        {
            state.message = error;
        }
        m_show.material_graph = true;
        ImGui::SetWindowFocus("###Material Graph");
    }

    void editor_layer::check_material_graph()
    {
        material_graph_state& state = m_material_graph;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label =
            state.document.path().empty() ? std::string{"untitled.matgraph.json"} : state.document.path();
        state.valid = state.document.generate(label, state.diagnostic).has_value();
    }

    void editor_layer::draw_material_graph_window()
    {
        if (!m_show.material_graph)
        {
            return;
        }
        material_graph_state& state = m_material_graph;
        if (state.document.graph().is_null())
        {
            state.document.reset();
        }
        check_material_graph();
        const std::string title =
            std::string{"Material Graph"} + (state.document.is_dirty() ? " *" : "") + "###Material Graph";
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 620.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.material_graph))
        {
            ImGui::End();
            return;
        }
        draw_material_graph_toolbar();
        const float side = 300.0f;
        if (ImGui::BeginChild("material_graph_canvas_area", ImVec2{-side, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_material_graph_canvas();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("material_graph_side", ImVec2{0.0f, 0.0f}))
        {
            draw_material_graph_preview();
            ImGui::Separator();
            draw_material_graph_inspector();
        }
        ImGui::EndChild();
        // A drag, or a dragged number, is one undo step.
        if (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            state.document.settle();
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

    void editor_layer::draw_material_graph_toolbar()
    {
        material_graph_state& state = m_material_graph;
        material_graph_document& document = state.document;
        if (ImGui::Button("New"))
        {
            document.reset();
            state.message = "new graph";
            state.fields_for.clear();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##graph_path", "shaders/<name>.matgraph.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_material_graph(state.path.data());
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
        if (state.valid)
        {
            ImGui::TextColored(ImVec4{0.5f, 0.9f, 0.5f, 1.0f}, "The graph generates.");
        }
        else
        {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.4f, 1.0f}, "%s", state.diagnostic.message.c_str());
        }
        if (!state.message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", state.message.c_str());
        }
    }

    void editor_layer::draw_material_graph_canvas()
    {
        material_graph_state& state = m_material_graph;
        material_graph_document& document = state.document;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 canvas_min = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("material_graph_canvas",
                               ImVec2{std::max(canvas_size.x, 1.0f), std::max(canvas_size.y, 1.0f)},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        const bool canvas_hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const math::vec2 origin{canvas_min.x + state.scroll.x, canvas_min.y + state.scroll.y};
        draw->PushClipRect(canvas_min, ImVec2{canvas_min.x + canvas_size.x, canvas_min.y + canvas_size.y}, true);

        // The canvas scrolls with a middle-button drag.
        if (canvas_hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
        {
            state.scroll.x += ImGui::GetIO().MouseDelta.x;
            state.scroll.y += ImGui::GetIO().MouseDelta.y;
        }

        const std::vector<std::string> ids = document.node_ids();
        // Where each node's value pin and each input pin are drawn, for the connections and the drags.
        struct pin
        {
            std::string node;
            std::string input;
            ImVec2 at;
        };
        std::vector<pin> outputs;
        std::vector<pin> inputs;
        float right = 0.0f;
        for (const std::string& id : ids)
        {
            const json* node = document.node(id);
            const material_graph_node_type* type =
                node != nullptr ? find_material_graph_node_type(node->value("type", std::string{})) : nullptr;
            const math::vec2 place = document.position(id) + origin;
            right = std::max(right, document.position(id).x + k_node_width);
            outputs.push_back({id, {}, ImVec2{place.x + k_node_width, place.y + k_title_height * 0.5f}});
            if (type != nullptr)
            {
                for (std::size_t index = 0; index < type->inputs.size(); ++index)
                {
                    inputs.push_back(
                        {id,
                         std::string{type->inputs[index]},
                         ImVec2{place.x,
                                place.y + k_title_height * 2.0f + (static_cast<float>(index) + 0.5f) * k_row_height}});
                }
            }
        }
        // The graph's outputs, one box at the right of the nodes.
        const math::vec2 output_box = math::vec2{right + 80.0f, 0.0f} + origin;
        const std::span<const std::string_view> graph_outputs = material_graph_outputs();
        for (std::size_t index = 0; index < graph_outputs.size(); ++index)
        {
            inputs.push_back(
                {{},
                 std::string{graph_outputs[index]},
                 ImVec2{output_box.x,
                        output_box.y + k_title_height + (static_cast<float>(index) + 0.5f) * k_row_height}});
        }

        const auto near = [&mouse](const ImVec2& at)
        {
            const float dx = mouse.x - at.x;
            const float dy = mouse.y - at.y;
            return dx * dx + dy * dy <= (k_pin_radius + 3.0f) * (k_pin_radius + 3.0f);
        };
        const auto value_pin = [&outputs](const std::string& id) -> const pin*
        {
            const auto found =
                std::find_if(outputs.begin(), outputs.end(), [&id](const pin& each) { return each.node == id; });
            return found != outputs.end() ? &*found : nullptr;
        };

        // The connections: from a node's value to each input, and to each output it drives.
        for (const pin& target : inputs)
        {
            const json value =
                target.node.empty() ? document.output(target.input) : document.input(target.node, target.input);
            const std::optional<material_graph_reference> reference = parse_material_graph_reference(value);
            const pin* source = reference ? value_pin(reference->node) : nullptr;
            if (source == nullptr)
            {
                continue;
            }
            const float bend = std::max(40.0f, std::abs(target.at.x - source->at.x) * 0.5f);
            draw->AddBezierCubic(source->at,
                                 ImVec2{source->at.x + bend, source->at.y},
                                 ImVec2{target.at.x - bend, target.at.y},
                                 target.at,
                                 IM_COL32(200, 200, 120, 255),
                                 2.0f);
        }

        const pin* hovered_output = nullptr;
        const pin* hovered_input = nullptr;
        for (const pin& each : outputs)
        {
            if (near(each.at))
            {
                hovered_output = &each;
            }
        }
        for (const pin& each : inputs)
        {
            if (near(each.at))
            {
                hovered_input = &each;
            }
        }

        // The nodes.
        std::string hovered_title;
        for (const std::string& id : ids)
        {
            const json* node = document.node(id);
            if (node == nullptr)
            {
                continue;
            }
            const material_graph_node_type* type = find_material_graph_node_type(node->value("type", std::string{}));
            const std::size_t rows = type != nullptr ? type->inputs.size() : 0;
            const math::vec2 place = document.position(id) + origin;
            const ImVec2 min = to_imgui(place);
            const ImVec2 max{place.x + k_node_width,
                             place.y + k_title_height * 2.0f + static_cast<float>(rows) * k_row_height + 4.0f};
            const bool faulty = state.diagnostic.node == id;
            const bool selected = document.selection() == id;
            draw->AddRectFilled(min, max, IM_COL32(45, 48, 55, 240), 4.0f);
            draw->AddRectFilled(min, ImVec2{max.x, min.y + k_title_height}, IM_COL32(70, 80, 110, 255), 4.0f);
            draw->AddRect(min,
                          max,
                          faulty ? IM_COL32(255, 80, 70, 255)
                                 : (selected ? IM_COL32(255, 210, 90, 255) : IM_COL32(20, 20, 24, 255)),
                          4.0f,
                          0,
                          faulty || selected ? 2.0f : 1.0f);
            draw->AddText(ImVec2{min.x + 6.0f, min.y + 4.0f}, IM_COL32(240, 240, 240, 255), id.c_str());
            draw->AddText(ImVec2{min.x + 6.0f, min.y + k_title_height + 2.0f},
                          IM_COL32(170, 175, 185, 255),
                          summary(*node).c_str());
            draw->AddCircleFilled(
                ImVec2{max.x, min.y + k_title_height * 0.5f}, k_pin_radius, IM_COL32(200, 200, 120, 255));
            if (type != nullptr)
            {
                for (std::size_t index = 0; index < rows; ++index)
                {
                    const ImVec2 at{min.x,
                                    min.y + k_title_height * 2.0f + (static_cast<float>(index) + 0.5f) * k_row_height};
                    const json value = document.input(id, type->inputs[index]);
                    const bool required = index < type->required_inputs;
                    draw->AddCircleFilled(at,
                                          k_pin_radius,
                                          value.is_null()
                                              ? (required ? IM_COL32(200, 90, 80, 255) : IM_COL32(110, 110, 110, 255))
                                              : IM_COL32(200, 200, 120, 255));
                    std::string label{type->inputs[index]};
                    if (!value.is_null() && !value.is_string())
                    {
                        label += " = " + value.dump();
                    }
                    else if (value.is_string() && value.get<std::string>().find('.') != std::string::npos)
                    {
                        label += " ." + value.get<std::string>().substr(value.get<std::string>().find('.') + 1);
                    }
                    draw->AddText(ImVec2{at.x + 10.0f, at.y - 7.0f}, IM_COL32(220, 220, 220, 255), label.c_str());
                }
            }
            if (faulty)
            {
                draw->AddText(
                    ImVec2{min.x, max.y + 2.0f}, IM_COL32(255, 110, 100, 255), state.diagnostic.message.c_str());
            }
            const bool on_title = mouse.x >= min.x && mouse.x <= max.x - k_pin_radius * 2.0f && mouse.y >= min.y &&
                                  mouse.y <= min.y + k_title_height;
            if (on_title)
            {
                hovered_title = id;
            }
        }

        // The outputs' box.
        {
            const ImVec2 min = to_imgui(output_box);
            const ImVec2 max{output_box.x + 160.0f,
                             output_box.y + k_title_height + static_cast<float>(graph_outputs.size()) * k_row_height +
                                 4.0f};
            draw->AddRectFilled(min, max, IM_COL32(45, 48, 55, 240), 4.0f);
            draw->AddRectFilled(min, ImVec2{max.x, min.y + k_title_height}, IM_COL32(110, 70, 70, 255), 4.0f);
            draw->AddText(ImVec2{min.x + 6.0f, min.y + 4.0f}, IM_COL32(240, 240, 240, 255), "Output");
            for (std::size_t index = 0; index < graph_outputs.size(); ++index)
            {
                const ImVec2 at{min.x, min.y + k_title_height + (static_cast<float>(index) + 0.5f) * k_row_height};
                const json value = document.output(graph_outputs[index]);
                const bool faulty = state.diagnostic.output == graph_outputs[index];
                draw->AddCircleFilled(
                    at, k_pin_radius, value.is_null() ? IM_COL32(110, 110, 110, 255) : IM_COL32(200, 200, 120, 255));
                std::string label{graph_outputs[index]};
                if (!value.is_null() && !value.is_string())
                {
                    label += " = " + value.dump();
                }
                draw->AddText(ImVec2{at.x + 10.0f, at.y - 7.0f},
                              faulty ? IM_COL32(255, 110, 100, 255) : IM_COL32(220, 220, 220, 255),
                              label.c_str());
            }
        }

        // Clicks and drags.
        if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            if (hovered_output != nullptr)
            {
                state.link_from = hovered_output->node;
            }
            else if (hovered_input != nullptr)
            {
                state.link_to = hovered_input->node;
                state.link_input = hovered_input->input;
            }
            else if (!hovered_title.empty())
            {
                document.select(hovered_title);
                state.dragging = hovered_title;
                state.drag_origin = document.position(hovered_title);
            }
            else
            {
                document.select({});
            }
        }
        if (!state.dragging.empty() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
        {
            const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            (void)document.move_node(state.dragging, state.drag_origin + math::vec2{delta.x, delta.y});
        }
        if (!state.link_from.empty())
        {
            const pin* source = value_pin(state.link_from);
            if (source != nullptr)
            {
                draw->AddLine(source->at, mouse, IM_COL32(255, 230, 140, 255), 2.0f);
            }
        }
        if (!state.link_to.empty() || !state.link_input.empty())
        {
            const auto target = std::find_if(inputs.begin(),
                                             inputs.end(),
                                             [&state](const pin& each)
                                             { return each.node == state.link_to && each.input == state.link_input; });
            if (target != inputs.end())
            {
                draw->AddLine(target->at, mouse, IM_COL32(255, 230, 140, 255), 2.0f);
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            const auto connect = [&document](const std::string& node, const std::string& input, const std::string& from)
            {
                if (node.empty())
                {
                    (void)document.connect_output(input, material_graph_reference{from, {}});
                }
                else
                {
                    (void)document.connect(node, input, material_graph_reference{from, {}});
                }
            };
            if (!state.link_from.empty() && hovered_input != nullptr)
            {
                connect(hovered_input->node, hovered_input->input, state.link_from);
            }
            else if (!state.link_input.empty() && hovered_output != nullptr)
            {
                connect(state.link_to, state.link_input, hovered_output->node);
            }
            state.link_from.clear();
            state.link_to.clear();
            state.link_input.clear();
            state.dragging.clear();
        }

        // A right click disconnects an input, or adds a node where it was clicked.
        if (canvas_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            !ImGui::IsMouseDragging(ImGuiMouseButton_Right))
        {
            if (hovered_input != nullptr)
            {
                if (hovered_input->node.empty())
                {
                    (void)document.clear_output(hovered_input->input);
                }
                else
                {
                    (void)document.clear_input(hovered_input->node, hovered_input->input);
                }
            }
            else
            {
                state.add_at = math::vec2{mouse.x, mouse.y} - origin;
                ImGui::OpenPopup("material_graph_add");
            }
        }
        if (ImGui::BeginPopup("material_graph_add"))
        {
            std::string_view category;
            bool open = false;
            for (const material_graph_node_type& type : material_graph_node_types())
            {
                if (type.category != category)
                {
                    if (open)
                    {
                        ImGui::EndMenu();
                    }
                    category = type.category;
                    open = ImGui::BeginMenu(std::string{category}.c_str());
                }
                if (open && ImGui::MenuItem(std::string{type.name}.c_str()))
                {
                    (void)document.add_node(type.name, state.add_at);
                    document.settle();
                }
            }
            if (open)
            {
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
        if (canvas_hovered && ImGui::IsKeyPressed(ImGuiKey_Delete) && !document.selection().empty())
        {
            (void)document.remove_node(std::string{document.selection()});
            document.settle();
        }
        draw->PopClipRect();
    }

    void editor_layer::draw_material_graph_inspector()
    {
        material_graph_state& state = m_material_graph;
        material_graph_document& document = state.document;
        const std::string selected = document.selection();
        if (state.fields_for != selected || state.fields_revision != document.revision())
        {
            fill(state.node_id, selected);
            fill(state.name, document.name());
            state.fields_for = selected;
            state.fields_revision = document.revision();
        }
        // A text field that applies its text on Enter; true once applied.
        const auto edit_text = [](const char* label, const std::string& current, std::string& typed)
        {
            std::array<char, 256> buffer{};
            std::snprintf(buffer.data(), buffer.size(), "%s", current.c_str());
            ImGui::SetNextItemWidth(-90.0f);
            if (ImGui::InputText(label, buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                typed = buffer.data();
                return true;
            }
            return false;
        };
        // A value typed for an input or an output: a literal, a node's value, or nothing to clear it.
        const auto apply_value =
            [&document](const std::string& typed, const auto& set_literal, const auto& set_reference, const auto& clear)
        {
            if (typed.empty())
            {
                clear();
            }
            else if (const std::optional<json> literal = parse_literal(typed))
            {
                set_literal(*literal);
            }
            else if (const std::optional<material_graph_reference> reference = parse_reference(document, typed))
            {
                set_reference(*reference);
            }
            document.settle();
        };

        if (selected.empty())
        {
            ImGui::TextUnformatted("Graph");
            ImGui::SetNextItemWidth(-90.0f);
            if (ImGui::InputText("name", state.name.data(), state.name.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (!document.set_name(state.name.data()))
                {
                    state.message = "a graph's name is an identifier";
                }
                document.settle();
            }
            ImGui::TextDisabled("Outputs: a node's value (id or id.rgb), a number or [x, y, z]");
            for (const std::string_view output : material_graph_outputs())
            {
                std::string typed;
                const std::string name{output};
                if (edit_text(name.c_str(), describe(document.output(output)), typed))
                {
                    apply_value(
                        typed,
                        [&](const json& literal) { (void)document.set_output_literal(output, literal); },
                        [&](const material_graph_reference& reference)
                        { (void)document.connect_output(output, reference); },
                        [&] { (void)document.clear_output(output); });
                }
            }
            return;
        }

        const json* node = document.node(selected);
        if (node == nullptr)
        {
            return;
        }
        const std::string type_name = node->value("type", std::string{});
        ImGui::Text("Node: %s", type_name.c_str());
        ImGui::SetNextItemWidth(-90.0f);
        if (ImGui::InputText("id", state.node_id.data(), state.node_id.size(), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            std::string error;
            if (!document.rename_node(selected, state.node_id.data(), error))
            {
                state.message = error;
            }
            document.settle();
        }
        const material_graph_node_type* type = find_material_graph_node_type(type_name);
        if (type == nullptr)
        {
            return;
        }
        for (const material_graph_field& field : type->fields)
        {
            const std::string name{field.name};
            const json current = node->contains(name) ? (*node)[name] : json{};
            if (field.kind == material_graph_field_kind::choice)
            {
                const std::string chosen =
                    current.is_string() ? current.get<std::string>() : std::string{field.choices[0]};
                ImGui::SetNextItemWidth(-90.0f);
                if (ImGui::BeginCombo(name.c_str(), chosen.c_str()))
                {
                    for (const std::string_view choice : field.choices)
                    {
                        if (ImGui::Selectable(std::string{choice}.c_str(), choice == chosen))
                        {
                            (void)document.set_field(selected, field.name, std::string{choice});
                            document.settle();
                        }
                    }
                    ImGui::EndCombo();
                }
                continue;
            }
            std::string typed;
            if (!edit_text(name.c_str(), describe(current), typed))
            {
                continue;
            }
            if (typed.empty() && !field.required)
            {
                (void)document.clear_field(selected, field.name);
            }
            else if (field.kind == material_graph_field_kind::literal)
            {
                if (const std::optional<json> literal = parse_literal(typed))
                {
                    (void)document.set_field(selected, field.name, *literal);
                }
                else
                {
                    state.message = "'" + typed + "' is not a number or an array of 2 to 4";
                }
            }
            else
            {
                (void)document.set_field(selected, field.name, typed);
            }
            document.settle();
        }
        if (!type->inputs.empty())
        {
            ImGui::TextDisabled("Inputs: a node's value (id or id.rgb), a number or [x, y, z]");
        }
        for (const std::string_view input : type->inputs)
        {
            std::string typed;
            const std::string name{input};
            if (edit_text(name.c_str(), describe(document.input(selected, input)), typed))
            {
                apply_value(
                    typed,
                    [&](const json& literal) { (void)document.set_input_literal(selected, input, literal); },
                    [&](const material_graph_reference& reference)
                    {
                        if (!document.connect(selected, input, reference))
                        {
                            state.message = "'" + typed;
                            state.message += "' cannot feed " + name;
                            state.message += ": it reads this node";
                        }
                    },
                    [&] { (void)document.clear_input(selected, input); });
            }
        }
        if (ImGui::Button("Delete node"))
        {
            (void)document.remove_node(selected);
            document.settle();
        }
    }

    void editor_layer::draw_material_graph_preview()
    {
        material_graph_state& state = m_material_graph;
        material_graph_preview& preview = state.preview;
        ImGui::Checkbox("Compare with the standard material", &preview.compare);
        if (m_scene_view.scene == nullptr)
        {
            ImGui::TextDisabled("The preview runs in the standalone editor.");
            return;
        }
        const float side = std::min(ImGui::GetContentRegionAvail().x / (preview.compare ? 2.0f : 1.0f) - 4.0f, 260.0f);
        const auto show = [this, side](const std::shared_ptr<rendering_engine::render_texture>& target)
        {
            const rendering_engine::gpu::overlay_texture shown =
                target != nullptr ? show_texture(target->texture()) : rendering_engine::gpu::overlay_texture{};
            if (shown.id != 0)
            {
                ImGui::Image(static_cast<ImTextureID>(shown.id), ImVec2{side, side});
            }
            else
            {
                ImGui::Dummy(ImVec2{side, side});
            }
        };
        show(preview.target);
        if (preview.compare)
        {
            ImGui::SameLine();
            show(preview.reference_target);
        }
        if (!preview.problem.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.7f, 0.4f, 1.0f}, "%s", preview.problem.c_str());
        }
    }

    void editor_layer::release_material_graph_preview()
    {
        material_graph_preview& preview = m_material_graph.preview;
        destroy_stage(preview.stage);
        destroy_stage(preview.reference_stage);
        preview.target.reset();
        preview.reference_target.reset();
        // The materials go with the stages' meshes, which hold them until their destroy has run.
        preview.material.reset();
        preview.reference.reset();
    }

    void editor_layer::update_material_graph_preview()
    {
        material_graph_state& state = m_material_graph;
        material_graph_preview& preview = state.preview;
        runtime::scene* scene = m_scene_view.scene;
        if (!m_show.material_graph && m_material_graph_rehearsal_frame < 0)
        {
            if (preview.stage.get() != nullptr || preview.reference_stage.get() != nullptr)
            {
                release_material_graph_preview();
            }
            return;
        }
        if (scene == nullptr || m_engine->renderer == nullptr || m_engine->assets == nullptr ||
            m_engine->gpu == nullptr)
        {
            return;
        }
        if (state.document.graph().is_null())
        {
            state.document.reset();
        }
        check_material_graph();
        rendering_engine::material_library& materials = m_engine->renderer->materials();

        // Each edit that generates is written over the preview's file, renamed so the hot reload never reads it
        // half written.
        if (state.valid && (!preview.written || preview.written_revision != state.document.revision()))
        {
            if (preview.directory.empty())
            {
                preview.directory = std::filesystem::temp_directory_path() /
                                    ("alpha_editor_preview_" +
                                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
                std::error_code error;
                std::filesystem::create_directories(preview.directory / "shaders" / "editor_preview", error);
                core::default_vfs().mount_directory(preview.directory);
            }
            json graph = state.document.graph();
            graph["name"] = k_preview_name;
            const std::filesystem::path file = preview.directory / "shaders" / k_preview_graph;
            const std::filesystem::path written = file.string() + ".write";
            {
                std::ofstream out{written, std::ios::binary | std::ios::trunc};
                out << graph.dump(4) << "\n";
            }
            std::error_code error;
            std::filesystem::rename(written, file, error);
            if (error)
            {
                preview.problem = "the preview's graph could not be written: " + error.message();
            }
            preview.written = true;
            preview.written_revision = state.document.revision();
            if (preview.reference != nullptr)
            {
                apply_standard_values(state.document, *preview.reference);
            }
            if (preview.graph == nullptr)
            {
                preview.graph = materials.register_graph(k_preview_graph);
                preview.problem = preview.graph == nullptr ? "the preview did not register: see the console" : "";
            }
        }
        if (preview.graph == nullptr)
        {
            return;
        }
        if (preview.material == nullptr)
        {
            preview.material = materials.create_shared_material(preview.graph->name());
        }
        if (preview.material != nullptr && preview.stage.get() == nullptr)
        {
            preview.target =
                std::make_shared<rendering_engine::render_texture>(*m_engine->gpu, k_preview_size, k_preview_size);
            preview.stage = make_stage(*scene,
                                       *m_engine->assets,
                                       k_stage_position,
                                       preview.material,
                                       preview.target,
                                       "Material preview stage");
        }
        if (preview.compare && preview.reference_stage.get() == nullptr)
        {
            preview.reference = materials.create_shared_material("standard");
            if (preview.reference != nullptr)
            {
                apply_standard_values(state.document, *preview.reference);
                preview.reference_target =
                    std::make_shared<rendering_engine::render_texture>(*m_engine->gpu, k_preview_size, k_preview_size);
                preview.reference_stage = make_stage(*scene,
                                                     *m_engine->assets,
                                                     k_stage_position + k_reference_offset,
                                                     preview.reference,
                                                     preview.reference_target,
                                                     "Material preview reference stage");
            }
        }
        else if (!preview.compare && preview.reference_stage.get() != nullptr)
        {
            destroy_stage(preview.reference_stage);
            preview.reference_target.reset();
            preview.reference.reset();
        }
    }

    void editor_layer::rehearse_material_graph()
    {
        if (m_material_graph_rehearsal_frame < 0)
        {
            return;
        }
        material_graph_state& state = m_material_graph;
        material_graph_document& document = state.document;
        material_graph_preview& preview = state.preview;
        // The rehearsal's steps, each waiting for the one before: build, look, edit a default, look, undo it, look,
        // save.
        enum step : int
        {
            build = 0,
            settle_built,
            edit_default,
            settle_edited,
            undo_default,
            settle_undone,
            save,
            done,
        };
        int& phase = state.rehearsal_phase;
        int& waited = state.rehearsal_waited;
        int& settling = state.rehearsal_settling;
        if (phase == done || ++m_material_graph_rehearsal_frame < 30)
        {
            return;
        }
        const auto fail = [&phase](const std::string& why)
        {
            LOG_ERR("editor: material graph rehearsal: %s", why.c_str());
            phase = done;
        };
        const auto next = [&](int to)
        {
            phase = to;
            waited = 0;
            settling = 0;
        };
        const auto roughness = [&preview]() -> float
        {
            const std::optional<core::math::vec4> value =
                preview.material != nullptr ? preview.material->parameter("roughness") : std::nullopt;
            return value.has_value() ? value->x : -1.0f;
        };
        const auto look = [&](const char* when)
        {
            const picture_difference difference =
                compare_pictures(*m_engine->gpu, *preview.target, *preview.reference_target);
            if (!difference.read)
            {
                fail(std::string{"the preview could not be read back "} + when);
                return false;
            }
            LOG_INF("editor: material graph rehearsal: %s, the preview and the standard material differ by at most %d "
                    "and by %.3f on average in a channel",
                    when,
                    difference.largest,
                    difference.mean);
            if (difference.largest > 4 || difference.mean > 0.25)
            {
                fail(std::string{"the preview does not reproduce the standard material "} + when);
                return false;
            }
            return true;
        };
        // Waits until the preview draws the document as it is with the preview's material holding @p value as its
        // roughness (a negative one for any value, but a roughness it has), then lets it settle; true once it has.
        const auto wait_for = [&](float value, const char* what)
        {
            const bool drawn = preview.material != nullptr && preview.stage.get() != nullptr &&
                               preview.reference_stage.get() != nullptr &&
                               preview.written_revision == document.revision() &&
                               (value < 0.0f ? roughness() >= 0.0f : std::abs(roughness() - value) <= 1e-6f);
            if (!drawn)
            {
                if (++waited > k_edit_timeout_frames)
                {
                    fail(std::string{"the preview never "} + what);
                }
                return false;
            }
            if (settling == 0)
            {
                LOG_INF("editor: material graph rehearsal: the preview %s", what);
            }
            return ++settling >= k_settle_frames;
        };
        switch (phase)
        {
        case build:
            LOG_INF("editor: material graph rehearsal: build the standard material as a graph from an empty one");
            m_show.material_graph = true;
            document.reset("rehearsal_standard");
            preview.compare = true;
            build_standard_material_graph(document);
            check_material_graph();
            if (!state.valid)
            {
                fail("the graph built does not generate: " + state.diagnostic.message);
                return;
            }
            next(settle_built);
            return;
        case settle_built:
            if (wait_for(-1.0f, "drew the graph") && look("as built"))
            {
                next(edit_default);
            }
            return;
        case edit_default:
            LOG_INF("editor: material graph rehearsal: change the roughness's default to 0.5");
            (void)document.set_field("roughness", "default", 0.5);
            document.settle();
            next(settle_edited);
            return;
        case settle_edited:
            if (wait_for(0.5f, "took the edited default") && look("with the roughness's default edited"))
            {
                next(undo_default);
            }
            return;
        case undo_default:
            LOG_INF("editor: material graph rehearsal: undo the edit");
            document.undo();
            next(settle_undone);
            return;
        case settle_undone:
            if (wait_for(1.0f, "went back to the default") && look("with the edit undone"))
            {
                next(save);
            }
            return;
        case save:
        {
            phase = done;
            const std::optional<std::string> target =
                core::os::environment_variable("ALPHAENGINE_EDITOR_MATERIAL_GRAPH_REHEARSAL");
            if (!target.has_value() || target->empty())
            {
                fail("no file to save the graph to");
                return;
            }
            std::string error;
            if (!document.save_as(*target, error))
            {
                fail(error);
                return;
            }
            // The engine reads the saved file as it is: it generates the shader of the engine's own graph of the
            // standard material.
            std::string saved;
            if (!core::default_vfs().read_text_file(core::os::utf8_path(*target), saved, &error))
            {
                fail("the saved graph could not be read back: " + error);
                return;
            }
            const std::string label = "consumer/standard.matgraph.json";
            const std::optional<assets::material_graph_shader> loaded =
                assets::generate_material_graph(saved, label, error);
            if (!loaded)
            {
                fail("the engine does not load the saved graph: " + error);
                return;
            }
            const std::filesystem::path reference_path = std::filesystem::path{ALPHAEDITOR_ENGINE_SOURCE_DIR} /
                                                         "tests" / "consumer" / "native_game" / "content" / "shaders" /
                                                         "consumer" / "standard.matgraph.json";
            std::string reference_text;
            if (core::default_vfs().read_text_file(reference_path, reference_text, &error))
            {
                const std::optional<assets::material_graph_shader> reference =
                    assets::generate_material_graph(reference_text, label, error);
                if (!reference || reference->source != loaded->source)
                {
                    fail("the saved graph does not generate the shader of the engine's standard material graph");
                    return;
                }
                LOG_INF("editor: material graph rehearsal: the saved graph generates the shader of the engine's "
                        "standard material graph");
            }
            LOG_INF("editor: material graph rehearsal: saved %s, which the engine loads (%zu parameters, %zu texture "
                    "slots)",
                    target->c_str(),
                    loaded->parameters.size(),
                    loaded->textures.size());
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
