// VampireRainSetup for Linux: builds the PC version from the player's own disc
// image, with nothing else installed. make_setup.sh packs it with a
// "setup_files" folder: a C++ compiler (Zig's), the recompiler, and this
// project's own code as libraries. No game code or data is in the download. The
// steps are those of the Windows setup (../setup.cpp).
//
//   VampireRainSetup                          the setup window
//   VampireRainSetup --iso <image> --dir <folder> [--shortcut]
//                                             no window; exit code 0 = installed
//
// Installing over an existing copy updates it: the extracted game files are
// kept (no disc image needed), and so are saves, settings and mods.
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
    // The game build this project supports (the same as in build.sh).
    constexpr const char* kXexSha1 = "9c88712627ff06629f061ac01271d0320d336961";
    constexpr const char* kGameDir = "Vampire Rain (USA, Europe)";
    constexpr const char* kTitle = "Vampire Rain PC Setup";
    constexpr uint64_t kGB = 1ull << 30;

    struct Job
    {
        fs::path iso, dir;
        bool shortcut = false;
        pid_t waitFor = 0; // process to wait for first: the game that started this update
    };

    // What went wrong, in words for the player.
    struct SetupError
    {
        std::string text;
    };
    struct Cancelled
    {
    };

    std::atomic<bool> g_cancel{ false };
    std::function<void(int percent, const std::string& text)> g_progress;
    std::vector<std::string> g_childEnvironment; // see SetEnvironment

    // ----------------------------------------------------------------------
    // Log (setup.log in the install folder)
    // ----------------------------------------------------------------------
    std::mutex g_logMutex;
    std::ofstream g_log;
    void Log(const std::string& text)
    {
        std::lock_guard lock(g_logMutex);
        if (!g_log)
            return;
        const time_t now = time(nullptr);
        tm t{};
        localtime_r(&now, &t);
        char stamp[16];
        strftime(stamp, sizeof(stamp), "%H:%M:%S ", &t);
        g_log << stamp << text << std::endl;
    }

    void CheckCancel()
    {
        if (g_cancel)
            throw Cancelled{};
    }

    // ----------------------------------------------------------------------
    // Files. Errors here are reported with the file's name.
    // ----------------------------------------------------------------------
    std::string ReadText(const fs::path& p)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in)
            throw SetupError{ "Can't read " + p.string() };
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }
    void WriteText(const fs::path& p, const std::string& text)
    {
        std::ofstream out(p, std::ios::binary);
        out << text;
        out.close();
        if (!out)
            throw SetupError{ "Can't write " + p.string() };
    }
    void Copy(const fs::path& from, const fs::path& to)
    {
        std::error_code ec;
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec)
            throw SetupError{ "Can't write " + to.string() + "\n" + ec.message() };
    }
    void Move(const fs::path& from, const fs::path& to)
    {
        std::error_code ec;
        fs::rename(from, to, ec);
        if (ec)
            throw SetupError{ "Can't write " + to.string() + "\n" + ec.message() };
    }
    void MakeDir(const fs::path& p)
    {
        std::error_code ec;
        fs::create_directories(p, ec);
        if (!fs::is_directory(p, ec))
            throw SetupError{ "Can't create the folder " + p.string() + "\nChoose a folder you can write to, such as one in your home folder." };
    }
    std::string Trim(std::string s)
    {
        while (!s.empty() && isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        while (!s.empty() && isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        return s;
    }
    bool HasExtension(const fs::path& p, const char* extension) { return strcasecmp(p.extension().c_str(), extension) == 0; }

    // ----------------------------------------------------------------------
    // Child processes
    // ----------------------------------------------------------------------
    // The tools' environment: without what Steam adds for the programs it
    // starts, and with the compiler's own files in setup_temp.
    void SetEnvironment(const fs::path& temp)
    {
        g_childEnvironment.clear();
        for (char** e = environ; *e; e++)
            if (strncmp(*e, "LD_", 3) != 0 && strncmp(*e, "ZIG_", 4) != 0 && strncmp(*e, "LC_", 3) != 0)
                g_childEnvironment.push_back(*e);
        g_childEnvironment.push_back("LC_ALL=C");
        g_childEnvironment.push_back("ZIG_GLOBAL_CACHE_DIR=" + (temp / "cache").string());
        g_childEnvironment.push_back("ZIG_LOCAL_CACHE_DIR=" + (temp / "cache").string());
    }

    // Runs a program in `cwd`. Its output goes to onText as it comes, and is
    // returned; the exit code is in `code`.
    std::string Run(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd, int& code,
                    const std::function<void(const std::string&)>& onText = {})
    {
        std::string cmd = exe.string();
        std::vector<char*> argv = { const_cast<char*>(exe.c_str()) }, env;
        for (const std::string& a : args)
        {
            cmd += " '" + a + "'";
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        for (const std::string& e : g_childEnvironment)
            env.push_back(const_cast<char*>(e.c_str()));
        argv.push_back(nullptr);
        env.push_back(nullptr);

        int out[2], failed[2]; // failed: errno, if the program couldn't be started
        if (pipe2(out, O_CLOEXEC) != 0)
            throw SetupError{ "Can't start " + exe.string() + ": " + strerror(errno) };
        if (pipe2(failed, O_CLOEXEC) != 0)
        {
            close(out[0]);
            close(out[1]);
            throw SetupError{ "Can't start " + exe.string() + ": " + strerror(errno) };
        }
        const pid_t parent = getpid();
        const pid_t pid = fork();
        if (pid == 0)
        {
            // A group of its own, as the compiler starts others. It ends with
            // the thread that waits for it here.
            setpgid(0, 0);
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent)
                _exit(127);
            nice(5);
            const int null = open("/dev/null", O_RDONLY);
            dup2(null, 0);
            dup2(out[1], 1);
            dup2(out[1], 2);
            if (chdir(cwd.c_str()) == 0)
                execve(exe.c_str(), argv.data(), env.data());
            const int error = errno;
            [[maybe_unused]] ssize_t n = write(failed[1], &error, sizeof(error));
            _exit(127);
        }
        const int forkError = errno;
        if (pid > 0)
            setpgid(pid, pid); // here too, so that Cancel can't come before it
        close(out[1]);
        close(failed[1]);
        int error = pid < 0 ? forkError : 0;
        if (pid > 0 && read(failed[0], &error, sizeof(error)) != ssize_t(sizeof(error)))
            error = 0;
        close(failed[0]);
        if (error)
        {
            if (pid > 0)
                waitpid(pid, nullptr, 0);
            close(out[0]);
            Log("can't start " + cmd + ": " + strerror(error));
            throw SetupError{ "Can't start " + exe.string() + " (" + strerror(error) + ").\nExtract the whole download again, to a disk that programs can be started from." };
        }

        std::string output;
        char buffer[4096];
        for (;;)
        {
            pollfd p = { out[0], POLLIN, 0 };
            const int ready = poll(&p, 1, 50);
            if (g_cancel)
                kill(-pid, SIGKILL);
            if (ready == 0 || (ready < 0 && errno == EINTR))
                continue;
            const ssize_t got = read(out[0], buffer, sizeof(buffer));
            if (got <= 0)
                break;
            output.append(buffer, size_t(got));
            if (onText)
                onText(output);
        }
        close(out[0]);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        CheckCancel();
        if (code != 0)
            Log(cmd + "\nexit code " + std::to_string(code) + "\n" + output);
        return output;
    }

    // The first "error" line of a tool's output, for the message.
    std::string ErrorLine(const std::string& output)
    {
        std::istringstream in(output);
        std::string line, found, last;
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty()) continue;
            last = line;
            if (found.empty() && line.find("rror") != std::string::npos) found = line;
        }
        return (found.empty() ? last : found).substr(0, 400);
    }

    std::string RunChecked(const char* what, const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd,
                           const std::function<void(const std::string&)>& onText = {})
    {
        int code = 0;
        std::string out = Run(exe, args, cwd, code, onText);
        if (code != 0)
            throw SetupError{ std::string(what) + " failed.\n" + ErrorLine(out) };
        return out;
    }

    // ----------------------------------------------------------------------
    // Checks
    // ----------------------------------------------------------------------
    fs::path SetupFiles()
    {
        std::error_code ec;
        return fs::read_symlink("/proc/self/exe", ec).parent_path() / "setup_files";
    }

    // The CPU level to build for, in Zig's spelling; nullptr if too old.
    const char* CpuLevel()
    {
        std::ifstream in("/proc/cpuinfo");
        std::set<std::string> flags;
        for (std::string line; std::getline(in, line);)
            if (line.rfind("flags", 0) == 0)
            {
                std::istringstream words(line);
                for (std::string w; words >> w;) flags.insert(w);
                break;
            }
        auto all = [&](std::initializer_list<const char*> names) {
            return std::all_of(names.begin(), names.end(), [&](const char* n) { return flags.count(n) != 0; });
        };
        if (!all({ "cx16", "lahf_lm", "popcnt", "sse4_1", "sse4_2", "ssse3" })) return nullptr;
        return all({ "avx", "avx2", "bmi1", "bmi2", "f16c", "fma", "abm", "movbe" }) ? "x86_64_v3" : "x86_64_v2";
    }

    bool HasGame(const fs::path& dir)
    {
        std::error_code ec;
        return !dir.empty() && fs::is_regular_file(dir / kGameDir / "default.xex", ec);
    }

    // Compilers running at once: one per CPU thread, as far as memory allows.
    unsigned CompileJobs()
    {
        uint64_t available = 4 * kGB;
        std::ifstream in("/proc/meminfo");
        for (std::string line; std::getline(in, line);)
            if (line.rfind("MemAvailable:", 0) == 0)
                available = strtoull(line.c_str() + 13, nullptr, 10) << 10;
        return unsigned(std::clamp<uint64_t>(available / (kGB * 3 / 4), 1, std::max(1u, std::thread::hardware_concurrency())));
    }

    // What the game can't start or draw without, found now rather than after
    // the build.
    void CheckSystem(const fs::path& files)
    {
        if (!dlopen((files / "lib" / "libdxcompiler.so").c_str(), RTLD_LAZY | RTLD_LOCAL))
        {
            const std::string error = dlerror();
            if (error.find("GLIBC") != std::string::npos)
                throw SetupError{ "This Linux system is too old: the game needs glibc 2.38 or later\n(Fedora 39, Ubuntu 24.04, Debian 13, SteamOS 3.6, or newer)." };
            throw SetupError{ "The game's shader compiler doesn't start on this system.\n" + error };
        }
        if (!dlopen("libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL))
            throw SetupError{ "Vulkan isn't installed (libvulkan.so.1).\nInstall your distribution's Vulkan packages, then try again." };
    }

    // ----------------------------------------------------------------------
    // Installing
    // ----------------------------------------------------------------------
    // An entry in the desktop's application menu, where Steam can also find it
    // (Add a Non-Steam Game).
    void MakeShortcut(const fs::path& dir)
    {
        const char* data = getenv("XDG_DATA_HOME");
        const char* home = getenv("HOME");
        if ((!data || data[0] != '/') && !home)
            return;
        const fs::path folder = (data && data[0] == '/' ? fs::path(data) : fs::path(home) / ".local/share") / "applications";
        // Quoting for Exec, then for the file (see the Desktop Entry Specification).
        std::string exec, path, icon;
        for (char c : (dir / "VampireRain").string())
        {
            if (strchr("\"`$\\", c)) exec += c == '\\' ? "\\\\\\" : "\\\\";
            if (c == '%') exec += '%';
            exec += c;
        }
        auto escape = [](const std::string& s) {
            std::string out;
            for (char c : s) { if (c == '\\') out += c; out += c; }
            return out;
        };
        std::error_code ec;
        fs::create_directories(folder, ec);
        std::ofstream out(folder / "vampire-rain.desktop", std::ios::binary);
        out << "[Desktop Entry]\nType=Application\nName=Vampire Rain\nExec=\"" << exec << "\"\nPath=" << escape(dir.string()) << "\n";
        if (fs::is_regular_file(dir / "work" / "icon.png", ec))
            out << "Icon=" << escape((dir / "work" / "icon.png").string()) << "\n";
        out << "Categories=Game;\nTerminal=false\nStartupWMClass=VampireRain\n";
        out.close();
        Log(out ? "application menu entry made" : "couldn't make the application menu entry");
    }

    void CompileAll(const std::vector<fs::path>& sources, const fs::path& temp, const fs::path& files, const std::vector<std::string>& target)
    {
        // The same options as in runtime/CMakeLists.txt.
        std::vector<std::string> options = { "c++" };
        options.insert(options.end(), target.begin(), target.end());
        options.insert(options.end(), { "-std=gnu++20", "-O2", "-fno-strict-aliasing", "-w", "-include", (files / "include" / "guest_checks.h").string(),
                                        "-Irecomp_out", "-I" + (files / "include" / "simde").string() });
        const fs::path zig = files / "zig" / "zig";
        std::atomic<size_t> next{ 0 }, done{ 0 };
        std::atomic<bool> stop{ false };
        std::mutex errorMutex;
        std::string error;
        const unsigned jobs = CompileJobs();
        Log("compiling " + std::to_string(sources.size()) + " files, " + std::to_string(jobs) + " at a time, for " + target.back());

        std::vector<std::thread> pool;
        for (unsigned i = 0; i < jobs; i++)
            pool.emplace_back([&] {
                for (size_t n; !stop && !g_cancel && (n = next++) < sources.size();)
                {
                    try
                    {
                        const std::string name = sources[n].filename().string();
                        auto args = options;
                        args.insert(args.end(), { "-c", "recomp_out/" + name, "-o", "obj/" + name + ".o" });
                        int code = 0;
                        std::string out = Run(zig, args, temp, code);
                        if (code != 0)
                        {
                            // Out of memory with many at once: try it again by itself.
                            static std::mutex alone;
                            std::lock_guard lock(alone);
                            out = Run(zig, args, temp, code);
                        }
                        if (code != 0)
                            throw SetupError{ "Compiling " + name + " failed.\n" + ErrorLine(out) };
                        const size_t d = ++done;
                        g_progress(35 + int(55 * d / sources.size()), "Building the game: " + std::to_string(d) + " of " + std::to_string(sources.size()));
                    }
                    catch (const SetupError& e)
                    {
                        std::lock_guard lock(errorMutex);
                        if (error.empty()) error = e.text;
                        stop = true;
                    }
                    catch (const Cancelled&)
                    {
                        return;
                    }
                }
            });
        for (auto& t : pool)
            t.join();
        CheckCancel();
        if (!error.empty())
            throw SetupError{ error };
    }

    // Held while installing into a folder, so that two setups don't delete
    // each other's work. The system lets go of it however this one ends.
    struct FolderLock
    {
        int fd;
        explicit FolderLock(const fs::path& dir) : fd(open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC))
        {
            // (Some file systems can't lock: go on without.)
            if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK)
            {
                close(fd);
                throw SetupError{ "Another setup is already installing into " + dir.string() + "." };
            }
        }
        ~FolderLock() { if (fd >= 0) close(fd); }
        FolderLock(const FolderLock&) = delete;
        FolderLock& operator=(const FolderLock&) = delete;
    };

    void Install(const Job& job)
    {
        const fs::path files = SetupFiles(), dir = job.dir, game = dir / kGameDir, work = dir / "work", temp = dir / "setup_temp";
        const fs::path tool = files / "tools" / "vr_tool", zig = files / "zig" / "zig";
        std::error_code ec;

        // --- Checks ---
        if (!fs::is_regular_file(tool, ec) || !fs::is_regular_file(zig, ec))
            throw SetupError{ "The setup_files folder is missing or incomplete.\nExtract the whole download, then run VampireRainSetup from the extracted folder." };
        const char* arch = CpuLevel();
        if (!arch)
            throw SetupError{ "This PC's processor is too old: the game needs one with SSE4.2 (2009 or later)." };
        const bool haveGame = HasGame(dir);
        uint64_t isoSize = 0;
        if (!haveGame)
        {
            if (job.iso.empty() || !fs::is_regular_file(job.iso, ec))
                throw SetupError{ "Choose your Vampire Rain disc image (.iso)." };
            isoSize = fs::file_size(job.iso, ec);
        }
        // Its README.md, lib and so on would go in among the player's own files.
        const char* home = getenv("HOME");
        if (!haveGame && (dir == dir.root_path() || (home && fs::equivalent(dir, home, ec))))
            throw SetupError{ "Choose a folder of its own for the game, such as " + (fs::path(home ? home : "") / "Games/Vampire Rain").string() + "." };
        CheckSystem(files);
        MakeDir(dir);
        const FolderLock folderLock(dir);
        {
            std::lock_guard lock(g_logMutex);
            g_log.close();
            g_log.clear();
            g_log.open(dir / "setup.log", std::ios::binary | std::ios::trunc);
            if (!g_log)
                throw SetupError{ "Can't write to " + dir.string() + "\nChoose a folder you can write to, such as one in your home folder." };
        }
        if (job.waitFor)
        {
            g_progress(0, "Waiting for the game to close");
            for (int i = 0; i < 300 && kill(job.waitFor, 0) == 0; i++)
            {
                CheckCancel();
                // Closed, but whatever started it hasn't noticed yet?
                std::ifstream in("/proc/" + std::to_string(job.waitFor) + "/stat");
                std::string stat((std::istreambuf_iterator<char>(in)), {});
                const size_t name = stat.rfind(") ");
                if (name != std::string::npos && name + 2 < stat.size() && stat[name + 2] == 'Z')
                    break;
                usleep(100000);
            }
        }
        Log("VampireRainRecomp " VR_VERSION " setup, into " + dir.string());
        Log(haveGame ? "using the game files already there" : "disc image " + job.iso.string());
        const uint64_t needed = isoSize + 2 * kGB;
        const fs::space_info space = fs::space(dir, ec);
        if (!ec && space.available < needed)
            throw SetupError{ "Not enough free space in " + dir.string() + ": " + std::to_string((needed + kGB - 1) / kGB) +
                              " GB needed, " + std::to_string(space.available / kGB) + " GB free." };

        // setup_temp is only ever this program's: a stopped setup may have left
        // one. It goes again however this one ends.
        fs::remove_all(temp, ec);
        const struct Cleanup
        {
            fs::path folder;
            ~Cleanup() { std::error_code ignored; fs::remove_all(folder, ignored); }
        } cleanup{ temp };
        for (const char* d : { "recomp_out", "obj", "work", "cache", "lib" })
            MakeDir(temp / d);
        MakeDir(work);
        SetEnvironment(temp);

        // --- Game files. Extracted next to their final place and renamed when
        // complete, so a stopped setup never leaves half a game behind. ---
        if (!haveGame)
        {
            g_progress(1, "Copying the game files from the disc image");
            if (fs::exists(game, ec) && !fs::is_empty(game, ec))
                throw SetupError{ "The folder " + game.string() + " exists but has no default.xex in it.\nMove or delete it, or choose another install folder." };
            RunChecked("Reading the disc image", tool, { "extract", job.iso.string(), "setup_temp/game" }, dir, [&](const std::string& out) {
                // "  123 files, 456 MB..."
                const size_t mb = out.rfind(" MB...");
                if (mb == std::string::npos || mb == 0) return;
                const size_t start = out.rfind(' ', mb - 1);
                if (start == std::string::npos) return;
                const uint64_t done = strtoull(out.c_str() + start + 1, nullptr, 10) << 20;
                g_progress(1 + int(std::min<uint64_t>(29, isoSize ? 29 * done / isoSize : 0)), "Copying the game files: " + std::to_string(done >> 20) + " MB");
            });
            if (!fs::is_regular_file(temp / "game" / "default.xex", ec))
                throw SetupError{ "No default.xex on this disc image. Is it a Vampire Rain disc?" };
        }
        const std::string xex = (haveGame ? std::string(kGameDir) : std::string("setup_temp/game")) + "/default.xex";
        g_progress(30, "Checking the game version");
        const std::string sha1 = Trim(RunChecked("Checking the game version", tool, { "sha1", xex }, dir));
        if (sha1 != kXexSha1)
        {
            Log("default.xex is " + sha1);
            throw SetupError{ "This isn't the supported version of the game. Setup needs a disc image of Vampire Rain (USA, Europe)." };
        }
        if (!haveGame)
        {
            fs::remove(game, ec); // an empty folder, if any
            Move(temp / "game", game);
        }

        // --- Executable. Like everything below, made in setup_temp: a stopped
        // update must leave the old files the old game was made from. ---
        g_progress(31, "Preparing the game's code");
        RunChecked("Decrypting default.xex", tool, { "decrypt", std::string(kGameDir) + "/default.xex", "setup_temp/default_dec.xex" }, dir);
        // The icon, as a Windows one: a 22-byte header, then a PNG. Optional.
        int iconCode = 1;
        Run(tool, { "icon", std::string(kGameDir) + "/default.xex", "setup_temp/icon.ico" }, dir, iconCode);
        if (iconCode == 0)
        {
            const std::string icon = ReadText(temp / "icon.ico");
            if (icon.compare(22, 4, "\x89PNG") == 0)
                WriteText(work / "icon.png", icon.substr(22));
        }
        // Code patches (mods/code, see the README) go into a copy, which is
        // then what gets recompiled and what the game loads.
        bool patches = false;
        for (fs::directory_iterator it(dir / "mods" / "code", ec), end; !ec && it != end; it.increment(ec))
            patches = patches || HasExtension(it->path(), ".txt");
        if (patches)
        {
            Log("applying the code patches in mods/code");
            RunChecked("Applying the code patches in mods/code", tool, { "patch", "setup_temp/default_dec.xex", "setup_temp/default_mod.xex", "mods/code" }, dir);
        }
        Copy(temp / (patches ? "default_mod.xex" : "default_dec.xex"), temp / "work" / "default_dec.xex");
        for (const char* name : { "vampirerain.toml", "switch_tables.toml" })
            Copy(files / "config" / name, temp / "work" / name);

        // --- Recompile (PowerPC -> C++) ---
        g_progress(33, "Recompiling the game's code");
        Copy(files / "include" / "ppc_context.h", temp / "work" / "ppc_context.h");
        RunChecked("Recompiling the game's code", files / "tools" / "XenonRecomp", { "work/vampirerain.toml", "work/ppc_context.h" }, temp);
        // The libraries were compiled against these generated headers.
        for (const char* header : { "ppc_config.h", "ppc_context.h", "ppc_recomp_shared.h" })
        {
            const std::string expected = Trim(ReadText(files / "include" / (std::string(header) + ".sha1")));
            const std::string actual = Trim(RunChecked("Checking the recompiled code", tool, { "sha1", std::string("setup_temp/recomp_out/") + header }, dir));
            if (expected != actual)
                throw SetupError{ std::string("The recompiled code doesn't match this setup program (") + header +
                                  ").\nIf you use mods in mods/code, move them out and try again. Otherwise download the setup again." };
        }

        // --- Compile and link ---
        std::vector<fs::path> sources;
        for (auto& e : fs::directory_iterator(temp / "recomp_out"))
            if (e.path().extension() == ".cpp")
                sources.push_back(e.path());
        if (sources.empty())
            throw SetupError{ "Recompiling the game's code produced nothing." };
        // The compiler and the C library version to build for, as make_setup.sh used.
        std::vector<std::string> target = { "-target", Trim(ReadText(files / "lib" / "target.txt")), std::string("-march=") + arch };
        CompileAll(sources, temp, files, target);

        g_progress(91, "Putting the game together");
        std::string objects;
        for (auto& s : sources)
            objects += "\"obj/" + s.filename().string() + ".o\"\n";
        WriteText(temp / "objects.rsp", objects);
        const fs::path lib = files / "lib" / arch;
        std::vector<std::string> link = { "c++" };
        link.insert(link.end(), target.begin(), target.end());
        // The whole runtime: some of it is only there to replace game functions.
        link.insert(link.end(), { "-O2", "-s", "-o", "VampireRain", "@objects.rsp", "-Wl,--whole-archive", (lib / "libvr_runtime.a").string(),
                                  "-Wl,--no-whole-archive", (lib / "libimgui.a").string(), (lib / "libffmpeg_xma.a").string(),
                                  (files / "lib" / "libSDL3.so.0").string(), "-Wl,-rpath,$ORIGIN/lib", "-lpthread", "-ldl", "-lm" });
        RunChecked("Linking the game", zig, link, temp);

        // --- Put everything in place. First all copies, then only renames, so
        // running out of space changes nothing; the game may even be running. ---
        g_progress(97, "Finishing");
        for (const char* name : { "libSDL3.so.0", "libdxcompiler.so", "libvkd3d-proton-d3d12.so", "libvkd3d-proton-d3d12core.so" })
            Copy(files / "lib" / name, temp / "lib" / name);
        Copy(files / "tools" / "VampireRainRelay", temp / "VampireRainRelay");
        MakeDir(dir / "lib");
        for (auto& e : fs::directory_iterator(temp / "lib"))
            Move(e.path(), dir / "lib" / e.path().filename());
        Move(temp / "default_dec.xex", work / "default_dec.xex");
        if (patches)
            Move(temp / "default_mod.xex", work / "default_mod.xex");
        else
            fs::remove(work / "default_mod.xex", ec);
        Move(temp / "VampireRainRelay", dir / "VampireRainRelay");
        Move(temp / "VampireRain", dir / "VampireRain");
        Copy(files / "README.md", dir / "README.md");
        MakeDir(dir / "licenses");
        for (auto& e : fs::directory_iterator(files / "licenses"))
            Copy(e.path(), dir / "licenses" / e.path().filename());
        if (job.shortcut)
            MakeShortcut(dir);
        Log("done");
        g_progress(100, "Done");
    }

    // Runs Install and returns the error text, empty on success.
    std::string TryInstall(const Job& job)
    {
        std::string error;
        try
        {
            Install(job);
            return "";
        }
        catch (const SetupError& e) { error = e.text; }
        catch (const Cancelled&) { error = "Setup was cancelled."; }
        catch (const std::exception& e) { error = std::string("Setup stopped: ") + e.what(); }
        Log("stopped: " + error);
        return error;
    }

    void StartGame(const fs::path& dir)
    {
        const std::string exe = (dir / "VampireRain").string();
        if (fork() == 0)
        {
            setsid();
            if (chdir(dir.c_str()) == 0)
                execl(exe.c_str(), exe.c_str(), nullptr);
            _exit(127);
        }
    }

    // "~/Games" -> the home folder's Games.
    fs::path PathFrom(const std::string& text)
    {
        std::string s = Trim(text);
        if (s.size() > 1 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front())
            s = s.substr(1, s.size() - 2);
        const char* home = getenv("HOME");
        if (home && (s == "~" || s.rfind("~/", 0) == 0))
            s = home + s.substr(1);
        while (s.size() > 1 && s.back() == '/')
            s.pop_back();
        return s;
    }

    // ----------------------------------------------------------------------
    // Window
    // ----------------------------------------------------------------------
    struct State
    {
        std::mutex mutex; // progress, status, picked: also set by other threads
        int percent = 0;
        std::string status, pickedIso, pickedDir, error;
        bool finished = false;
    } g_state;

    void SDLCALL Picked(void* folder, const char* const* paths, int)
    {
        std::lock_guard lock(g_state.mutex);
        if (!paths)
            g_state.error = std::string("The file window couldn't be opened. Type the path instead.\n") + SDL_GetError();
        else if (paths[0])
            (folder ? g_state.pickedDir : g_state.pickedIso) = paths[0];
    }

    // `update` (the game's updater): starts on the given install at once.
    // Returns -1 if there is no display.
    int RunWindow(const Job* update)
    {
        SDL_SetAppMetadata(kTitle, VR_VERSION, "VampireRainSetup");
        if (!SDL_Init(SDL_INIT_VIDEO))
            return -1;
        SDL_InitSubSystem(SDL_INIT_GAMEPAD); // for the Steam Deck; fine without
        const float display = std::max(1.0f, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
        constexpr int kWidth = 620, kHeight = 350;
        SDL_Window* window = nullptr;
        SDL_Renderer* renderer = nullptr;
        // Under Wayland window sizes are already scaled; pixels are not.
        const bool wayland = !strcmp(SDL_GetCurrentVideoDriver(), "wayland");
        const float size = wayland ? 1.0f : display;
        if (!SDL_CreateWindowAndRenderer(kTitle, int(kWidth * size), int(kHeight * size), SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE, &window, &renderer))
        {
            SDL_Quit();
            return -1;
        }
        SDL_SetRenderVSync(renderer, 1);

        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        // The usual interface fonts of the big distributions, as in the game's menu.
        bool fontLoaded = false;
        for (const char* path : { "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                                  "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                  "/usr/share/fonts/open-sans/OpenSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                  "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
                                  "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation/LiberationSans-Regular.ttf" })
        {
            std::error_code ec;
            if (!fontLoaded && fs::exists(path, ec))
                fontLoaded = io.Fonts->AddFontFromFileTTF(path, 17.0f) != nullptr;
        }
        if (!fontLoaded)
            io.Fonts->AddFontDefaultVector();
        ImGui::StyleColorsDark();
        ImGuiStyle base = ImGui::GetStyle();
        base.FontSizeBase = 17.0f;
        base.WindowPadding = ImVec2(20, 16);
        base.FramePadding = ImVec2(8, 5);
        base.FrameRounding = 4.0f;
        ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
        ImGui_ImplSDLRenderer3_Init(renderer);

        // Defaults: a disc image next to setup, and a folder in the user's own.
        std::string iso, dir = PathFrom("~/Games/Vampire Rain").string();
        {
            std::error_code ec;
            std::vector<fs::path> images;
            for (fs::directory_iterator it(SetupFiles().parent_path(), ec), end; !ec && it != end; it.increment(ec))
                if (HasExtension(it->path(), ".iso"))
                    images.push_back(it->path());
            if (images.size() == 1)
                iso = images[0].string();
        }
        bool shortcut = !update, running = false, installed = false, closeWhenDone = false, quit = false, play = false;
        bool updating = update != nullptr; // the folder had the game already
        std::string message;
        std::thread worker;

        auto start = [&](pid_t waitFor) {
            Job job{ PathFrom(iso), PathFrom(dir), shortcut, waitFor };
            if (!job.dir.is_absolute())
            {
                message = "Choose a folder to install into, such as ~/Games/Vampire Rain.";
                return;
            }
            if (worker.joinable())
                worker.join();
            g_cancel = false;
            running = true;
            installed = false;
            updating = update || HasGame(job.dir);
            {
                std::lock_guard lock(g_state.mutex);
                g_state.finished = false;
                g_state.percent = 0;
                g_state.status = "Starting";
            }
            SDL_DisableScreenSaver(); // keep the PC awake while this runs
            worker = std::thread([job] {
                std::string error = TryInstall(job);
                std::lock_guard lock(g_state.mutex);
                g_state.error = error;
                g_state.finished = true;
            });
        };
        g_progress = [](int percent, const std::string& text) {
            std::lock_guard lock(g_state.mutex);
            g_state.percent = percent;
            g_state.status = text;
        };
        if (update)
        {
            dir = update->dir.string();
            start(update->waitFor);
        }

        while (!quit)
        {
            bool askClose = false;
            // Nothing moves by itself but the progress: a few frames a second do.
            SDL_Event e;
            if (SDL_WaitEventTimeout(&e, 100))
                do
                {
                    ImGui_ImplSDL3_ProcessEvent(&e);
                    if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(window)))
                        askClose = true;
                } while (SDL_PollEvent(&e));

            int percent;
            std::string status;
            {
                std::lock_guard lock(g_state.mutex);
                percent = g_state.percent;
                status = g_state.status;
                if (!g_state.pickedIso.empty())
                    iso = std::exchange(g_state.pickedIso, {});
                if (!g_state.pickedDir.empty())
                {
                    // A folder with other things in it gets a subfolder.
                    fs::path p = std::exchange(g_state.pickedDir, {});
                    std::error_code ec;
                    if (!HasGame(p) && !fs::is_empty(p, ec)) p /= "Vampire Rain";
                    dir = p.string();
                    installed = false;
                }
                if (g_state.finished)
                {
                    g_state.finished = running = false;
                    installed = g_state.error.empty();
                    g_state.percent = percent = installed ? 100 : 0;
                    SDL_EnableScreenSaver();
                    if (!installed && !g_cancel)
                        g_state.error += "\n\nDetails are in setup.log in the install folder.";
                    if (closeWhenDone)
                        quit = true;
                }
                if (!running && !g_state.error.empty())
                    message = std::exchange(g_state.error, {});
            }

            // Layout in 1x units, scaled as a whole. (A Wayland window's
            // density is in the renderer's scale.)
            ImGui_ImplSDLRenderer3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGuiStyle& style = ImGui::GetStyle();
            style = base;
            style.ScaleAllSizes(size);
            style.FontScaleDpi = size;
            ImGui::NewFrame();
            const float fs = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            const bool haveGame = HasGame(PathFrom(dir));
            const float button = fs * 6.0f, field = ImGui::GetContentRegionAvail().x - button - style.ItemSpacing.x;
            ImGui::TextWrapped("Builds the PC version of Vampire Rain from your own disc image. Nothing is downloaded.");
            ImGui::Spacing();
            ImGui::BeginDisabled(running || haveGame);
            ImGui::TextUnformatted("Disc image of Vampire Rain (USA, Europe):");
            ImGui::SetNextItemWidth(field);
            ImGui::InputText("##iso", &iso);
            ImGui::SameLine();
            if (ImGui::Button("Browse...##iso", ImVec2(button, 0)))
            {
                static const SDL_DialogFileFilter filters[] = { { "Disc image (*.iso)", "iso;ISO" }, { "All files", "*" } };
                SDL_ShowOpenFileDialog(Picked, nullptr, window, filters, 2, nullptr, false);
            }
            ImGui::EndDisabled();
            ImGui::BeginDisabled(running);
            ImGui::TextUnformatted("Install folder:");
            ImGui::SetNextItemWidth(field);
            if (ImGui::InputText("##dir", &dir))
                installed = false;
            ImGui::SameLine();
            if (ImGui::Button("Browse...##dir", ImVec2(button, 0)))
                SDL_ShowOpenFolderDialog(Picked, &g_state, window, nullptr, false);
            ImGui::Checkbox("Add to the application menu", &shortcut);
            ImGui::EndDisabled();
            ImGui::ProgressBar(float(percent) / 100.0f, ImVec2(-1, 0));
            if (running)
                ImGui::TextUnformatted(g_cancel ? "Stopping..." : status.c_str());
            else if (installed)
                ImGui::TextWrapped("%s", updating ? "Updated." : "Installed. You can delete the setup folder and keep the disc image as a backup.");
            else
                ImGui::TextWrapped("%s", haveGame ? "This folder already has the game. Its files, saves, settings and mods are kept."
                                                  : "Needs about 10 GB of free space. Takes about 10 to 30 minutes.");

            ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - style.WindowPadding.x - 2 * button - style.ItemSpacing.x,
                                       std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - style.WindowPadding.y - ImGui::GetFrameHeight())));
            ImGui::BeginDisabled(running);
            if (ImGui::Button(installed ? "Play" : haveGame ? "Update" : "Install", ImVec2(button, 0)))
            {
                if (installed)
                    play = quit = true;
                else
                    start(0);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(running ? "Cancel" : "Close", ImVec2(button, 0)))
                askClose = true;

            if (askClose)
            {
                if (running)
                    ImGui::OpenPopup("Stop installing?");
                else
                    quit = true;
            }
            const ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
            const ImGuiWindowFlags popup = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
            ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal("Stop installing?", nullptr, popup))
            {
                if (ImGui::Button("Stop", ImVec2(button, 0)))
                {
                    g_cancel = closeWhenDone = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Go on", ImVec2(button, 0)) || !running)
                    ImGui::CloseCurrentPopup();
                ImGui::SetItemDefaultFocus(); // a second press of A must not stop it
                ImGui::EndPopup();
            }
            if (!message.empty() && !ImGui::IsPopupOpen("Setup"))
                ImGui::OpenPopup("Setup");
            ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal("Setup", nullptr, popup))
            {
                ImGui::PushTextWrapPos(io.DisplaySize.x * 0.8f);
                ImGui::TextUnformatted(message.c_str());
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
                if (ImGui::Button("OK", ImVec2(button, 0)))
                {
                    message.clear();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SetItemDefaultFocus();
                ImGui::EndPopup();
            }
            ImGui::End();
            ImGui::Render();
            SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
            SDL_RenderPresent(renderer);
        }
        if (worker.joinable())
            worker.join();
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        if (play)
            StartGame(PathFrom(dir));
        return installed ? 0 : 1;
    }

    // Without a window (--dir): progress and errors go to the terminal.
    int RunCommandLine(const Job& job)
    {
        signal(SIGINT, [](int) { g_cancel = true; });
        signal(SIGTERM, [](int) { g_cancel = true; });
        static std::mutex mutex;
        g_progress = [](int percent, const std::string& text) {
            std::lock_guard lock(mutex);
            printf("[%3d%%] %s\n", percent, text.c_str());
            fflush(stdout);
        };
        const std::string error = TryInstall(job);
        if (!error.empty())
            printf("ERROR: %s\n", error.c_str());
        fflush(stdout);
        return error.empty() ? 0 : 1;
    }
}

int main(int argc, char** argv)
{
    static const char* const usage = "Options: --iso <disc image> --dir <install folder> [--shortcut]";
    Job job;
    bool update = false;
    std::error_code ec;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--iso" && i + 1 < argc) job.iso = fs::absolute(argv[++i], ec);
        else if (a == "--dir" && i + 1 < argc) job.dir = fs::absolute(argv[++i], ec);
        else if (a == "--shortcut") job.shortcut = true;
        else if (a == "--update") update = true; // from the game: updates --dir, in the window
        else if (a == "--wait" && i + 1 < argc) job.waitFor = pid_t(strtol(argv[++i], nullptr, 10));
        else
        {
            puts(usage);
            return 2;
        }
    }
    if (!job.dir.empty() && !update)
        return RunCommandLine(job);
    const int result = RunWindow(job.dir.empty() ? nullptr : &job);
    if (result < 0)
    {
        printf("The setup window couldn't be opened (%s).\nWithout it: ./VampireRainSetup --iso <disc image> --dir <install folder>\n", SDL_GetError());
        return 1;
    }
    return result;
}
