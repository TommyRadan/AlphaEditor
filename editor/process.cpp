// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/process.hpp>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <core/os/os.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char** environ;
#endif

namespace editor
{
    std::filesystem::path executable_directory()
    {
        return executable_path().parent_path();
    }

    std::filesystem::path executable_path()
    {
        std::error_code error;
#ifdef _WIN32
        std::wstring buffer(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0)
            {
                return {};
            }
            if (length < buffer.size())
            {
                buffer.resize(length);
                break;
            }
            buffer.resize(buffer.size() * 2);
        }
        std::filesystem::path executable{buffer};
#elif defined(__APPLE__)
        std::uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        std::string buffer(size, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) != 0)
        {
            return {};
        }
        buffer.resize(std::strlen(buffer.c_str()));
        std::filesystem::path executable = std::filesystem::weakly_canonical(buffer, error);
#else
        std::filesystem::path executable = std::filesystem::read_symlink("/proc/self/exe", error);
#endif
        if (error || executable.empty())
        {
            return {};
        }
        return executable;
    }

    struct child_process::impl
    {
        std::mutex mutex;
        // Bytes read past the last line end, and the complete lines not taken yet.
        std::string pending;
        std::vector<std::string> lines;
        // Set by the reader once the child's output is at its end.
        bool drained{false};
        std::thread reader;
        std::optional<int> status;

#ifdef _WIN32
        HANDLE process{nullptr};
        HANDLE job{nullptr};
        HANDLE output{nullptr};
#else
        pid_t pid{-1};
        int output{-1};
#endif

        // Appends @p count bytes the child wrote, splitting off every complete line (a CR before the LF dropped).
        void append(const char* bytes, std::size_t count)
        {
            const std::lock_guard<std::mutex> lock{mutex};
            pending.append(bytes, count);
            std::size_t start = 0;
            for (std::size_t end = pending.find('\n'); end != std::string::npos; end = pending.find('\n', start))
            {
                std::size_t length = end - start;
                if (length > 0 && pending[start + length - 1] == '\r')
                {
                    --length;
                }
                lines.emplace_back(pending, start, length);
                start = end + 1;
            }
            pending.erase(0, start);
        }

        void finish_output()
        {
            const std::lock_guard<std::mutex> lock{mutex};
            if (!pending.empty())
            {
                lines.push_back(std::move(pending));
                pending.clear();
            }
            drained = true;
        }

        bool output_drained()
        {
            const std::lock_guard<std::mutex> lock{mutex};
            return drained;
        }

        // Reads the child's output to its end, on the reader thread.
        void read_output()
        {
            char buffer[4096];
            for (;;)
            {
#ifdef _WIN32
                DWORD count = 0;
                if (ReadFile(output, buffer, sizeof(buffer), &count, nullptr) == 0 || count == 0)
                {
                    break;
                }
#else
                const ssize_t count = ::read(output, buffer, sizeof(buffer));
                if (count < 0 && errno == EINTR)
                {
                    continue;
                }
                if (count <= 0)
                {
                    break;
                }
#endif
                append(buffer, static_cast<std::size_t>(count));
            }
            finish_output();
        }

        // Collects the child's exit status when it has exited; @p block waits for it.
        void reap(bool block)
        {
            if (status.has_value())
            {
                return;
            }
#ifdef _WIN32
            if (WaitForSingleObject(process, block ? INFINITE : 0) != WAIT_OBJECT_0)
            {
                return;
            }
            DWORD code = 0;
            GetExitCodeProcess(process, &code);
            status = static_cast<int>(code);
#else
            int raw = 0;
            pid_t result = 0;
            do
            {
                result = ::waitpid(pid, &raw, block ? 0 : WNOHANG);
            } while (result < 0 && errno == EINTR);
            if (result != pid)
            {
                return;
            }
            if (WIFEXITED(raw))
            {
                status = WEXITSTATUS(raw);
            }
            else if (WIFSIGNALED(raw))
            {
                status = 128 + WTERMSIG(raw);
            }
            else
            {
                status = -1;
            }
#endif
        }

        ~impl()
        {
            if (!status.has_value())
            {
#ifdef _WIN32
                if (job != nullptr)
                {
                    TerminateJobObject(job, 1);
                }
                else
                {
                    TerminateProcess(process, 1);
                }
#else
                if (pid > 0)
                {
                    ::kill(-pid, SIGKILL);
                }
#endif
                reap(true);
            }
            if (reader.joinable())
            {
                reader.join();
            }
#ifdef _WIN32
            if (output != nullptr)
            {
                CloseHandle(output);
            }
            if (process != nullptr)
            {
                CloseHandle(process);
            }
            if (job != nullptr)
            {
                CloseHandle(job);
            }
#else
            if (output >= 0)
            {
                ::close(output);
            }
#endif
        }
    };

    namespace
    {
#ifdef _WIN32
        // One argument quoted for CreateProcessW's command line as the C runtime parses it back.
        std::wstring quote_argument(const std::wstring& argument)
        {
            if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            {
                return argument;
            }
            std::wstring quoted = L"\"";
            std::size_t backslashes = 0;
            for (const wchar_t character : argument)
            {
                if (character == L'\\')
                {
                    ++backslashes;
                    continue;
                }
                if (character == L'"')
                {
                    quoted.append(backslashes * 2 + 1, L'\\');
                }
                else
                {
                    quoted.append(backslashes, L'\\');
                }
                backslashes = 0;
                quoted.push_back(character);
            }
            quoted.append(backslashes * 2, L'\\');
            quoted.push_back(L'"');
            return quoted;
        }
#endif
    } // namespace

    std::unique_ptr<child_process> child_process::start(const process_command& command, std::string& error)
    {
        if (!command.working_directory.empty())
        {
            std::error_code ignored;
            if (!std::filesystem::is_directory(command.working_directory, ignored))
            {
                error = "no working directory " + core::os::path_to_utf8(command.working_directory);
                return nullptr;
            }
        }

        auto state = std::make_unique<impl>();
#ifdef _WIN32
        SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE read_end = nullptr;
        HANDLE write_end = nullptr;
        if (CreatePipe(&read_end, &write_end, &inheritable, 0) == 0)
        {
            error = "cannot create a pipe for the child's output";
            return nullptr;
        }
        SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
        HANDLE input = CreateFileW(
            L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr);

        std::wstring line = quote_argument(command.program.wstring());
        for (const std::string& argument : command.arguments)
        {
            line += L' ';
            line += quote_argument(core::os::utf8_path(argument).wstring());
        }

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = input;
        startup.hStdOutput = write_end;
        startup.hStdError = write_end;
        PROCESS_INFORMATION info{};
        const std::wstring directory = command.working_directory.wstring();
        const BOOL started = CreateProcessW(nullptr,
                                            line.data(),
                                            nullptr,
                                            nullptr,
                                            TRUE,
                                            CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                            nullptr,
                                            directory.empty() ? nullptr : directory.c_str(),
                                            &startup,
                                            &info);
        CloseHandle(write_end);
        if (input != INVALID_HANDLE_VALUE)
        {
            CloseHandle(input);
        }
        if (started == 0)
        {
            CloseHandle(read_end);
            error = "cannot start " + core::os::path_to_utf8(command.program) + " (error " +
                    std::to_string(GetLastError()) + ")";
            return nullptr;
        }
        // The child's own children (a build tool's compilers) go with it when it is ended.
        state->job = CreateJobObjectW(nullptr, nullptr);
        if (state->job != nullptr)
        {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(state->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            AssignProcessToJobObject(state->job, info.hProcess);
        }
        ResumeThread(info.hThread);
        CloseHandle(info.hThread);
        state->process = info.hProcess;
        state->output = read_end;
#else
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0)
        {
            error = std::string{"cannot create a pipe for the child's output: "} + std::strerror(errno);
            return nullptr;
        }
        ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, fds[1]);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        const std::string directory = command.working_directory.string();
        if (!directory.empty())
        {
            posix_spawn_file_actions_addchdir_np(&actions, directory.c_str());
        }
        // A group of its own, so ending it ends what it started as well.
        posix_spawnattr_t attributes;
        posix_spawnattr_init(&attributes);
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attributes, 0);

        const std::string program = command.program.string();
        std::vector<std::string> owned;
        owned.reserve(command.arguments.size() + 1);
        owned.push_back(program);
        owned.insert(owned.end(), command.arguments.begin(), command.arguments.end());
        std::vector<char*> argv;
        argv.reserve(owned.size() + 1);
        for (std::string& argument : owned)
        {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);

        pid_t pid = -1;
        const int result = ::posix_spawnp(&pid, program.c_str(), &actions, &attributes, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attributes);
        ::close(fds[1]);
        if (result != 0)
        {
            ::close(fds[0]);
            error = "cannot start " + program + ": " + std::strerror(result);
            return nullptr;
        }
        state->pid = pid;
        state->output = fds[0];
