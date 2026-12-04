// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/rebuild_plan.hpp>

#include <cctype>
#include <regex>
#include <system_error>
#include <utility>

#include <core/os/os.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string utf8(const fs::path& path)
        {
            return core::os::path_to_utf8(path);
        }

        // Whether a module_libraries entry is a bare name, which the application looks for in its directories.
        bool is_bare_name(std::string_view name)
        {
            const fs::path path = core::os::utf8_path(name);
            return !path.has_parent_path() && !path.has_extension();
        }

        fs::path absolute_normal(const fs::path& path)
        {
            std::error_code ignored;
            const fs::path absolute = fs::absolute(path, ignored);
            return (absolute.empty() ? path : absolute).lexically_normal();
        }

        int to_int(const std::string& text)
        {
            return text.empty() ? 0 : std::stoi(text);
        }

        diagnostic_severity severity_of(const std::string& word)
        {
            if (word == "warning")
            {
                return diagnostic_severity::warning;
            }
            if (word == "note")
            {
                return diagnostic_severity::note;
            }
            return diagnostic_severity::error;
        }
    } // namespace

    fs::path development_build_directory(const fs::path& cmake_project, const std::string& configuration)
    {
        std::string folder = "editor-";
        for (const char character : configuration)
        {
            folder.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        }
        return absolute_normal(cmake_project / "build" / folder);
    }

    std::string library_file_name(std::string_view name)
    {
#if defined(_WIN32)
        return std::string{name} + ".dll";
#elif defined(__APPLE__)
        return std::string{name} + ".dylib";
#else
        return std::string{name} + ".so";
#endif
    }

    std::string library_target(std::string_view name)
    {
        if (is_bare_name(name))
        {
            return std::string{name};
        }
        return utf8(core::os::utf8_path(name).stem());
    }

    fs::path
    loaded_library_file(const fs::path& project_file, std::string_view name, const fs::path& executable_directory)
    {
        const fs::path project_directory = absolute_normal(project_file).parent_path();
        if (!is_bare_name(name))
        {
            return absolute_normal(project_directory / core::os::utf8_path(name));
        }
        const std::string file = library_file_name(name);
        std::error_code ignored;
        if (!executable_directory.empty() && fs::is_regular_file(executable_directory / file, ignored))
        {
            return absolute_normal(executable_directory / file);
        }
        return project_directory / file;
    }

    std::optional<build_plan> plan_rebuild(const rebuild_request& request, const build_tools& tools, std::string& error)
    {
        if (request.module_libraries.empty())
        {
            error = "the project names no game module library to rebuild";
            return std::nullopt;
        }
        const fs::path project = absolute_normal(request.project);
        std::optional<fs::path> cmake_project = request.cmake_project.empty()
                                                    ? find_cmake_project(project.parent_path())
                                                    : std::optional<fs::path>{absolute_normal(request.cmake_project)};
        std::error_code ignored;
        if (!cmake_project.has_value() || !fs::is_regular_file(*cmake_project / "CMakeLists.txt", ignored))
        {
            error = "no CMake project above " + utf8(project.parent_path()) + " builds the game's code; name one";
            return std::nullopt;
        }

        build_plan plan;
        plan.kind = game_kind::native;
        plan.name = utf8(project.parent_path().filename());
        const fs::path build = development_build_directory(*cmake_project, request.configuration);

        // Configured once: a later rebuild only builds, which is what keeps it quick.
        if (!fs::is_regular_file(build / "CMakeCache.txt", ignored))
        {
            build_step configure;
            configure.title = "Configure " + utf8(*cmake_project) + " (" + request.configuration + ")";
            configure.command.program = tools.cmake;
            configure.command.arguments = {
                "-S", utf8(*cmake_project), "-B", utf8(build), "-DCMAKE_BUILD_TYPE=" + request.configuration};
            const bool has_engine =
                fs::is_regular_file(*cmake_project / "alpha" / "CMakeLists.txt", ignored) ||
                fs::is_regular_file(cmake_project->parent_path() / "alpha" / "CMakeLists.txt", ignored);
            bool names_engine = false;
            for (const std::string& argument : request.cmake_arguments)
            {
                names_engine = names_engine || argument.starts_with("-DALPHAENGINE_DIR");
            }
            if (!has_engine && !names_engine && !tools.engine_source.empty())
            {
                configure.command.arguments.push_back("-DALPHAENGINE_DIR=" + utf8(tools.engine_source));
            }
            configure.command.arguments.insert(
                configure.command.arguments.end(), request.cmake_arguments.begin(), request.cmake_arguments.end());
            plan.steps.push_back(std::move(configure));
        }

        build_step compile;
        compile.title = "Build the game's code (" + request.configuration + ")";
        compile.command.program = tools.cmake;
        compile.command.arguments = {"--build", utf8(build), "--config", request.configuration, "--target"};
        for (const std::string& name : request.module_libraries)
        {
            compile.command.arguments.push_back(library_target(name));
        }
        plan.steps.push_back(std::move(compile));

        for (const std::string& name : request.module_libraries)
        {
            build_step install;
            install.type = build_step::kind::install_library;
            install.source = build;
            install.path = loaded_library_file(project, name, request.executable_directory);
            install.title = "Put " + utf8(install.path.filename()) + " where the editor loads it";
            plan.steps.push_back(std::move(install));
        }
        return plan;
    }

    std::optional<compiler_diagnostic> parse_diagnostic(std::string_view line)
    {
        // GCC and Clang: path:line[:column]: error|warning|note|fatal error: message
        static const std::regex gnu{R"(^(.+?):(\d+)(?::(\d+))?:\s*(fatal error|error|warning|note):\s*(.*)$)"};
        // MSVC: path(line[,column]): error|warning|fatal error C1234: message
        static const std::regex msvc{
            R"(^\s*(.+?)\((\d+)(?:,(\d+))?\)\s*:\s*(fatal error|error|warning|note)\s*(?:[A-Z]+\d+)?\s*:\s*(.*)$)"};
        const std::string text{line};
        std::smatch match;
        if (!std::regex_match(text, match, msvc) && !std::regex_match(text, match, gnu))
        {
            return std::nullopt;
        }
        compiler_diagnostic diagnostic;
        diagnostic.file = match[1].str();
        diagnostic.line = to_int(match[2].str());
        diagnostic.column = to_int(match[3].str());
        diagnostic.severity = severity_of(match[4].str());
        diagnostic.message = match[5].str();
        return diagnostic;
    }
} // namespace editor
