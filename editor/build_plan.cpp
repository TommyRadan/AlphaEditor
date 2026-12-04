// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#define LOG_CATEGORY "editor"

#include <editor/build_plan.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include <app/project.hpp>
#include <core/os/os.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        // The prebuilt player's executable, as player/CMakeLists.txt names it.
#ifdef _WIN32
        constexpr const char* k_player_executable = "AlphaPlayer.exe";
#else
        constexpr const char* k_player_executable = "AlphaPlayer";
#endif

        // The files the player is packaged with that belong to its placeholder project, not to the player.
        constexpr std::array<std::string_view, 4> k_player_project_files{
            "project.json", "content", "content.apak", "projects"};

        std::string utf8(const fs::path& path)
        {
            return core::os::path_to_utf8(path);
        }

        std::optional<std::string> read_text(const fs::path& path)
        {
            std::ifstream file{path, std::ios::binary};
            if (!file)
            {
                return std::nullopt;
            }
            return std::string{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
        }

        // Whether @p path is @p ancestor or lies under it.
        bool inside(const fs::path& path, const fs::path& ancestor)
        {
            const fs::path relative = path.lexically_relative(ancestor);
            return !relative.empty() && *relative.begin() != "..";
        }

        // The absolute, normal form of @p path; @p path itself when it cannot be made absolute.
        fs::path normal(const fs::path& path)
        {
            std::error_code ignored;
            fs::path absolute = fs::absolute(path, ignored);
            if (absolute.empty())
            {
                absolute = path;
            }
            fs::path result = absolute.lexically_normal();
            if (!result.has_filename() && result.has_parent_path() && result != result.root_path())
            {
                result = result.parent_path();
            }
            return result;
        }

        build_step run_step(std::string title, fs::path program, std::vector<std::string> arguments, fs::path cwd = {})
        {
            build_step step;
            step.type = build_step::kind::run;
            step.title = std::move(title);
            step.command = process_command{std::move(program), std::move(arguments), std::move(cwd)};
            return step;
        }

        build_step clear_step(const fs::path& output)
        {
            build_step step;
            step.type = build_step::kind::clear_directory;
            step.title = "Clear " + utf8(output);
            step.path = output;
            return step;
        }
    } // namespace

    std::optional<fs::path> find_cmake_project(const fs::path& start)
    {
        static const std::regex declares_project{R"((^|\n)[ \t]*project[ \t]*\()", std::regex::icase};
        for (fs::path directory = normal(start); !directory.empty(); directory = directory.parent_path())
        {
            const std::optional<std::string> text = read_text(directory / "CMakeLists.txt");
            if (text.has_value() && std::regex_search(*text, declares_project))
            {
                return directory;
            }
            if (directory == directory.root_path() || directory.parent_path() == directory)
            {
                break;
            }
        }
        return std::nullopt;
    }

    bool install_library(const fs::path& build_tree, const fs::path& destination, std::string& error)
    {
        const fs::path name = destination.filename();
        std::optional<fs::path> newest;
        fs::file_time_type newest_time{};
        std::error_code code;
        for (fs::recursive_directory_iterator it{build_tree, fs::directory_options::skip_permission_denied, code}, end;
             !code && it != end;
             it.increment(code))
        {
            std::error_code ignored;
            if (it->path().filename() != name || !it->is_regular_file(ignored))
            {
                continue;
            }
            const fs::file_time_type time = it->last_write_time(ignored);
            if (!newest.has_value() || time > newest_time)
            {
                newest = it->path();
                newest_time = time;
            }
        }
        if (!newest.has_value())
        {
            error = "the build under " + utf8(build_tree) + " wrote no " + utf8(name);
            return false;
        }
        if (fs::equivalent(*newest, destination, code))
        {
            return true;
        }
        fs::create_directories(destination.parent_path(), code);
        // Written beside the destination under another name, then renamed over it: a watcher of the destination
        // never sees a library half written, and the rename never writes into a file a process has mapped.
        const fs::path temporary =
            destination.parent_path() /
            (utf8(name) + ".rebuild-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::copy_file(*newest, temporary, fs::copy_options::overwrite_existing, code);
        if (!code)
        {
            fs::rename(temporary, destination, code);
        }
        if (code)
        {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            error = "cannot put " + utf8(*newest) + " at " + utf8(destination) + ": " + code.message();
            return false;
        }
        return true;
    }

    std::optional<fs::path> find_player(const fs::path& player)
    {
        std::error_code ignored;
        fs::path executable = player / k_player_executable;
        if (fs::is_regular_file(executable, ignored))
        {
            return executable;
        }
        return std::nullopt;
    }

    std::optional<build_plan> plan_build(const build_request& request, const build_tools& tools, std::string& error)
    {
        std::string read_error;
        const std::optional<app::project> project = app::read_project(request.project, read_error);
        if (!project.has_value())
        {
            error = "cannot read the project: " + read_error;
            return std::nullopt;
        }
        const fs::path project_file = normal(project->file);
        const fs::path project_directory = project_file.parent_path();

        if (request.output.empty())
        {
            error = "no output folder";
            return std::nullopt;
        }
        const fs::path output = normal(request.output);
        if (output == output.root_path() || !output.has_parent_path())
        {
            error = "the output folder " + utf8(output) + " is the root of a file system";
            return std::nullopt;
        }
        // The output folder is cleared first, so it must hold nothing the build reads.
        if (inside(project_file, output) || inside(normal(project->content_root), output))
        {
            error = "the output folder " + utf8(output) + " holds the project or its content";
            return std::nullopt;
        }

        build_plan plan;
        plan.name = project->name;
        plan.kind = project->modules.empty() ? game_kind::scripted : game_kind::native;
        const fs::path parent = output.parent_path();
        const std::string folder = utf8(output.filename());

        if (plan.kind == game_kind::scripted)
        {
            std::error_code ignored;
            if (fs::exists(project_directory / "variants.json", ignored))
            {
                error = "the project lists shader variants of its content's shaders (" +
                        utf8(project_directory / "variants.json") +
                        "), which the prebuilt player does not carry: build it as a native game, through a CMake "
                        "project that defines it with alpha_add_game()";
                return std::nullopt;
            }
            if (!find_player(tools.player).has_value())
            {
                error = "there is no prebuilt player in " + utf8(tools.player) +
                        " (AlphaEditor builds it with ALPHAEDITOR_BUILD_PLAYER)";
                return std::nullopt;
            }
            plan.steps.push_back(clear_step(output));
            std::vector<std::string> cook_arguments;
            if (request.archive)
            {
                cook_arguments.emplace_back("--archive");
            }
            if (!tools.engine_content.empty())
            {
                cook_arguments.emplace_back("--engine-content");
                cook_arguments.push_back(utf8(tools.engine_content));
            }
            cook_arguments.push_back(utf8(project_file));
            cook_arguments.push_back(utf8(output));
            plan.steps.push_back(run_step("Cook the content", tools.cook, std::move(cook_arguments)));

            build_step player;
            player.type = build_step::kind::copy_player;
            player.title = "Copy the player";
            player.source = tools.player;
            player.path = output;
            plan.steps.push_back(std::move(player));
        }
        else
        {
            std::optional<fs::path> cmake_project;
            if (!request.cmake_project.empty())
            {
                cmake_project = normal(request.cmake_project);
            }
            else
            {
                cmake_project = find_cmake_project(project_directory);
            }
            std::error_code ignored;
            if (!cmake_project.has_value() || !fs::is_regular_file(*cmake_project / "CMakeLists.txt", ignored))
            {
                error = "the game names native modules, and no CMake project builds it: none declares a project() "
                        "above " +
                        utf8(project_directory) + "; name one";
                return std::nullopt;
            }
            if (inside(*cmake_project, output))
            {
                error = "the output folder " + utf8(output) + " holds the game's CMake project";
                return std::nullopt;
            }

            const fs::path build = parent / (folder + "-build");
            std::vector<std::string> configure{
                "-S", utf8(*cmake_project), "-B", utf8(build), "-DCMAKE_BUILD_TYPE=" + request.configuration};
            const bool names_engine =
                std::any_of(request.cmake_arguments.begin(),
                            request.cmake_arguments.end(),
                            [](const std::string& argument) { return argument.starts_with("-DALPHAENGINE_DIR"); });
            std::error_code missing;
            const bool has_engine =
                fs::is_regular_file(*cmake_project / "alpha" / "CMakeLists.txt", missing) ||
                fs::is_regular_file(cmake_project->parent_path() / "alpha" / "CMakeLists.txt", missing);
            if (!names_engine && !has_engine && !tools.engine_source.empty())
            {
                configure.push_back("-DALPHAENGINE_DIR=" + utf8(tools.engine_source));
            }
            configure.insert(configure.end(), request.cmake_arguments.begin(), request.cmake_arguments.end());
            plan.steps.push_back(run_step("Configure " + utf8(*cmake_project), tools.cmake, std::move(configure)));
            plan.steps.push_back(run_step("Build (" + request.configuration + ")",
                                          tools.cmake,
                                          {"--build", utf8(build), "--config", request.configuration}));
            plan.steps.push_back(clear_step(output));
            plan.steps.push_back(
                run_step("Install into " + utf8(output),
                         tools.cmake,
                         {"--install", utf8(build), "--config", request.configuration, "--prefix", utf8(output)}));

            build_step select;
            select.type = build_step::kind::select_project;
            select.title = "Run " + utf8(project_directory.filename()) + " by default";
            select.path = output;
            select.project_name = utf8(project_directory.filename());
            plan.steps.push_back(std::move(select));
        }

        if (request.zip)
        {
            plan.package = parent / (folder + ".zip");
            plan.steps.push_back(run_step("Zip into " + utf8(plan.package),
                                          tools.cmake,
                                          {"-E", "tar", "cf", utf8(plan.package), "--format=zip", folder},
                                          parent));
        }
        return plan;
    }

    bool copy_player(const fs::path& player, const fs::path& output, std::string& error)
    {
        std::error_code failure;
        for (const fs::directory_entry& entry : fs::directory_iterator{player, failure})
        {
            const std::string name = utf8(entry.path().filename());
            if (std::find(k_player_project_files.begin(), k_player_project_files.end(), name) !=
                k_player_project_files.end())
            {
                continue;
            }
            fs::copy(entry.path(),
                     output / entry.path().filename(),
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing,
                     failure);
            if (failure)
            {
                error = "cannot copy " + utf8(entry.path()) + ": " + failure.message();
                return false;
            }
        }
        if (failure)
        {
            error = "cannot read " + utf8(player) + ": " + failure.message();
            return false;
        }
        return true;
    }

    bool select_project(const fs::path& output, const std::string& name, std::string& error)
    {
        const fs::path packaged = output / "projects" / name / "project.json";
        std::error_code ignored;
        if (!fs::is_regular_file(packaged, ignored))
        {
            return true;
        }
        const std::optional<std::string> default_text = read_text(output / "project.json");
        const std::optional<std::string> chosen_text = read_text(packaged);
        if (!default_text.has_value() || !chosen_text.has_value())
        {
            error = "cannot read " + utf8(default_text.has_value() ? packaged : output / "project.json");
            return false;
        }
        nlohmann::json chosen = nlohmann::json::parse(*chosen_text, nullptr, false);
        const nlohmann::json current = nlohmann::json::parse(*default_text, nullptr, false);
        if (chosen.is_discarded() || !chosen.is_object() || current.is_discarded() || !current.is_object())
        {
            error = "cannot parse the packaged project files in " + utf8(output);
            return false;
        }
        if (current.contains("content_root"))
        {
            chosen["content_root"] = current["content_root"];
        }
        std::ofstream file{output / "project.json", std::ios::binary | std::ios::trunc};
        file << chosen.dump(4) << '\n';
        if (!file)
        {
            error = "cannot write " + utf8(output / "project.json");
            return false;
        }
        return true;
    }

    build_runner::build_runner(build_plan plan) : m_plan{std::move(plan)} {}

    build_runner::~build_runner() = default;

    void build_runner::take_log(std::vector<std::string>& lines)
    {
        if (m_child != nullptr)
        {
            m_child->take_lines(m_log);
        }
        for (std::string& line : m_log)
        {
            lines.push_back(std::move(line));
        }
        m_log.clear();
    }

    void build_runner::fail(const std::string& reason)
    {
        m_log.push_back("error: " + reason);
        m_finished = true;
        m_succeeded = false;
        m_child.reset();
    }

    void build_runner::finish_step()
    {
        ++m_step;
        if (m_step >= m_plan.steps.size())
        {
            m_finished = true;
            m_succeeded = true;
            m_log.emplace_back("Built " + m_plan.name);
        }
    }

    bool build_runner::update()
    {
        while (!m_finished)
        {
            if (m_child != nullptr)
            {
                m_child->take_lines(m_log);
                const std::optional<int> code = m_child->exit_code();
                if (!code.has_value())
                {
                    return true;
                }
                m_child->take_lines(m_log);
                m_child.reset();
                if (*code != 0)
                {
                    fail(m_plan.steps[m_step].title + " failed (exit code " + std::to_string(*code) + ")");
                    return false;
                }
                finish_step();
                continue;
            }

            const build_step& step = m_plan.steps[m_step];
            m_log.push_back("== " + step.title);
            std::string error;
            switch (step.type)
            {
            case build_step::kind::run:
                m_child = child_process::start(step.command, error);
                if (m_child == nullptr)
                {
                    fail(error);
                    return false;
                }
                return true;
            case build_step::kind::clear_directory:
            {
                std::error_code failure;
                fs::remove_all(step.path, failure);
                if (!failure)
                {
                    fs::create_directories(step.path, failure);
                }
                if (failure)
                {
                    fail("cannot clear " + utf8(step.path) + ": " + failure.message());
                    return false;
                }
                break;
            }
            case build_step::kind::copy_player:
                if (!copy_player(step.source, step.path, error))
                {
                    fail(error);
                    return false;
                }
                break;
            case build_step::kind::select_project:
                if (!select_project(step.path, step.project_name, error))
                {
                    fail(error);
                    return false;
                }
                break;
            case build_step::kind::install_library:
                if (!install_library(step.source, step.path, error))
                {
                    fail(error);
                    return false;
                }
                break;
            }
            finish_step();
        }
        return false;
    }

    bool build_runner::run_to_end()
    {
        while (update())
        {
            if (m_child != nullptr)
            {
                m_child->wait();
            }
        }
        return succeeded();
    }

    void build_runner::cancel()
    {
        if (m_finished)
        {
            return;
        }
        if (m_child != nullptr)
        {
            m_child->terminate();
            m_child->take_lines(m_log);
        }
        fail("cancelled");
    }
} // namespace editor
