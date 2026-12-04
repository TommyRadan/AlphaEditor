// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file editor_main.cpp
 * @brief The entry point of the standalone editor (@c alpha_editor_runner), which @c AlphaEditor links in place of the
 *        game's runner (see the root CMakeLists.txt): opens the project named on the command line, in
 *        the environment or beside the executable, with the game modules the game registers
 *        (@c app::register_modules) and the plugins it names (@c app::register_plugins: their modules, settings
 *        sections and content), under the editor in edit mode, a tool it registers with the application
 *        (@c editor::add_editor; outside a tools build the application then refuses to start).
 */

#include <alpha/application.hpp>
#include <editor/editor.hpp>

int main(int argc, char* argv[])
{
    app::application application{argc, argv};
    editor::add_editor(application, argc, argv);
    app::register_modules(application);
    app::register_plugins(application);
    return application.run();
}