#endif
        impl* raw = state.get();
        state->reader = std::thread{[raw] { raw->read_output(); }};
        return std::unique_ptr<child_process>{new child_process{std::move(state)}};
    }

    child_process::child_process(std::unique_ptr<impl> state) : m_impl{std::move(state)} {}

    child_process::~child_process() = default;

    void child_process::take_lines(std::vector<std::string>& lines)
    {
        const std::lock_guard<std::mutex> lock{m_impl->mutex};
        for (std::string& line : m_impl->lines)
        {
            lines.push_back(std::move(line));
        }
        m_impl->lines.clear();
    }

    std::optional<int> child_process::exit_code()
    {
        m_impl->reap(false);
        if (!m_impl->status.has_value() || !m_impl->output_drained())
        {
            return std::nullopt;
        }
        return m_impl->status;
    }

    int child_process::wait()
    {
        m_impl->reap(true);
        if (m_impl->reader.joinable())
        {
            m_impl->reader.join();
        }
        return *m_impl->status;
    }

    void child_process::terminate()
    {
        if (m_impl->status.has_value())
        {
            return;
        }
#ifdef _WIN32
        if (m_impl->job != nullptr)
        {
            TerminateJobObject(m_impl->job, 1);
        }
        else
        {
            TerminateProcess(m_impl->process, 1);
        }
#else
        ::kill(-m_impl->pid, SIGTERM);
#endif
    }

    bool launch_detached(const process_command& command,
                         const std::vector<std::string>& unset_environment,
                         std::string& error)
    {
        const auto unset = [&unset_environment](std::string_view entry)
        {
            const std::string_view name = entry.substr(0, entry.find('='));
            for (const std::string& variable : unset_environment)
            {
                if (name == variable)
                {
                    return true;
                }
            }
            return false;
        };
#ifdef _WIN32
        // The editor's environment block, less the variables to unset: NUL-separated entries ending in an empty one.
        std::wstring environment;
        if (wchar_t* block = GetEnvironmentStringsW(); block != nullptr)
        {
            for (const wchar_t* entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1)
            {
                const std::string narrow = core::os::path_to_utf8(std::filesystem::path{std::wstring{entry}});
                if (!unset(narrow))
                {
                    environment.append(entry);
                    environment.push_back(L'\0');
                }
            }
            FreeEnvironmentStringsW(block);
        }
        environment.push_back(L'\0');

        std::wstring line = quote_argument(command.program.wstring());
        for (const std::string& argument : command.arguments)
        {
            line += L' ';
            line += quote_argument(core::os::utf8_path(argument).wstring());
        }
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        const std::wstring directory = command.working_directory.wstring();
        const BOOL started = CreateProcessW(nullptr,
                                            line.data(),
                                            nullptr,
                                            nullptr,
                                            FALSE,
                                            CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_PROCESS_GROUP,
                                            environment.data(),
                                            directory.empty() ? nullptr : directory.c_str(),
                                            &startup,
                                            &info);
        if (started == 0)
        {
            error = "cannot start " + core::os::path_to_utf8(command.program) + " (error " +
                    std::to_string(GetLastError()) + ")";
            return false;
        }
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return true;
#else
        std::vector<char*> environment;
        for (char** entry = environ; *entry != nullptr; ++entry)
        {
            if (!unset(*entry))
            {
                environment.push_back(*entry);
            }
        }
        environment.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        const std::string directory = command.working_directory.string();
        if (!directory.empty())
        {
            posix_spawn_file_actions_addchdir_np(&actions, directory.c_str());
        }
        const std::string program = command.program.string();
        std::vector<std::string> owned;
        owned.reserve(command.arguments.size() + 1);
        owned.push_back(program);
        owned.insert(owned.end(), command.arguments.begin(), command.arguments.end());
        std::vector<char*> argv;
        argv.reserve(owned.size() + 1);
        for (std::string& argument : owned)
        {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);

        pid_t pid = -1;
        const int result = ::posix_spawnp(&pid, program.c_str(), &actions, nullptr, argv.data(), environment.data());
        posix_spawn_file_actions_destroy(&actions);
        if (result != 0)
        {
            error = "cannot start " + program + ": " + std::strerror(result);
            return false;
        }
        return true;
#endif
    }
} // namespace editor
