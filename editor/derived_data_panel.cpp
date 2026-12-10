// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file derived_data_panel.cpp
 * @brief The Derived Data panel: the derived data cache's stores, its
 *        hits and misses since the panel's last Reset, the local store's
 *        size, and Trim.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <chrono>
#include <cmath>
#include <optional>
#include <string>

#include <imgui.h>

#include <assets/derived_data_cache.hpp>
#include <core/log.hpp>
#include <editor/derived_data_stats.hpp>
#include <runtime/engine.hpp>

namespace editor
{
    namespace
    {
        // How often the local store's size, a walk of its files, is measured again while the panel shows.
        constexpr std::chrono::seconds size_interval{5};

        void count_row(const char* name, std::size_t count, const char* tooltip)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", tooltip);
            }
            ImGui::TableNextColumn();
            ImGui::Text("%zu", count);
        }

        void store_row(const char* name, const std::string& path)
        {
            ImGui::TextUnformatted(name);
            ImGui::SameLine(110.0f);
            if (path.empty())
            {
                ImGui::TextDisabled("none");
            }
            else
            {
                ImGui::TextWrapped("%s", path.c_str());
            }
        }
    } // namespace

    // The cache counts from the engine's start; the panel subtracts the counts its Reset read. Measuring the local
    // store walks its files, so the size is measured when the panel opens, every few seconds while it shows, after a
    // trim and on Refresh, not every frame.
    void editor_layer::draw_derived_data_window()
    {
        if (!m_show.derived_data)
        {
            m_derived_data.local_bytes.reset();
            return;
        }
        ImGui::SetNextWindowSize(ImVec2{380.0f, 0.0f}, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Derived Data", &m_show.derived_data))
        {
            assets::derived_data_cache* cache = m_engine->derived_data.get();
            if (cache == nullptr)
            {
                ImGui::TextWrapped("No derived data cache: the engine keeps one in tools builds over loose content, "
                                   "where there is a local store (ALPHAENGINE_DDC, or the user's cache directory).");
                ImGui::End();
                return;
            }

            ImGui::SeparatorText("Stores");
            store_row("Local", cache->local().string());
            store_row("Shared", cache->shared().string());

            ImGui::SeparatorText("Lookups");
            const derived_data_counts counts = counts_since(read_counts(*cache), m_derived_data.baseline);
            if (ImGui::BeginTable("derived_data_counts", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
            {
                count_row("Hits", counts.hits, "Gets answered from either store");
                count_row("  local", local_hits(counts), "Hits the local store answered");
                count_row("  shared", counts.shared_hits, "Hits the shared store answered, copied into the local one");
                count_row("Misses", counts.misses, "Gets neither store could answer: made again and stored");
                ImGui::EndTable();
            }
            if (const std::optional<double> rate = hit_rate(counts))
            {
                ImGui::ProgressBar(static_cast<float>(*rate),
                                   ImVec2{-1.0f, 0.0f},
                                   (std::to_string(std::lround(*rate * 100.0)) + "% hit").c_str());
            }
            else
            {
                ImGui::TextDisabled("no lookups yet");
            }
            if (ImGui::Button("Reset counts"))
            {
                m_derived_data.baseline = read_counts(*cache);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Count the lookups from now on");
            }

            ImGui::SeparatorText("Local store");
            const auto now = std::chrono::steady_clock::now();
            if (!m_derived_data.local_bytes || now - m_derived_data.measured_at >= size_interval)
            {
                m_derived_data.local_bytes = cache->local_size();
                m_derived_data.measured_at = now;
            }
            ImGui::Text("Size: %s", format_bytes(*m_derived_data.local_bytes).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Refresh"))
            {
                m_derived_data.local_bytes.reset();
            }
            if (ImGui::Button("Trim"))
            {
                const assets::derived_data_trim trimmed = cache->trim();
                m_derived_data.last_trim = "Removed " + std::to_string(trimmed.removed) + " entries, " +
                                           format_bytes(trimmed.kept_bytes) + " kept";
                m_derived_data.local_bytes = trimmed.kept_bytes;
                m_derived_data.measured_at = now;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Delete the local entries used longest ago until the store is within its limit");
            }
            if (!m_derived_data.last_trim.empty())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", m_derived_data.last_trim.c_str());
            }
        }
        ImGui::End();
    }

    void editor_layer::rehearse_derived_data()
    {
        derived_data_state& state = m_derived_data;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        if (state.rehearsal_frame == 10)
        {
            m_show.derived_data = true;
        }
        if (state.rehearsal_frame != 60)
        {
            return;
        }
        const assets::derived_data_cache* cache = m_engine->derived_data.get();
        if (cache == nullptr)
        {
            LOG_ERR("editor: derived data rehearsal: the engine has no derived data cache");
            return;
        }
        const derived_data_counts counts = counts_since(read_counts(*cache), state.baseline);
        LOG_INF("editor: derived data rehearsal: local store %s, shared store %s: %zu hits (%zu local, %zu shared), "
                "%zu misses, %s",
                cache->local().string().c_str(),
                cache->shared().empty() ? "none" : cache->shared().string().c_str(),
                counts.hits,
                local_hits(counts),
                counts.shared_hits,
                counts.misses,
                state.local_bytes ? format_bytes(*state.local_bytes).c_str() : "size not measured");
        if (lookups(counts) == 0)
        {
            LOG_ERR("editor: derived data rehearsal: the project's loads made no lookup in the derived data cache");
        }
        if (!state.local_bytes)
        {
            LOG_ERR("editor: derived data rehearsal: the panel did not measure the local store");
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
