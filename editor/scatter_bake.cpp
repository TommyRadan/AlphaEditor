// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/scatter_bake.hpp>

#include <typeindex>
#include <typeinfo>
#include <utility>

#include <core/os/os.hpp>
#include <editor/scene_commands.hpp>
#include <runtime/components/scatter_component.hpp>
#include <runtime/engine_services.hpp>
#include <runtime/node.hpp>

namespace editor
{
    namespace
    {
        // @p name with every character but a letter, a digit, '-' and '_' made '_'; @p fallback when empty.
        std::string file_name_part(std::string_view name, std::string_view fallback)
        {
            if (name.empty())
            {
                return std::string{fallback};
            }
            std::string part;
            part.reserve(name.size());
            for (const char c : name)
            {
                const bool kept =
                    (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
                part.push_back(kept ? c : '_');
            }
            return part;
        }

        property_target baked_field()
        {
            return property_target::of_component(std::type_index{typeid(runtime::scatter_component)}, "baked");
        }

        std::string node_label(const runtime::node& owner)
        {
            const std::string_view name = owner.name().view();
            return name.empty() ? std::string{"node"} : std::string{name};
        }

        // A command shown under a label of its own, doing what @p inner does.
        class labelled_command final : public command
        {
        public:
            labelled_command(std::string label, std::unique_ptr<command> inner)
                : m_label{std::move(label)}, m_inner{std::move(inner)}
            {
            }

            std::string label() const override
            {
                return m_label;
            }

            bool apply() override
            {
                return m_inner->apply();
            }

            bool revert() override
            {
                return m_inner->revert();
            }

        private:
            std::string m_label;
            std::unique_ptr<command> m_inner;
        };
    } // namespace

    std::string
    scatter_bake_path(const std::filesystem::path& scene_file, std::string_view scene_name, std::string_view node_name)
    {
        const std::string file =
            file_name_part(scene_name, "scene") + "." + file_name_part(node_name, "scatter") + ".scatter";
        const std::filesystem::path directory = scene_file.parent_path();
        return directory.empty() ? file : core::os::generic_path_to_utf8(directory / core::os::utf8_path(file));
    }

    scatter_bake_result bake_scatter(runtime::node& owner, const std::string& path)
    {
        scatter_bake_result result;
        runtime::scatter_component* scatter = owner.get_component<runtime::scatter_component>();
        if (scatter == nullptr)
        {
            result.error = "the node has no scatter component";
            return result;
        }
        const std::string before = scatter->baked_reference();
        if (!scatter->bake(path, &result.error))
        {
            return result;
        }
        // The bake drew the file at once; the component goes back to what
        // it drew before, so the command's apply is the change the history
        // records.
        if (!scatter->set_baked(before, runtime::services_of(owner)))
        {
            scatter->set_baked({}, nullptr);
        }
        result.edit = std::make_unique<labelled_command>(
            "Bake " + node_label(owner),
            make_property_command(owner, baked_field(), runtime::field_value{before}, runtime::field_value{path}));
        return result;
    }

    std::unique_ptr<command> make_clear_scatter_bake_command(runtime::node& owner)
    {
        const runtime::scatter_component* scatter = owner.get_component<runtime::scatter_component>();
        if (scatter == nullptr || !scatter->baked())
        {
            return nullptr;
        }
        return std::make_unique<labelled_command>(
            "Clear bake of " + node_label(owner),
            make_property_command(owner,
                                  baked_field(),
                                  runtime::field_value{scatter->baked_reference()},
                                  runtime::field_value{std::string{}}));
    }

    std::string describe_scatter_state(const runtime::scatter_component& scatter)
    {
        if (scatter.baked())
        {
            return "baked: draws " + scatter.baked_reference();
        }
        return "live: evaluates its rule (preview)";
    }
} // namespace editor
