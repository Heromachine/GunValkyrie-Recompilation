// Gun Valkyrie Recompilation -- the Windows launcher.
//
// One window, start to finish, like Breakdown's and Burnout's:
//
//   1. First run only: set up. The player's own Gun Valkyrie disc image, the
//      game folder (where the recompiled game is built and kept) and the
//      saved games folder. Remembered; Options changes them later.
//   2. Build: tools\project\tools\build_from_iso.py turns the disc into
//      gun_valkyrie_game.dll (the recompiled game plus the xboxrecomp
//      runtime) in the game folder, using the Python and zig shipped in
//      tools\. Once.
//   3. Splash: Play, Mods, Options, About, Exit.
//   4. Play: the menu lets go of the window and the game DLL draws into it.
//
// The game DLL claims the Xbox address space (gun_valkyrie_game_prepare)
// BEFORE this program creates its own Direct3D device for the menu: a
// graphics driver reserves address space as it starts, and the memory layout
// wants the low 4 GB windows the Xbox used. So a launch that finds a finished
// build prepares the game first, and the one launch that builds it restarts
// itself when the build is done (the only time the window closes and reopens).
//
// Where things live:
//   <folder with GunValkyrie.exe>\tools\  python\, zig\, toolkit\,
//                                        upstream-disasm\, project\, VERSION
//   %LOCALAPPDATA%\GunValkyrieRecomp\     settings.ini, logs\, and by default
//                                        game\ (the game folder) and saves\
//   (GV_TOOLS and GV_DATA override the first two, for testing)
//
// RecompLauncher (recomplauncher.json, at the top of the release) starts this
// program with a command line; run by hand, none of it applies:
//   --data <dir>    everything the game keeps goes under <dir> (settings.ini,
//                   logs\, game\, saves\): RecompLauncher's {data}. The game
//                   and saved games folders chosen in Options are not used.
//   --prepare --game=<disc image>
//                   no window: build the game from the disc, printing
//                   "progress <0-1> <text>" lines. Exit 0 when it is built.
//                   A wrong file prints "wrong-input game <why>". Without
//                   --game it rebuilds from the files the last build kept.
//   --play          press Play as soon as the menu is up (full screen when
//                   RecompLauncher is in Big Picture mode).
//
// Nothing here is derived from the game; the player's disc is the only input.

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"   // SetKeyOwner, owner-aware IsKeyPressed: the Mods rows' keys
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static const char *kVersion = "0.1.1";
static const int kGameApi = 1;   // must match GV_GAME_API in src/main.c
// Shown on the splash and in About when not empty.
static const char *kKnownIssue = "";

// Ask hybrid-graphics laptops for the discrete GPU. NVIDIA Optimus and AMD
// switchable-graphics drivers read these from the process's .exe. The runtime
// exports the same pair (xboxrecomp d3d8_device.c), but the game is a DLL in
// this program, so the launcher has to carry them itself. A machine with one
// GPU ignores them.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

// ── Small helpers ───────────────────────────────────────────────

static std::string Utf8(const std::wstring &w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring Wide(const std::string &s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

static std::wstring Env(const wchar_t *name)
{
    wchar_t buf[4096];
    DWORD n = GetEnvironmentVariableW(name, buf, 4096);
    return (n > 0 && n < 4096) ? std::wstring(buf, n) : std::wstring();
}

static bool FileExists(const std::wstring &p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring Join(const std::wstring &a, const std::wstring &b)
{
    if (a.empty()) return b;
    wchar_t last = a.back();
    return (last == L'\\' || last == L'/') ? a + b : a + L"\\" + b;
}

static std::wstring Trim(const std::wstring &s)
{
    size_t b = s.find_first_not_of(L" \t\r\n\""), e = s.find_last_not_of(L" \t\r\n\"");
    return b == std::wstring::npos ? std::wstring() : s.substr(b, e - b + 1);
}

static std::wstring FullPath(const std::wstring &p)
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(p.c_str(), MAX_PATH * 4, buf, nullptr);
    return (n > 0 && n < MAX_PATH * 4) ? std::wstring(buf, n) : p;
}

static std::wstring ReadSmallFile(const std::wstring &p)
{
    FILE *f = _wfopen(p.c_str(), L"rb");
    if (!f) return {};
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return Wide(s);
}

// key=value lines, UTF-8. Used for settings.ini and the build's ready.txt.
static std::map<std::wstring, std::wstring> ReadKeyValues(const std::wstring &p)
{
    std::map<std::wstring, std::wstring> kv;
    std::wstring text = ReadSmallFile(p);
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = text.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = nl == std::wstring::npos ? text.size() : nl + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t eq = line.find(L'=');
        if (eq != std::wstring::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return kv;
}

// ── Paths and settings ──────────────────────────────────────────

struct Paths {
    std::wstring app, tools, data, logs, settings, python, script;
};
static Paths g_paths;
static std::wstring g_isoPath;
static FILE *g_log;

// The command line RecompLauncher passes (see the top of this file).
struct Cli {
    std::wstring data, game;
    bool prepare = false, play = false;
};
static Cli g_cli;

static void ParseCli()
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        // "--name value" or "--name=value"
        auto value = [&](const wchar_t *name, std::wstring &out) {
            size_t n = wcslen(name);
            if (a.compare(0, n, name) != 0) return false;
            if (a.size() == n) {
                if (i + 1 < argc) out = argv[++i];
                return true;
            }
            if (a[n] == L'=') { out = a.substr(n + 1); return true; }
            return false;
        };
        if (a == L"--prepare") g_cli.prepare = true;
        else if (a == L"--play") g_cli.play = true;
        else if (value(L"--data", g_cli.data)) {}
        else if (value(L"--game", g_cli.game)) {}
    }
    LocalFree(argv);
}

static void Log(const char *fmt, ...)
{
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static void InitPaths()
{
    wchar_t exe[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 4);
    std::wstring app = exe;
    app = app.substr(0, app.find_last_of(L"\\/"));
    g_paths.app = app;

    std::wstring tools = Env(L"GV_TOOLS");
    g_paths.tools = tools.empty() ? Join(app, L"tools") : FullPath(tools);

    std::wstring data = g_cli.data.empty() ? Env(L"GV_DATA") : g_cli.data;
    if (data.empty()) data = Join(Env(L"LOCALAPPDATA"), L"GunValkyrieRecomp");
    g_paths.data = FullPath(data);
    g_paths.logs = Join(g_paths.data, L"logs");
    g_paths.settings = Join(g_paths.data, L"settings.ini");
    g_paths.python = Join(g_paths.tools, L"python\\python.exe");
    g_paths.script = Join(g_paths.tools, L"project\\tools\\build_from_iso.py");

    CreateDirectoryW(g_paths.data.c_str(), nullptr);
    CreateDirectoryW(g_paths.logs.c_str(), nullptr);
}

// Settings. Three places the player chooses, each empty for its default:
//   the game folder   where the build extracts the disc and compiles the
//                     game (gun_valkyrie_game.dll and everything it is made
//                     from); <data>\game by default.
//   the saves folder  the runtime's XBOXRECOMP_SAVE_DIR: the Xbox's saves,
//                     and gv_mods.ini, the Mods settings; <data>\saves by
//                     default, NOT the runtime's own %LOCALAPPDATA%\xboxrecomp
//                     (it maps T:, U: and Z: to fixed folders inside it with
//                     no per-title level, so it would be shared with other
//                     recompiled titles).
//   the disc image    remembered so later launches go straight to the menu.
static std::wstring g_gameDir, g_saveDir;
static bool g_fullscreen;
// Aspect 16:9 on the Mods page: a wider view drawn into the same 640 x 480
// picture, so the window shows it 16:9 wide. The game posts this message to
// the frame when Aspect changes while it runs (gv_aspect_changed, src/main.c).
static bool g_wide;
static const UINT g_aspectMsg = RegisterWindowMessageW(L"GunValkyrieRecompAspect");
static HWND g_frame, g_view;          // the windows, further down
static void SetFullscreen(bool on);
static void LayoutView();

static std::wstring DefaultGameDir() { return Join(g_paths.data, L"game"); }
static std::wstring GameDir() { return g_gameDir.empty() ? DefaultGameDir() : g_gameDir; }
static std::wstring ReadyPath() { return Join(GameDir(), L"ready.txt"); }
static std::wstring DllPath() { return Join(GameDir(), L"build\\gun_valkyrie_game.dll"); }
static std::wstring DefaultSaveDir() { return Join(g_paths.data, L"saves"); }
static std::wstring SaveDir() { return g_saveDir.empty() ? DefaultSaveDir() : g_saveDir; }

static void LoadSettings()
{
    auto kv = ReadKeyValues(g_paths.settings);
    g_isoPath = kv[L"iso"];
    g_gameDir = kv[L"game"];
    g_saveDir = kv[L"saves"];
    g_fullscreen = kv[L"fullscreen"] == L"1";
    // Under RecompLauncher everything lives in its data folder, which it moves,
    // backs up and uninstalls with the game.
    if (!g_cli.data.empty()) { g_gameDir.clear(); g_saveDir.clear(); }
    if (g_cli.play && Env(L"RECOMPLAUNCHER_MODE") == L"bigpicture") g_fullscreen = true;
}

static void SaveSettings()
{
    FILE *f = _wfopen(g_paths.settings.c_str(), L"wb");
    if (!f) { Log("cannot write settings.ini"); return; }
    fprintf(f, "iso=%s\n", Utf8(g_isoPath).c_str());
    fprintf(f, "game=%s\n", Utf8(g_gameDir).c_str());
    fprintf(f, "saves=%s\n", Utf8(g_saveDir).c_str());
    fprintf(f, "fullscreen=%d\n", g_fullscreen ? 1 : 0);
    fclose(f);
}

// ── Mods ────────────────────────────────────────────────────────

// The game's own Mods page (MODS on the title screen, or Mods in the pause
// menu) keeps its settings in gv_mods.ini in the saved games folder, one
// key=value line each ('#' starts a comment), and reads that file once, as
// the game starts. The launcher's Mods page shows the same rows and edits
// the same lines, leaving the rest of the file alone, so the two pages
// always agree. A missing line means the game's default. Values, ranges and
// steps are the game's (src/mods/gv_mods.c).
static const char *const kMoveNames[4] = { "Original", "Turn and Run", "Aim and Run", "Strafe" };
static const char *const kMoveAbout[4] = {
    "The game's own controls: left and right on the stick turn you on the spot.",
    "You turn toward the stick and run that way. The right stick moves the camera.",
    "Run toward the stick while your aim stays on the reticle (your legs turn up to 40 degrees "
    "off it). The right stick moves the camera.",
    "You face the reticle and slide toward the stick. The right stick moves the camera.",
};
static const int kResLines[6] = { 480, 720, 960, 1080, 1440, 2160 };
static const char *const kResNames[6] = { "Original (480 lines)", "720p", "960p", "1080p", "1440p", "4K" };

struct GvMods {
    int move = 0;            // move=0..3
    bool freeLook = false;   // free_look=0/1 (always on with any style but Original)
    bool lookNormal = false; // look_y=normal/inverted (inverted is the game's)
    bool bumperFlips = false;// bumper_flips=0/1
    bool fps30 = false;      // frame_rate=60/30
    bool wide = false;       // aspect=4:3/16:9
    int fov = 0;             // fov=0 (the game's) or 60..100 in 5s
    bool hudHidden = false;  // hud=show/hide
    int hudSize = 100;       // hud_size=50..100 in 5s
    int res = 0;             // resolution=<lines>, as an index into kResLines
};
static GvMods g_mods;

static std::wstring ModsPath() { return Join(SaveDir(), L"gv_mods.ini"); }

// key=value lines with '#' comments, as the game reads them.
static std::map<std::string, std::string> ReadMods()
{
    std::map<std::string, std::string> kv;
    std::string text = Utf8(ReadSmallFile(ModsPath()));
    size_t pos = 0;
    auto trim = [](std::string t) {
        size_t b = t.find_first_not_of(" \t\r\n"), e = t.find_last_not_of(" \t\r\n");
        return b == std::string::npos ? std::string() : t.substr(b, e - b + 1);
    };
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        size_t eq = line.find('=');
        if (eq != std::string::npos) kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return kv;
}

static void LoadMods()
{
    auto kv = ReadMods();
    GvMods m;
    auto num = [&](const char *k, int def) { auto it = kv.find(k); return it == kv.end() ? def : atoi(it->second.c_str()); };
    auto str = [&](const char *k) { auto it = kv.find(k); return it == kv.end() ? std::string() : it->second; };
    m.move = num("move", 0);
    if (m.move < 0 || m.move > 3) m.move = 0;
    m.freeLook = num("free_look", 0) != 0;
    m.lookNormal = str("look_y") == "normal";
    m.bumperFlips = num("bumper_flips", 0) != 0;
    m.fps30 = num("frame_rate", 60) == 30;
    m.wide = str("aspect") == "16:9";
    m.fov = num("fov", 0);
    if (m.fov && (m.fov < 60 || m.fov > 100)) m.fov = 0;
    m.hudHidden = str("hud") == "hide";
    m.hudSize = num("hud_size", 100);
    if (m.hudSize < 50 || m.hudSize > 100) m.hudSize = 100;
    int lines = num("resolution", 480);
    for (int i = 0; i < 6; i++)
        if (kResLines[i] == lines) m.res = i;
    g_mods = m;
    g_wide = m.wide;   // the window's shape follows Aspect (see g_aspectMsg)
}

// Sets key=value lines in gv_mods.ini where they are (a line's comment goes
// with its old value), adds the missing ones at the end, and keeps every
// other line as it was.
static void WriteMods(const std::vector<std::pair<std::string, std::string>> &values)
{
    std::wstring path = ModsPath();
    std::string text = Utf8(ReadSmallFile(path)), out;
    std::vector<bool> done(values.size());
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        for (size_t i = 0; i < values.size(); i++) {
            std::string key = values[i].first + "=";
            if (line.compare(0, key.size(), key) == 0) {
                line = key + values[i].second;
                done[i] = true;
            }
        }
        out += line + "\r\n";
    }
    if (text.empty())
        out += "# Gun Valkyrie mods. The game's Mods page and the launcher's both edit this file.\r\n";
    for (size_t i = 0; i < values.size(); i++)
        if (!done[i]) out += values[i].first + "=" + values[i].second + "\r\n";
    CreateDirectoryW(SaveDir().c_str(), nullptr);   // the default exists only after a first game
    FILE *f = _wfopen(path.c_str(), L"wb");
    if (!f) { Log("cannot write %s", Utf8(path).c_str()); return; }
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
}

// Every row, as the game writes them.
static std::vector<std::pair<std::string, std::string>> ModLines(const GvMods &m)
{
    return {
        { "move", std::to_string(m.move) },
        { "free_look", m.freeLook ? "1" : "0" },
        { "look_y", m.lookNormal ? "normal" : "inverted" },
        { "bumper_flips", m.bumperFlips ? "1" : "0" },
        { "frame_rate", m.fps30 ? "30" : "60" },
        { "aspect", m.wide ? "16:9" : "4:3" },
        { "fov", std::to_string(m.fov) },
        { "hud", m.hudHidden ? "hide" : "show" },
        { "hud_size", std::to_string(m.hudSize) },
        { "resolution", std::to_string(kResLines[m.res]) },
    };
}

// The changed rows only, so a line the game wrote is left as it was.
static void SaveMods(const GvMods &before)
{
    auto a = ModLines(before), b = ModLines(g_mods);
    std::vector<std::pair<std::string, std::string>> changed;
    for (size_t i = 0; i < b.size(); i++)
        if (a[i].second != b[i].second) changed.push_back(b[i]);
    if (!changed.empty()) WriteMods(changed);
}

// Handed to the game through the CRT environment it shares with this program
// (see PrepareGame); read when it starts running. Everything else the game
// sets for itself in src/main.c, as the standalone exe it was tested as does
// (Breakdown's and Burnout's XBOXRECOMP_PFIFO_MAX_PENDING_PUTS=1024 is left at
// the runtime's default, which every Gun Valkyrie test ran with).
static void ApplyOptions()
{
    _wputenv_s(L"XBOXRECOMP_SAVE_DIR", SaveDir().c_str());
    // Under RecompLauncher the runtime's shader cache goes in the data folder
    // too (it would be %LOCALAPPDATA%\xboxrecomp-shaders, shared by every
    // recompiled title and left behind by an uninstall).
    if (!g_cli.data.empty()) {
        std::wstring cache = Join(g_paths.data, L"cache");
        CreateDirectoryW(cache.c_str(), nullptr);
        std::wstring shaders = Join(cache, L"shaders");
        CreateDirectoryW(shaders.c_str(), nullptr);
        _wputenv_s(L"XBOXRECOMP_SHADER_CACHE", shaders.c_str());
    }
    Log("options: game folder %s, saves %s", Utf8(GameDir()).c_str(), Utf8(SaveDir()).c_str());
}

static std::wstring BundleVersion()
{
    return Trim(ReadSmallFile(Join(g_paths.tools, L"VERSION")));
}

// The free space on the drive holding `dir` (or its nearest existing parent).
static unsigned long long FreeBytes(std::wstring dir)
{
    ULARGE_INTEGER avail;
    for (;;) {
        if (GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr)) return avail.QuadPart;
        size_t cut = dir.find_last_of(L"\\/");
        if (cut == std::wstring::npos || cut < 3) return 0;
        dir.resize(cut);
    }
}

// Makes the folder (and its parents) and checks a file can be written there.
static std::string PrepareFolder(const std::wstring &dir)
{
    if (dir.empty()) return "Choose a folder.";
    int r = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (r != ERROR_SUCCESS && r != ERROR_ALREADY_EXISTS && r != ERROR_FILE_EXISTS)
        return "That folder cannot be created (error " + std::to_string(r) + ").";
    std::wstring probe = Join(dir, L".gv-write-test");
    FILE *f = _wfopen(probe.c_str(), L"wb");
    if (!f) return "That folder cannot be written to.";
    fclose(f);
    DeleteFileW(probe.c_str());
    return {};
}

// ── The disc image ──────────────────────────────────────────────

// The Xbox filesystem's volume descriptor sits at sector 32 of the game
// partition, which starts at one of these offsets (trimmed image, or a full
// XGD1/2/3 dump). Same check as tools/xiso_extract.py.
static std::string ValidateIso(const std::wstring &path)
{
    if (path.empty()) return "Choose a file.";
    if (!FileExists(path)) return "That file does not exist.";
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return "That file cannot be read.";
    static const long long offsets[] = { 0, 0x18300000LL, 0x0FD90000LL, 0x02080000LL };
    static const char magic[] = "MICROSOFT*XBOX*MEDIA";
    bool ok = false;
    for (long long off : offsets) {
        char buf[sizeof magic - 1];
        if (_fseeki64(f, off + 32 * 2048, SEEK_SET) == 0 &&
            fread(buf, 1, sizeof buf, f) == sizeof buf &&
            memcmp(buf, magic, sizeof buf) == 0) { ok = true; break; }
    }
    fclose(f);
    return ok ? std::string() : "That is not an Xbox disc image.";
}

// A finished build in the game folder for this release of the launcher. The
// disc image only matters for building: a build plays even when the image
// has since moved or gone (as Breakdown's launcher, after its GitHub issue
// #1). A different image chosen in Options rebuilds through ForgetBuild.
static bool BuildIsReady()
{
    auto kv = ReadKeyValues(ReadyPath());
    return kv[L"version"] == BundleVersion() && FileExists(DllPath());
}

// Makes the next launch build again in the game folder (the files stay; the
// build reuses what it can).
static void ForgetBuild()
{
    DeleteFileW(ReadyPath().c_str());
    DeleteFileW(Join(GameDir(), L"stamps\\build.json").c_str());
}

// Keeps the newest `keep` logs named <prefix>-*.log (their names sort by time).
static void PruneLogs(const wchar_t *prefix, size_t keep)
{
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Join(g_paths.logs, std::wstring(prefix) + L"-*.log").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do names.push_back(fd.cFileName);
    while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + keep < names.size(); i++) DeleteFileW(Join(g_paths.logs, names[i]).c_str());
}

// ── The game DLL ────────────────────────────────────────────────

typedef int (*GameApiFn)(void);
typedef int (*GamePrepareFn)(const wchar_t *, const wchar_t *);
typedef void (*GameRunFn)(HWND);

static GameRunFn g_gameRun;
static std::string g_gameError;
static std::wstring g_gameLog;

static bool PrepareGame()
{
    // Options reach the game through the CRT environment, which the game DLL
    // shares (both link the UCRT), so its getenv sees them. ApplyOptions runs
    // again on Play, after any change made in the menu.
    ApplyOptions();
    // Its dependencies (d3d11, XAudio2, XInput, d3dcompiler) are system DLLs.
    HMODULE m = LoadLibraryExW(DllPath().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        g_gameError = "The game could not be loaded (error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    auto api = (GameApiFn)(void *)GetProcAddress(m, "gun_valkyrie_game_api");
    auto prepare = (GamePrepareFn)(void *)GetProcAddress(m, "gun_valkyrie_game_prepare");
    g_gameRun = (GameRunFn)(void *)GetProcAddress(m, "gun_valkyrie_game_run");
    if (!api || !prepare || !g_gameRun || api() != kGameApi) {
        g_gameError = "The built game does not match this launcher. Rebuild it.";
        g_gameRun = nullptr;
        return false;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"game-%04d%02d%02d-%02d%02d%02d.log",
             t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    g_gameLog = Join(g_paths.logs, name);
    // The game resolves game_files\ against its working directory.
    if (prepare(GameDir().c_str(), g_gameLog.c_str()) != 0) {
        g_gameError = "The game could not start. Details: " + Utf8(g_gameLog);
        g_gameRun = nullptr;
        return false;
    }
    return true;
}

// ── The build ───────────────────────────────────────────────────

// Runs build_from_iso.py and collects its progress lines: STAGE <key> <text>,
// PROGRESS <pct> <detail>, DONE <path>, ERROR <message> (then indented
// context). The whole output also goes to logs\build-<time>.log.
class Build {
public:
    std::mutex lock;
    std::string stage, stageText = "Starting", detail;
    float progress = 0.f;
    std::vector<std::string> errors;
    std::vector<std::string> seen;
    bool done = false, failed = false;
    std::wstring logPath;

    // reuse: no disc image, build again from the game files the last build kept.
    void Start(bool reuse = false)
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        swprintf(name, 64, L"build-%04d%02d%02d-%02d%02d%02d.log",
                 t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        logPath = Join(g_paths.logs, name);

        if (!FileExists(g_paths.python) || !FileExists(g_paths.script)) {
            Fail("The build tools are missing from the tools folder next to GunValkyrie.exe.");
            return;
        }
        SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
        HANDLE rd, wr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) { Fail("Could not start the build (pipe)."); return; }
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

        std::wstring cmd = L"\"" + g_paths.python + L"\" -u \"" + g_paths.script + L"\" " +
                           (reuse ? std::wstring(L"--reuse") : L"--iso \"" + g_isoPath + L"\"") +
                           L" --work \"" + GameDir() + L"\" --bundle \"" + g_paths.tools + L"\"";
        STARTUPINFOW si = {};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        CloseHandle(wr);
        if (ok) {
            // The build and everything it starts (zig, cmake, ninja) end with
            // this launcher: the job closes with the process.
            static HANDLE job;
            if (!job) {
                job = CreateJobObjectW(nullptr, nullptr);
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {};
                lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
            }
            if (job) AssignProcessToJobObject(job, pi.hProcess);
            ResumeThread(pi.hThread);
        }
        if (!ok) {
            CloseHandle(rd);
            Fail("Could not start the build (error " + std::to_string(GetLastError()) + ").");
            return;
        }
        Log("build started: %s", Utf8(cmd).c_str());
        CloseHandle(pi.hThread);
        std::thread([this, rd, proc = pi.hProcess] { Reader(rd, proc); }).detach();
    }

private:
    void Fail(const std::string &msg)
    {
        std::lock_guard<std::mutex> g(lock);
        failed = true;
        errors.push_back(msg);
        Log("build: %s", msg.c_str());
    }

    void Reader(HANDLE rd, HANDLE proc)
    {
        FILE *log = _wfopen(logPath.c_str(), L"wb");
        std::string pending;
        char buf[4096];
        DWORD n;
        while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n > 0) {
            if (log) { fwrite(buf, 1, n, log); fflush(log); }
            pending.append(buf, n);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                OnLine(line);
            }
        }
        CloseHandle(rd);
        WaitForSingleObject(proc, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(proc, &code);
        CloseHandle(proc);
        if (log) fclose(log);
        std::lock_guard<std::mutex> g(lock);
        if (!done && !failed) {
            failed = true;
            errors.push_back("The build stopped unexpectedly (exit " + std::to_string(code) + ").");
        }
        Log("build finished: exit %lu, %s", code, done ? "done" : "failed");
    }

    void OnLine(const std::string &line)
    {
        std::lock_guard<std::mutex> g(lock);
        auto rest = [&](size_t from) { return from < line.size() ? line.substr(from) : std::string(); };
        if (line.rfind("STAGE ", 0) == 0) {
            std::string r = rest(6);
            size_t sp = r.find(' ');
            stage = r.substr(0, sp);
            stageText = sp == std::string::npos ? stage : r.substr(sp + 1);
            seen.push_back(stage);
            progress = 0.f;
            detail.clear();
        } else if (line.rfind("PROGRESS ", 0) == 0) {
            std::string r = rest(9);
            size_t sp = r.find(' ');
            progress = (float)atof(r.substr(0, sp).c_str()) / 100.f;
            detail = sp == std::string::npos ? std::string() : r.substr(sp + 1);
        } else if (line.rfind("DONE ", 0) == 0) {
            done = true;
        } else if (line.rfind("ERROR ", 0) == 0) {
            failed = true;
            errors.push_back(rest(6));
        } else if (failed && line.rfind("  ", 0) == 0) {
            errors.push_back(line.substr(2));
            if (errors.size() > 14) errors.erase(errors.begin() + 1);
        }
    }
};

// ── Look ────────────────────────────────────────────────────────

// Gun Valkyrie's title screen: brass gearwork and copper on a deep blue-violet
// night, the logo and menu lit in a glowing teal, the cursor a glass tube
// with brass ends, purple sparks arcing behind. Drawn here with shapes and an
// installed font: nothing of the game's own art ships. The member names are
// shared with the other Xbox recomp launchers so the screens below read the
// same; Impact is simply "the accent colour" (the teal glow) here.
namespace Theme {
const ImVec4 Bg(0.05f, 0.04f, 0.10f, 1.f), Text(0.95f, 0.92f, 0.82f, 1.f),
    Dim(0.64f, 0.63f, 0.72f, 1.f), Steel(0.70f, 0.53f, 0.27f, 1.f), Impact(0.36f, 0.93f, 0.90f, 1.f),
    ImpactHot(0.75f, 1.00f, 0.98f, 1.f), Warn(1.00f, 0.76f, 0.30f, 1.f), Error(1.00f, 0.42f, 0.38f, 1.f),
    Spark(0.66f, 0.45f, 1.00f, 1.f),
    // The title: pale teal with a deep teal glow round it.
    TitleCore(0.72f, 1.00f, 0.99f, 1.f), TitleGlow(0.04f, 0.42f, 0.50f, 1.f),
    // Buttons are dark glass; the one under the cursor lights up as the tube.
    Btn(0.09f, 0.13f, 0.19f, 1.f), BtnHov(0.10f, 0.34f, 0.40f, 1.f), BtnAct(0.18f, 0.52f, 0.56f, 1.f),
    Border(0.58f, 0.45f, 0.24f, 1.f);
ImFont *Body, *Small, *Title, *Subtitle, *Ui;
float Scale = 1.f;

ImU32 Col(ImVec4 c, float alpha = 1.f)
{
    c.w *= alpha;
    return ImGui::GetColorU32(c);
}

// No font ships with the launcher (fonts are not ours to redistribute); use an
// installed face, ImGui's built-in one as the last resort.
void LoadFonts(float scale)
{
    ImGuiIO &io = ImGui::GetIO();
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    const wchar_t *faces[] = { L"segoeuib.ttf", L"arialbd.ttf", L"tahomabd.ttf", L"tahoma.ttf" };
    for (const wchar_t *face : faces) {
        std::wstring p = Join(Join(win, L"Fonts"), face);
        if (!FileExists(p)) continue;
        std::string u = Utf8(p);
        Body = io.Fonts->AddFontFromFileTTF(u.c_str(), 20.f * scale);
        Small = io.Fonts->AddFontFromFileTTF(u.c_str(), 15.f * scale);
        Subtitle = io.Fonts->AddFontFromFileTTF(u.c_str(), 34.f * scale);
        Ui = io.Fonts->AddFontFromFileTTF(u.c_str(), 26.f * scale);
        // The title face is Arial Black, heavy like the game's own logo; every
        // Windows install has it.
        std::wstring heavy = Join(Join(win, L"Fonts"), L"ariblk.ttf");
        Title = io.Fonts->AddFontFromFileTTF(Utf8(FileExists(heavy) ? heavy : p).c_str(), 80.f * scale);
        if (Body && Small && Subtitle && Ui && Title) return;
    }
    ImFontConfig cfg;
    cfg.SizePixels = 13.f * scale;
    Body = Small = Title = Subtitle = Ui = io.Fonts->AddFontDefault(&cfg);
}

void Push()
{
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Bg);
    ImGui::PushStyleColor(ImGuiCol_Text, Text);
    ImGui::PushStyleColor(ImGuiCol_Button, Btn);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, BtnHov);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, BtnAct);
    ImGui::PushStyleColor(ImGuiCol_Border, Border);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, Btn);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, BtnHov);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, BtnAct);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, Steel);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImpactHot);
    ImGui::PushStyleColor(ImGuiCol_CheckMark, Impact);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, Impact);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, Impact);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f * Scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.f * Scale, 9.f * Scale));
}

void Pop()
{
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(14);
}

// A full-window, undecorated page to draw a screen into.
bool BeginPage(const char *id)
{
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    return ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBringToFrontOnFocus);
}

void CentredText(const std::string &text, ImVec4 colour, ImFont *font = nullptr)
{
    if (font) ImGui::PushFont(font);
    float wrap = ImGui::GetWindowWidth() - 48.f * Scale;
    float w = ImGui::CalcTextSize(text.c_str()).x;
    if (w <= wrap) {
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - w) * 0.5f);
        ImGui::TextColored(colour, "%s", text.c_str());
    } else {
        ImGui::SetCursorPosX(24.f * Scale);
        ImGui::PushTextWrapPos(24.f * Scale + wrap);
        ImGui::TextColored(colour, "%s", text.c_str());
        ImGui::PopTextWrapPos();
    }
    if (font) ImGui::PopFont();
}

// The title screen's cursor on the last item: the glass lit teal (ImGui's
// hovered colour) with brass ends just outside it.
void TubeEnds()
{
    if (!ImGui::IsItemHovered() && !ImGui::IsItemFocused()) return;
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float cw = 9.f * Scale, inset = 3.f * Scale, r = 2.f * Scale;
    for (int side = 0; side < 2; side++) {
        float x0 = side ? b.x - inset : a.x - cw + inset, x1 = x0 + cw;
        dl->AddRectFilledMultiColor(ImVec2(x0, a.y - 2.f * Scale), ImVec2(x1, b.y + 2.f * Scale),
                                    Col(ImVec4(0.93f, 0.80f, 0.48f, 1.f)), Col(Steel), Col(Steel),
                                    Col(ImVec4(0.93f, 0.80f, 0.48f, 1.f)));
        dl->AddRect(ImVec2(x0, a.y - 2.f * Scale), ImVec2(x1, b.y + 2.f * Scale),
                    Col(ImVec4(0.30f, 0.20f, 0.08f, 1.f)), r);
    }
    dl->AddRect(a, b, Col(ImpactHot, 0.55f), 3.f * Scale, 0, 1.5f * Scale);
}

bool CentredButton(const char *label, float width, float height = 0.f)
{
    width *= Scale;
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - width) * 0.5f);
    bool pressed = ImGui::Button(label, ImVec2(width, height * Scale));
    TubeEnds();
    return pressed;
}

// Centred text with a glow: the text drawn in the glow colour at points
// around it, fading out, then the text itself on top.
void GlowText(const char *text, ImVec4 core, ImVec4 glow, ImFont *font, float thickness)
{
    ImGui::PushFont(font);
    ImVec2 size = ImGui::CalcTextSize(text);
    ImGui::SetCursorPosX(fmaxf(0.f, (ImGui::GetWindowWidth() - size.x) * 0.5f));
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (float r = thickness * Scale; r >= 0.5f; r -= 0.75f) {
        ImU32 t = Col(glow, 0.25f + 0.75f * (1.f - r / (thickness * Scale)));
        for (int i = 0; i < 16; i++) {
            float a = 6.2831853f * i / 16.f;
            dl->AddText(ImVec2(o.x + cosf(a) * r, o.y + sinf(a) * r), t, text);
        }
    }
    dl->AddText(o, Col(core), text);
    ImGui::Dummy(size);   // the draw list does not move the cursor
    ImGui::PopFont();
}

// GUN VALKYRIE glowing teal, and "Recompilation" in brass under it. The face
// sits high in a tall line; pull the second line up so the two read as one.
void Logo()
{
    GlowText("GUN VALKYRIE", TitleCore, TitleGlow, Title, 4.f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 8.f * Scale);
    CentredText("Recompilation", Steel, Subtitle);
}

void Gap(float h) { ImGui::Dummy(ImVec2(0.f, h * Scale)); }
} // namespace Theme

// The splash backdrop: brass gears turning slowly in the dark, meshed in
// pairs (the smaller one faster and the other way), and every few seconds a
// purple spark arcing across, as behind the game's own title.
class Gearwork {
    struct Gear { float x, y, r; int teeth; float speed, angle; };
    std::vector<Gear> gears;
    std::mt19937 rng{ std::random_device{}() };
    float sparkLeft = 0.f, nextSpark = 2.f;
    ImVec2 sparkA, sparkB;
    unsigned sparkSeed = 1;

    float Rand() { return std::uniform_real_distribution<float>(0.f, 1.f)(rng); }

    // A gear: teeth as a closed outline, a rim, a hub and spokes.
    static void DrawGear(ImDrawList *dl, ImVec2 c, float r, int teeth, float angle, ImU32 col, float th)
    {
        std::vector<ImVec2> pts;
        float ri = r * 0.86f;
        for (int i = 0; i < teeth; i++) {
            float a0 = angle + 6.2831853f * i / teeth, step = 6.2831853f / teeth;
            float a[4] = { a0, a0 + step * 0.18f, a0 + step * 0.42f, a0 + step * 0.60f };
            float rr[4] = { ri, r, r, ri };
            for (int k = 0; k < 4; k++) pts.push_back(ImVec2(c.x + cosf(a[k]) * rr[k], c.y + sinf(a[k]) * rr[k]));
        }
        dl->AddPolyline(pts.data(), (int)pts.size(), col, ImDrawFlags_Closed, th);
        dl->AddCircle(c, r * 0.62f, col, 0, th);
        dl->AddCircle(c, r * 0.16f, col, 0, th);
        for (int i = 0; i < 5; i++) {
            float a = angle + 6.2831853f * i / 5.f;
            dl->AddLine(ImVec2(c.x + cosf(a) * r * 0.16f, c.y + sinf(a) * r * 0.16f),
                        ImVec2(c.x + cosf(a) * r * 0.62f, c.y + sinf(a) * r * 0.62f), col, th);
        }
    }

public:
    void Draw(ImDrawList *dl, ImVec2 origin, ImVec2 size)
    {
        float dt = ImGui::GetIO().DeltaTime;
        dt = dt < 0.f ? 0.f : dt > 0.1f ? 0.1f : dt;
        if (gears.empty()) {
            // Positions and radii as fractions of the window's height, round
            // the edges so the text stays clear. Each second gear meshes with
            // the one before: placed at the sum of radii, turning the other
            // way at the ratio of radii.
            const float layout[][3] = { { 0.10f, 0.20f, 0.20f }, { 0.12f, 0.86f, 0.24f },
                                        { 0.92f, 0.16f, 0.17f }, { 0.88f, 0.84f, 0.22f } };
            float base = 0.12f;
            for (int i = 0; i < 4; i++) {
                Gear g = { layout[i][0], layout[i][1], layout[i][2], 14 + 4 * (i % 3),
                           (i % 2 ? -base : base) / layout[i][2] * 0.2f, Rand() * 6.28f };
                gears.push_back(g);
                float r2 = g.r * 0.55f, a = 0.6f + Rand() * 1.2f + (i >= 2 ? 3.14159f : 0.f);
                Gear m = { g.x + cosf(a) * (g.r + r2) * 0.95f * 0.75f, g.y + sinf(a) * (g.r + r2) * 0.95f,
                           r2, (int)(g.teeth * 0.55f), -g.speed * g.r / r2, Rand() * 6.28f };
                gears.push_back(m);
            }
        }
        float h = size.y;
        for (Gear &g : gears) {
            g.angle += g.speed * dt;
            ImVec2 c(origin.x + g.x * size.x, origin.y + g.y * h);
            DrawGear(dl, c, g.r * h, g.teeth, g.angle, Theme::Col(Theme::Steel, 0.22f), 1.6f * Theme::Scale);
        }

        // A spark: a jagged line between two edge points, flickering for a
        // moment, then nothing for a few seconds.
        nextSpark -= dt;
        if (nextSpark <= 0.f) {
            sparkLeft = 0.35f;
            nextSpark = 3.f + Rand() * 5.f;
            bool left = Rand() < 0.5f;
            sparkA = ImVec2(left ? 0.02f : 0.98f, 0.55f + Rand() * 0.4f);
            sparkB = ImVec2(left ? 0.25f + Rand() * 0.15f : 0.75f - Rand() * 0.15f, 0.62f + Rand() * 0.35f);
        }
        if (sparkLeft > 0.f) {
            sparkLeft -= dt;
            if (Rand() < 0.5f) sparkSeed = (unsigned)(Rand() * 1e6f);   // flicker: a new path now and then
            std::mt19937 path(sparkSeed);
            std::uniform_real_distribution<float> jit(-1.f, 1.f);
            std::vector<ImVec2> pts;
            const int n = 14;
            for (int i = 0; i <= n; i++) {
                float t = (float)i / n, j = (i == 0 || i == n) ? 0.f : jit(path) * 0.03f;
                pts.push_back(ImVec2(origin.x + (sparkA.x + (sparkB.x - sparkA.x) * t + j * 0.6f) * size.x,
                                     origin.y + (sparkA.y + (sparkB.y - sparkA.y) * t + j) * h));
            }
            float a = fminf(1.f, sparkLeft / 0.2f);
            dl->AddPolyline(pts.data(), (int)pts.size(), Theme::Col(Theme::Spark, 0.25f * a), 0, 6.f * Theme::Scale);
            dl->AddPolyline(pts.data(), (int)pts.size(), Theme::Col(ImVec4(0.92f, 0.86f, 1.f, 1.f), 0.85f * a), 0,
                            1.5f * Theme::Scale);
        }
    }
};

// ── Screens ─────────────────────────────────────────────────────

enum class Screen { Setup, Build, Splash, Restarting };
static Screen g_screen;
static Build *g_build;
static Gearwork g_gears;
static char g_isoInput[2048];
static std::string g_setupProblem;
static bool g_playRequested, g_focusPlay = true;

// The disk space a build takes in the game folder: the extracted disc and the
// compiled game with what it is made from, 988,468 KiB on the first full
// build (laptop, 2026-12-15). Twice that is asked for, for room to spare.
static const unsigned long long kBuildBytes = 2ull << 30;

static bool BrowseForIso(HWND owner, std::wstring &out)
{
    wchar_t file[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Xbox disc image (*.iso)\0*.iso\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH * 4;
    ofn.lpstrTitle = L"Choose your Gun Valkyrie disc image";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    out = file;
    return true;
}

static bool BrowseForFolder(HWND owner, const wchar_t *title, std::wstring &out)
{
    // The new-style folder dialog needs COM on this thread. Initialised here,
    // only when the dialog is used, so nothing else in the process changes.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    BROWSEINFOW bi = {};
    bi.hwndOwner = owner;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
    if (!id) return false;
    wchar_t path[MAX_PATH * 4];
    bool ok = SHGetPathFromIDListW(id, path) != FALSE;
    if (ok) out = FullPath(path);
    CoTaskMemFree(id);
    return ok;
}

static void StartBuild()
{
    delete g_build;   // a finished, failed build only; a running one is never replaced
    g_build = new Build();
    g_build->Start();
    g_screen = Screen::Build;
}

static std::string Gb(unsigned long long bytes)
{
    char t[32];
    snprintf(t, sizeof t, "%.1f GB", bytes / 1073741824.0);
    return t;
}

// One of the setup screen's folder rows: the folder, (default) when it is,
// and Choose / Use default.
static void FolderRow(const char *id, const char *title, const char *about, std::wstring &setting,
                      const std::wstring &shown, const wchar_t *dialog, float x, float w)
{
    using namespace Theme;
    ImGui::PushID(id);
    ImGui::SetCursorPosX(x);
    ImGui::TextColored(Impact, "%s", title);
    ImGui::SetCursorPosX(x);
    ImGui::PushFont(Small);
    ImGui::PushTextWrapPos(x + w);
    ImGui::TextColored(Dim, "%s", about);
    ImGui::SetCursorPosX(x);
    ImGui::TextColored(setting.empty() ? Dim : Text, "%s%s", Utf8(shown).c_str(),
                       setting.empty() ? "  (default)" : "");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::SetCursorPosX(x);
    std::wstring chosen;
    if (ImGui::Button("Choose folder...")) {
        if (BrowseForFolder(g_frame, dialog, chosen)) { setting = chosen; g_setupProblem.clear(); }
    }
    TubeEnds();
    if (!setting.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Use default")) { setting.clear(); g_setupProblem.clear(); }
        TubeEnds();
    }
    ImGui::PopID();
}

// First run: the disc image, the game folder and the saves folder.
static void DrawSetup(HWND hwnd)
{
    using namespace Theme;
    (void)hwnd;
    if (BeginPage("##setup")) {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        g_gears.Draw(ImGui::GetWindowDrawList(), vp->WorkPos, vp->WorkSize);
        float ww = ImGui::GetWindowWidth();
        float w = fminf(680.f * Scale, ww - 80.f * Scale), x = (ww - w) * 0.5f;
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() * 0.06f);
        Logo();
        Gap(14);
        CentredText("The game is rebuilt from your own disc, on this computer. Nothing is downloaded.", Dim, Small);
        Gap(18);

        ImGui::SetCursorPosX(x);
        ImGui::TextColored(Impact, "Your disc image");
        ImGui::SetCursorPosX(x);
        ImGui::PushFont(Small);
        ImGui::TextColored(Dim, "Gun Valkyrie (USA), an Xbox disc image (.iso).");
        ImGui::PopFont();
        ImGui::SetCursorPosX(x);
        ImGui::SetNextItemWidth(w - 130.f * Scale);
        if (ImGui::InputTextWithHint("##isopath", "C:\\path\\to\\Gun Valkyrie (USA).iso", g_isoInput,
                                     sizeof g_isoInput))
            g_setupProblem.clear();
        ImGui::SameLine();
        std::wstring picked;
        if (ImGui::Button("Browse...", ImVec2(120.f * Scale, 0.f)) && BrowseForIso(g_frame, picked)) {
            snprintf(g_isoInput, sizeof g_isoInput, "%s", Utf8(picked).c_str());
            g_setupProblem.clear();
        }
        TubeEnds();
        Gap(16);

        std::string need = "Where the recompiled game is built and kept: about 1 GB (" + Gb(kBuildBytes) +
                           " free while building). That drive has " + Gb(FreeBytes(GameDir())) + " free.";
        FolderRow("game", "Game folder", need.c_str(), g_gameDir, GameDir(),
                  L"Choose the folder for the recompiled Gun Valkyrie", x, w);
        Gap(16);
        FolderRow("saves", "Saved games folder",
                  "Your saves and the Mods settings. A small folder; keep it somewhere you back up.",
                  g_saveDir, SaveDir(), L"Choose the folder for your Gun Valkyrie saved games", x, w);
        Gap(22);

        ImGui::PushFont(Ui);
        if (CentredButton("Build the game", 300.f, 54.f)) {
            std::wstring iso = FullPath(Trim(Wide(g_isoInput)));
            g_setupProblem = ValidateIso(iso);
            if (g_setupProblem.empty()) {
                std::string p = PrepareFolder(GameDir());
                if (!p.empty()) g_setupProblem = "Game folder: " + p;
                else if (FreeBytes(GameDir()) < kBuildBytes)
                    g_setupProblem = "The game folder's drive needs about " + Gb(kBuildBytes) + " free.";
                else if (!(p = PrepareFolder(SaveDir())).empty())
                    g_setupProblem = "Saved games folder: " + p;
            }
            if (g_setupProblem.empty()) {
                g_isoPath = iso;
                SaveSettings();
                LoadMods();   // the saves folder's own gv_mods.ini, if it has one
                Log("setup: disc %s, game folder %s, saves %s", Utf8(g_isoPath).c_str(),
                    Utf8(GameDir()).c_str(), Utf8(SaveDir()).c_str());
                StartBuild();
            }
        }
        if (g_focusPlay) { ImGui::SetItemDefaultFocus(); g_focusPlay = false; }
        ImGui::PopFont();
        if (!g_setupProblem.empty()) {
            Gap(8);
            CentredText(g_setupProblem, Error);
        }
    }
    ImGui::End();
}

static void DrawBuild()
{
    using namespace Theme;
    static const std::pair<const char *, const char *> stages[] = {
        { "extract", "Extract the game from your disc" },
        { "stage", "Prepare the recompiler" },
        { "lift", "Recompile the game code" },
        { "compile", "Compile" },
        { "ready", "Ready" },
    };
    bool again = false, setup = false, done = false;
    if (BeginPage("##build")) {
        std::lock_guard<std::mutex> g(g_build->lock);
        float w = ImGui::GetWindowWidth();
        float col = fminf(620.f * Scale, w - 80.f * Scale), x = (w - col) * 0.5f;
        bool failed = g_build->failed;
        done = g_build->done;
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() * 0.10f);
        GlowText("GUN VALKYRIE", TitleCore, TitleGlow, Title, 4.f);
        CentredText(failed ? "The build did not finish" : "Building the game from your disc", failed ? Error : Dim);
        CentredText("This happens once. Later launches go straight to the menu.", Dim, Small);
        Gap(26);

        for (auto &s : stages) {
            bool current = g_build->stage == s.first && !failed && !done;
            bool seen = false;
            for (auto &k : g_build->seen) seen |= k == s.first;
            bool finished = (seen && !current) || done;
            ImGui::SetCursorPosX(x);
            ImGui::TextColored(current ? Impact : finished ? Text : Dim, "%s  %s",
                               finished ? "+" : current ? ">" : "-", s.second);
        }
        Gap(18);
        ImGui::SetCursorPosX(x);
        if (!failed) {
            ImGui::ProgressBar(done ? 1.f : g_build->progress, ImVec2(col, 0.f),
                               done ? "Done" : g_build->stageText.c_str());
            ImGui::SetCursorPosX(x);
            ImGui::PushFont(Small);
            std::string d = g_build->detail.size() > 90 ? g_build->detail.substr(0, 90) + "..." : g_build->detail;
            ImGui::TextColored(Dim, "%s", d.c_str());
            ImGui::PopFont();
        } else {
            ImGui::PushFont(Small);
            for (auto &e : g_build->errors) {
                ImGui::SetCursorPosX(x);
                ImGui::PushTextWrapPos(x + col);
                ImGui::TextColored(Error, "%s", e.c_str());
                ImGui::PopTextWrapPos();
            }
            Gap(8);
            ImGui::SetCursorPosX(x);
            ImGui::PushTextWrapPos(x + col);
            ImGui::TextColored(Dim, "Full log: %s", Utf8(g_build->logPath).c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            Gap(14);
            again = CentredButton("Try again", 380.f);
            Gap(6);
            setup = CentredButton("Change the disc image or folders", 380.f);
        }
    }
    ImGui::End();

    // Acted on outside the lock: StartBuild replaces the build it guards.
    if (done) g_screen = Screen::Restarting;
    else if (again) StartBuild();
    else if (setup) {
        snprintf(g_isoInput, sizeof g_isoInput, "%s", Utf8(g_isoPath).c_str());
        g_setupProblem.clear();
        g_focusPlay = true;
        g_screen = Screen::Setup;
    }
}

enum class SplashPage { Main, Mods, Options, About };
static SplashPage g_page = SplashPage::Main;

static void OpenFolder(const std::wstring &dir)
{
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);   // the default exists only after a first game
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void BackButton()
{
    using namespace Theme;
    Gap(18);
    ImGui::PushFont(Ui);
    if (CentredButton("Back", 200.f, 46.f)) { g_page = SplashPage::Main; g_focusPlay = true; }
    ImGui::PopFont();
}

// The Mods rows as on the game's own page: with a row selected, left and
// right step it, and A (Enter, Space) steps it on, round to the start. The
// row takes those keys while it is selected, so they neither move the cursor
// sideways nor open the slider's type-in box. The mouse still drags it.
static bool RowKeys(int &v, int lo, int hi)
{
    if (!ImGui::IsItemFocused() || ImGui::IsItemActive()) return false;
    ImGuiID id = ImGui::GetItemID();
    static const ImGuiKey less[] = { ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft };
    static const ImGuiKey more[] = { ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight };
    static const ImGuiKey step[] = { ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown };
    int was = v;
    for (ImGuiKey k : less) {
        ImGui::SetKeyOwner(k, id);
        if (ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, id) && v > lo) v--;
    }
    for (ImGuiKey k : more) {
        ImGui::SetKeyOwner(k, id);
        if (ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, id) && v < hi) v++;
    }
    for (ImGuiKey k : step) {
        ImGui::SetKeyOwner(k, id);
        if (ImGui::IsKeyPressed(k, ImGuiInputFlags_None, id)) v = v < hi ? v + 1 : lo;
    }
    return v != was;
}

// Set on the way into a page: its first row takes the cursor.
static bool g_focusPage;

// The game's Mods page, row for row; see LoadMods. In the game's three
// groups, in a panel that scrolls. One row each: the name, its control on
// the right, and what it does underneath.
static void DrawMods()
{
    using namespace Theme;
    float w = fminf(720.f * Scale, ImGui::GetWindowWidth() - 60.f * Scale);
    float x0 = (ImGui::GetWindowWidth() - w) * 0.5f;
    float pad = 14.f * Scale, x = pad, iw = w - 2.f * pad - ImGui::GetStyle().ScrollbarSize;
    float cx = x + iw * 0.42f, cw = iw * 0.58f;
    GvMods before = g_mods;
    auto name = [&](const char *text) {
        ImGui::SetCursorPosX(x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Text, "%s", text);
        ImGui::SameLine(cx);
        ImGui::SetNextItemWidth(cw);
    };
    auto about = [&](const char *text) {
        ImGui::SetCursorPosX(x);
        ImGui::PushFont(Small);
        ImGui::PushTextWrapPos(x + iw);
        ImGui::TextColored(Dim, "%s", text);
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        Gap(6);
    };
    auto section = [&](const char *title) {
        Gap(8);
        ImGui::SetCursorPosX(x);
        ImGui::TextColored(Impact, "%s", title);
        ImGui::SetCursorPosX(x);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + iw, p.y), Col(Border, 0.6f));
        Gap(6);
    };
    // Two named choices as a slider the pad can move left and right.
    auto choice = [&](const char *id, bool &value, const char *off, const char *on) {
        int i = value ? 1 : 0;
        ImGui::SliderInt(id, &i, 0, 1, i ? on : off);
        RowKeys(i, 0, 1);
        value = i != 0;
    };
    char t[64];

    CentredText("Mods", Impact);
    CentredText("The same settings as the game's own Mods page (MODS on the title screen, or Mods in "
                "the pause menu). Changes here apply when you press Play.", Dim, Small);
    Gap(8);

    ImGui::SetCursorPosX(x0);
    float h = ImGui::GetContentRegionAvail().y - 140.f * Scale;
    // Flattened, so the pad moves from row to row across the panel's edge
    // and B still means Back rather than "leave the panel".
    if (ImGui::BeginChild("##mods", ImVec2(w, h), ImGuiChildFlags_NavFlattened)) {
        section("Controls");

        name("Movement");
        ImGui::SliderInt("##move", &g_mods.move, 0, 3, kMoveNames[g_mods.move]);
        RowKeys(g_mods.move, 0, 3);
        // Selected, not activated: SetKeyboardFocusHere would open the
        // slider's type-in box, and the arrows would then move a text cursor.
        if (g_focusPage) {
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::SetNavCursorVisible(true);
            g_focusPage = false;
        }
        about(kMoveAbout[g_mods.move]);

        name("Free Camera");
        if (g_mods.move != 0) {
            bool on = true;
            ImGui::BeginDisabled();
            choice("##free", on, "Off", "On");
            ImGui::EndDisabled();
            about("On with every movement style but Original, which has it as a choice.");
        } else {
            choice("##free", g_mods.freeLook, "Off", "On");
            about("The right stick moves the camera on its own, with the game's own controls.");
        }

        name("Look Up/Down");
        choice("##looky", g_mods.lookNormal, "Inverted (original)", "Normal");
        about("Normal: push up to look up. Inverted is the game's own.");

        name("Bumper Flips");
        choice("##flips", g_mods.bumperFlips, "Off (original)", "On");
        about("In play, the left and right bumpers flip left and right, both together flip back; the "
              "map and the timer move to the D-pad.");

        section("Display");

        name("Frame Rate");
        choice("##fps", g_mods.fps30, "60 (original)", "30");
        about("30 shows every other frame; the game runs at the same speed.");

        name("Aspect");
        choice("##aspect", g_mods.wide, "4:3 (original)", "16:9");
        about("16:9 shows more to the sides, not a stretch, in a 16:9 window.");

        // Game (0), then 60 to 100 in fives.
        int fovPos = g_mods.fov ? (g_mods.fov - 55) / 5 : 0;
        if (fovPos) snprintf(t, sizeof t, "%d degrees", g_mods.fov);
        else snprintf(t, sizeof t, "Game (original)");
        name("Field of View");
        bool fovSet = ImGui::SliderInt("##fov", &fovPos, 0, 9, t);
        if (RowKeys(fovPos, 0, 9) || fovSet) g_mods.fov = fovPos ? 55 + 5 * fovPos : 0;
        about("Across the screen at 4:3; 16:9 widens from there. Game is the game's own, about 75 in play.");

        name("HUD");
        choice("##hud", g_mods.hudHidden, "Shown (original)", "Hidden");
        about("Hidden: no gauges, radar or counters.");

        int hudPos = (g_mods.hudSize - 50) / 5;
        if (g_mods.hudSize == 100) snprintf(t, sizeof t, "100%%%% (original)");
        else snprintf(t, sizeof t, "%d%%%%", g_mods.hudSize);
        name("HUD Size");
        bool hudSet = ImGui::SliderInt("##hudsize", &hudPos, 0, 10, t);
        if (RowKeys(hudPos, 0, 10) || hudSet) g_mods.hudSize = 50 + 5 * hudPos;
        about("Smaller HUD pieces, each kept at its corner or edge.");

        section("Enhancements");

        name("Resolution");
        ImGui::SliderInt("##res", &g_mods.res, 0, 5, kResNames[g_mods.res]);
        RowKeys(g_mods.res, 0, 5);
        about("The lines the game is drawn with. Higher is sharper and needs a faster graphics card.");
    }
    ImGui::EndChild();

    Gap(8);
    ImGui::SetCursorPosX(x0);
    if (ImGui::Button("Set to defaults")) g_mods = GvMods();
    TubeEnds();

    if (g_mods.wide != before.wide) {
        g_wide = g_mods.wide;
        LayoutView();
    }
    SaveMods(before);
    BackButton();
}

// After a change of disc image or game folder: a fresh process, which builds
// if the folder has no build for this release and plays it if it has. The
// game prepared at start-up came from the old folder (and Windows will not
// let the build replace a loaded DLL).
static bool g_restartPending;

static void DrawOptions(HWND hwnd)
{
    using namespace Theme;
    (void)hwnd;
    float w = fminf(680.f * Scale, ImGui::GetWindowWidth() - 80.f * Scale);
    float x = (ImGui::GetWindowWidth() - w) * 0.5f;
    auto note = [&](const char *text) {
        ImGui::SetCursorPosX(x);
        ImGui::PushFont(Small);
        ImGui::PushTextWrapPos(x + w);
        ImGui::TextColored(Dim, "%s", text);
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    };

    CentredText("Options", Impact);
    Gap(14);

    ImGui::SetCursorPosX(x);
    if (ImGui::Checkbox("Full screen", &g_fullscreen)) {
        SetFullscreen(g_fullscreen);
        SaveSettings();
    }
    note("F11 or Alt+Enter switches at any time, in the game as well.");

    Gap(20);
    ImGui::SetCursorPosX(x);
    ImGui::TextColored(Text, "Disc image");
    ImGui::SetCursorPosX(x);
    ImGui::PushFont(Small);
    ImGui::PushTextWrapPos(x + w);
    ImGui::TextColored(Text, "%s", Utf8(g_isoPath).c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::SetCursorPosX(x);
    std::wstring picked;
    if (ImGui::Button("Choose a different image...") && BrowseForIso(g_frame, picked)) {
        std::string problem = ValidateIso(picked);
        if (!problem.empty()) g_setupProblem = problem;
        else if (FullPath(picked) != g_isoPath) {
            g_isoPath = FullPath(picked);
            SaveSettings();
            ForgetBuild();   // this folder's build is of the other image
            g_restartPending = true;
            Log("disc image changed: %s", Utf8(g_isoPath).c_str());
        }
    }
    TubeEnds();

    Gap(20);
    ImGui::SetCursorPosX(x);
    ImGui::TextColored(Text, "Game folder");
    ImGui::SetCursorPosX(x);
    ImGui::PushFont(Small);
    ImGui::PushTextWrapPos(x + w);
    ImGui::TextColored(g_gameDir.empty() ? Dim : Text, "%s%s", Utf8(GameDir()).c_str(),
                       g_gameDir.empty() ? "  (default)" : "");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::SetCursorPosX(x);
    std::wstring dir;
    if (ImGui::Button("Choose folder...##game") &&
        BrowseForFolder(g_frame, L"Choose the folder for the recompiled Gun Valkyrie", dir) && dir != GameDir()) {
        std::string problem = PrepareFolder(dir);
        if (!problem.empty()) g_setupProblem = "Game folder: " + problem;
        else {
            g_gameDir = dir;
            SaveSettings();
            g_restartPending = true;
            Log("game folder changed: %s", Utf8(GameDir()).c_str());
        }
    }
    TubeEnds();
    ImGui::SameLine();
    if (ImGui::Button("Open folder##game")) OpenFolder(GameDir());
    TubeEnds();
    if (!g_gameDir.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Use default##game")) {
            g_gameDir.clear();
            SaveSettings();
            g_restartPending = true;
        }
        TubeEnds();
    }
    note("A folder without the game gets a new build (about 1 GB); one that has it is used as it is. "
         "The old folder is left as it was; delete it yourself to free the space.");

    Gap(20);
    ImGui::SetCursorPosX(x);
    ImGui::TextColored(Text, "Saved games folder");
    ImGui::SetCursorPosX(x);
    ImGui::PushFont(Small);
    ImGui::PushTextWrapPos(x + w);
    ImGui::TextColored(g_saveDir.empty() ? Dim : Text, "%s%s", Utf8(SaveDir()).c_str(),
                       g_saveDir.empty() ? "  (default)" : "");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::SetCursorPosX(x);
    if (ImGui::Button("Choose folder...##saves") &&
        BrowseForFolder(g_frame, L"Choose the folder for your Gun Valkyrie saved games", dir)) {
        std::string problem = PrepareFolder(dir);
        if (!problem.empty()) g_setupProblem = "Saved games folder: " + problem;
        else {
            g_saveDir = dir;
            LoadMods();   // that folder's own gv_mods.ini, if it has one
            LayoutView();
            SaveSettings();
            Log("save folder changed: %s", Utf8(SaveDir()).c_str());
        }
    }
    TubeEnds();
    ImGui::SameLine();
    if (ImGui::Button("Open folder##saves")) OpenFolder(SaveDir());
    TubeEnds();
    if (!g_saveDir.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Use default##saves")) { g_saveDir.clear(); LoadMods(); LayoutView(); SaveSettings(); }
        TubeEnds();
    }
    note("Saves already made are not moved. To keep them, copy the contents of the old folder into "
         "the new one. The Mods settings live here too.");

    if (!g_setupProblem.empty()) {
        Gap(10);
        CentredText(g_setupProblem, Error, Small);
    }
    if (g_restartPending) {
        bool ready = BuildIsReady();
        Gap(14);
        CentredText(ready ? "The game in this folder is used from the next start."
                          : "The game has to be built for this disc image or folder.", Warn, Small);
        Gap(4);
        ImGui::PushFont(Ui);
        if (CentredButton(ready ? "Restart now" : "Build now", 260.f, 46.f)) g_screen = Screen::Restarting;
        ImGui::PopFont();
    }
    BackButton();
}

static void AboutItem(const char *name, const char *text)
{
    using namespace Theme;
    ImGui::TextColored(Text, "%s", name);
    ImGui::Indent(18.f * Scale);
    ImGui::TextColored(Dim, "%s", text);
    ImGui::Unindent(18.f * Scale);
    ImGui::Dummy(ImVec2(0.f, 4.f * Scale));
}

static void AboutSection(const char *title)
{
    using namespace Theme;
    ImGui::Dummy(ImVec2(0.f, 10.f * Scale));
    ImGui::TextColored(Impact, "%s", title);
    ImGui::Separator();
}

static void DrawAbout()
{
    using namespace Theme;
    CentredText("About Recompilation", Impact);
    CentredText(std::string("v") + kVersion, Dim, Small);
    Gap(10);

    float w = fminf(760.f * Scale, ImGui::GetWindowWidth() - 60.f * Scale);
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - w) * 0.5f);
    float h = ImGui::GetContentRegionAvail().y - 90.f * Scale;
    if (ImGui::BeginChild("##about", ImVec2(w, h))) {
        ImGui::PushTextWrapPos(w - 24.f * Scale);

        // First, not last: a warning nobody scrolls to is a warning nobody reads.
        AboutSection("Work in progress");
        ImGui::TextColored(Warn, "This is an early recompilation and it has not been played through. "
                                 "Expect problems, including ones that can block progress. Save often, "
                                 "and keep more than one save.");
        if (*kKnownIssue) ImGui::TextColored(Warn, "Known issue: %s", kKnownIssue);

        AboutSection("Recompilation");
        AboutItem("xboxrecomp", "by sp00nznet -- the Xbox static recompiler and runtime this is built on "
                                "(MIT). This project uses a fork of it. Not affiliated with or endorsed "
                                "by them.");
        AboutItem("xemu", "the open-source Xbox emulator (GPL-2.0-or-later). The runtime's graphics and "
                          "audio hardware code is derived from it, and it is the reference this port is "
                          "checked against.");

        AboutSection("Original game");
        AboutItem("Gun Valkyrie", "developed by Smilebit and published by Sega (2002). All game code, "
                                  "assets and trademarks belong to their respective owners. This launcher "
                                  "distributes none of them -- it rebuilds the game from the disc you "
                                  "already own, on your own computer.");

        AboutSection("Libraries and tools");
        AboutItem("dsp56300", "by Matt Borgerson (MIT) -- runs the game's own audio DSP programs, as in xemu");
        AboutItem("Dear ImGui", "by Omar Cornut and contributors (MIT) -- this launcher's interface");
        AboutItem("Capstone", "disassembly framework (BSD) -- reads the game's code during the build");
        AboutItem("Python", "by the Python Software Foundation (PSF License) -- runs the build");
        AboutItem("Zig", "by the Zig Software Foundation (MIT) -- the C compiler for the build");
        AboutItem("CMake and Ninja", "by Kitware (BSD-3-Clause) and the Ninja authors (Apache-2.0)");

        Gap(8);
        ImGui::TextColored(Dim, "Licenses differ between components. See each project's own license for "
                                "the terms that apply to it.");
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();

    BackButton();
}

static void DrawSplash(HWND hwnd)
{
    using namespace Theme;
    if (BeginPage("##splash")) {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        g_gears.Draw(dl, vp->WorkPos, vp->WorkSize);
        float h = ImGui::GetWindowHeight();

        if (g_page != SplashPage::Main) {
            // A dark plate over the whole backdrop: these pages are for reading.
            dl->AddRectFilled(vp->WorkPos, ImVec2(vp->WorkPos.x + vp->WorkSize.x,
                                                  vp->WorkPos.y + vp->WorkSize.y), Col(Bg, 0.90f));
            ImGui::SetCursorPosY(34.f * Scale);
            if (g_page == SplashPage::Mods) DrawMods();
            else if (g_page == SplashPage::Options) DrawOptions(hwnd);
            else DrawAbout();
            // B on the pad, or Escape, goes back -- unless a slider or text
            // field is being edited, where the same key means "stop editing".
            if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                              ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
                g_page = SplashPage::Main;
                g_focusPlay = true;
            }
            ImGui::End();
            return;
        }

        ImGui::SetCursorPosY(h * 0.12f);
        // A dark plate behind the title so the gears never fight the text.
        ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(ImVec2(vp->WorkPos.x, p.y - 16.f * Scale),
                          ImVec2(vp->WorkPos.x + vp->WorkSize.x, p.y + 150.f * Scale), Col(Bg, 0.82f));
        Logo();
        Gap(30);

        // Sized and spaced as in the other recomp launchers.
        const float bw = 320.f, bh = 54.f;
        ImGui::PushFont(Ui);
        if (g_gameRun) {
            if (CentredButton("Play Game", bw, bh)) g_playRequested = true;
        } else {
            ImGui::PushFont(Small);
            CentredText(g_gameError, Error);
            ImGui::PopFont();
            Gap(10);
            // The failed DLL may still be loaded, and Windows will not let the
            // build replace a loaded DLL: rebuild from a fresh process instead.
            if (CentredButton("Rebuild the game", bw, bh)) {
                ForgetBuild();
                g_screen = Screen::Restarting;
            }
        }
        // Something is selected on arrival, so a pad user need not press a
        // direction first to find out the menu is there.
        if (g_focusPlay) { ImGui::SetItemDefaultFocus(); ImGui::SetKeyboardFocusHere(-1); g_focusPlay = false; }
        Gap(6);
        if (CentredButton("Mods", bw, bh)) { LoadMods(); g_page = SplashPage::Mods; g_focusPage = true; }
        Gap(6);
        if (CentredButton("Options", bw, bh)) { g_setupProblem.clear(); g_page = SplashPage::Options; }
        Gap(6);
        if (CentredButton("About", bw, bh)) g_page = SplashPage::About;
        Gap(6);
        if (CentredButton("Exit", bw, bh)) PostQuitMessage(0);
        ImGui::PopFont();

        ImGui::SetCursorPosY(h - 70.f * Scale);
        if (*kKnownIssue)
            CentredText(std::string("Known issue in ") + kVersion + ": " + kKnownIssue, Warn, Small);
        else
            Gap(18);
        CentredText(std::string("v") + kVersion + "  -  rebuilt from your own disc; no game data is included.",
                    Dim, Small);
    }
    ImGui::End();
}

// ── Window and Direct3D ─────────────────────────────────────────

static ID3D11Device *g_device;
static ID3D11DeviceContext *g_context;
static IDXGISwapChain *g_swap;
static ID3D11RenderTargetView *g_rtv;
static bool g_menuLive;   // the menu owns the window's swap chain
static bool g_gameLive;   // the game DLL owns the window

static void CreateRtv()
{
    ID3D11Texture2D *back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

static bool CreateDevice(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &got, &g_context);
    if (FAILED(hr)) { Log("D3D11 device creation failed: 0x%08lX", (unsigned long)hr); return false; }
    // Alt+Enter is ours (borderless full screen); DXGI's own would switch the
    // display mode.
    IDXGIFactory *factory = nullptr;
    if (SUCCEEDED(g_swap->GetParent(__uuidof(IDXGIFactory), (void **)&factory))) {
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        factory->Release();
    }
    CreateRtv();
    return true;
}

// Two windows. The frame is the top-level window the user sees, moves and
// makes full screen; it is black. The view is a child of it, kept at the
// game's 4:3 (16:9 with Aspect 16:9) and centred, and is what the menu and then
// the game draw into. The game's swap chain is a fixed size that DXGI
// stretches over its window, so drawing into the frame itself would squash
// the picture on any screen of another shape; the bars come from the frame
// showing round it.
static WINDOWPLACEMENT g_windowed = { sizeof(WINDOWPLACEMENT) };

static void LayoutView()
{
    RECT c;
    GetClientRect(g_frame, &c);
    int fw = c.right, fh = c.bottom;
    if (!g_view || fw <= 0 || fh <= 0) return;
    int aw = g_wide ? 16 : 4, ah = g_wide ? 9 : 3;
    int w = fw, h = fw * ah / aw;
    if (h > fh) { h = fh; w = fh * aw / ah; }
    SetWindowPos(g_view, nullptr, (fw - w) / 2, (fh - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Aspect switched in the game: a window that is neither full screen nor
// maximised takes the new shape at the height it has, kept within its
// monitor's work area; then the view is laid out again (bars otherwise).
// A full-screen window takes it when it leaves full screen.
static bool g_fitPending;
static void FitFrame()
{
    LONG_PTR style = GetWindowLongPtrW(g_frame, GWL_STYLE);
    RECT c, w;
    MONITORINFO mi = { sizeof mi };
    g_fitPending = !(style & WS_OVERLAPPEDWINDOW);
    if (g_fitPending || IsZoomed(g_frame) || IsIconic(g_frame)) return;
    GetClientRect(g_frame, &c);
    GetWindowRect(g_frame, &w);
    GetMonitorInfoW(MonitorFromWindow(g_frame, MONITOR_DEFAULTTONEAREST), &mi);
    int aw = g_wide ? 16 : 4, ah = g_wide ? 9 : 3;
    int ch = c.bottom, cw = ch * aw / ah;
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRect(&r, (DWORD)style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int maxw = mi.rcWork.right - mi.rcWork.left;
    if (ww > maxw) {   // too wide: the same shape, narrower and lower
        int extra = ww - cw;
        cw = maxw - extra;
        ch = cw * ah / aw;
        ww = maxw;
        wh = ch + (wh - c.bottom);
    }
    int x = w.left;
    if (x + ww > mi.rcWork.right) x = mi.rcWork.right - ww;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    SetWindowPos(g_frame, nullptr, x, w.top, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Borderless full screen on whichever monitor the window is on: no display
// mode change, so switching is instant and other windows stay where they are.
static void SetFullscreen(bool on)
{
    LONG_PTR style = GetWindowLongPtrW(g_frame, GWL_STYLE);
    bool is = !(style & WS_OVERLAPPEDWINDOW);
    if (on == is) return;
    if (on) {
        MONITORINFO mi = { sizeof mi };
        GetWindowPlacement(g_frame, &g_windowed);
        GetMonitorInfoW(MonitorFromWindow(g_frame, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrW(g_frame, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(g_frame, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(g_frame, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_frame, &g_windowed);
        SetWindowPos(g_frame, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                                  SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        if (g_fitPending) FitFrame();
    }
    LayoutView();
    SetFocus(g_view);
}

static LRESULT CALLBACK FrameProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_aspectMsg && msg == g_aspectMsg) {
        g_wide = wp != 0;
        Log(g_wide ? "Aspect 16:9: the window is 16:9" : "Aspect 4:3: the window is 4:3");
        FitFrame();
        LayoutView();
        return 0;
    }
    switch (msg) {
    case WM_SIZE:
        LayoutView();
        return 0;
    case WM_SETFOCUS:
        if (g_view) SetFocus(g_view);   // keys go to the view, menu and game alike
        return 0;
    case WM_ERASEBKGND: {
        RECT c;
        GetClientRect(hwnd, &c);
        FillRect((HDC)wp, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU) return 0;   // Alt alone must not open a menu
        break;
    case WM_CLOSE:
        // While the game runs, its own handler on the view flushes its logs
        // and ends the process.
        if (g_view) SendMessageW(g_view, WM_CLOSE, 0, 0);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Hand the window to the game: everything the menu drew with goes, so the
// game's own device can create its swap chain on the same window.
static void ReleaseMenu()
{
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_menuLive = false;
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    if (g_context) { g_context->ClearState(); g_context->Flush(); }
    if (g_swap) { g_swap->Release(); g_swap = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

// The view's procedure. In the game the game's own procedure sits in front
// of this one and passes on what it does not handle, so F11 and Alt+Enter
// work there too.
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    bool altEnter = msg == WM_SYSKEYDOWN && wp == VK_RETURN && (lp & (1 << 29));
    if ((msg == WM_KEYDOWN && wp == VK_F11) || altEnter) {
        if (!(lp & (1 << 30))) {   // not a key repeat
            g_fullscreen = !g_fullscreen;
            SetFullscreen(g_fullscreen);
            SaveSettings();
        }
        return 0;
    }
    if (msg == WM_SYSCHAR && wp == '\r') return 0;   // no beep for Alt+Enter
    if (g_menuLive && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
    case WM_SIZE:
        // g_swap, not g_menuLive: a saved full screen is applied at start-up
        // after the device exists but before ImGui is up, and skipping the
        // resize then left the swap chain at the windowed size, so the menu
        // was laid out for the screen and drawn off to the right (Windows test PC,
        // 2026-10-13). g_swap is released before the game takes the window.
        if (g_swap && wp != SIZE_MINIMIZED) {
            if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
            g_swap->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
            CreateRtv();
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU) return 0;   // Alt alone must not open a menu
        break;
    case WM_MOUSEACTIVATE:
        SetFocus(hwnd);
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI GameThread(LPVOID hwnd)
{
    Log("game started");
    g_gameRun((HWND)hwnd);   // never returns; closing the window ends the process
    return 0;
}

// ── RecompLauncher's setup step: --prepare ──────────────────────

// One line on standard output, which RecompLauncher reads as UTF-8 (also in the log).
static void Out(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 3) n = (int)sizeof buf - 3;
    Log("prepare: %.*s", n, buf);
    buf[n++] = '\n';
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, buf, (DWORD)n, &w, nullptr);
}

// How far along the whole build is, from the stage it is in. The weights are
// rough (the compile is most of the time); the numbers only drive a bar.
static float OverallProgress(const std::string &stage, float inStage, bool done)
{
    if (done) return 1.f;
    static const struct { const char *name; float from, to; } k[] = {
        { "extract", 0.00f, 0.08f }, { "stage", 0.08f, 0.12f },
        { "lift", 0.12f, 0.40f },    { "compile", 0.40f, 1.00f },
    };
    for (auto &s : k)
        if (stage == s.name) return s.from + (s.to - s.from) * std::min(1.f, std::max(0.f, inStage));
    return 0.f;
}

// Builds the game without a window. 0: built (or already built); 1: could not
// build, with the reason on the last lines; 2: the disc image is not right.
static int RunPrepare()
{
    Out("progress 0 Starting");
    if (BuildIsReady()) {
        Out("progress 1 Already built");
        return 0;
    }
    bool reuse = false;
    if (g_cli.game.empty()) {
        // No disc image given: RecompLauncher leaves it out when it rebuilds
        // for a new release and the player's copy is gone.
        if (!FileExists(Join(GameDir(), L"game_files\\default.xbe"))) {
            Out("The game cannot be built without your disc image: choose it again.");
            return 1;
        }
        reuse = true;
    } else {
        g_isoPath = FullPath(g_cli.game);
        std::string bad = ValidateIso(g_isoPath);
        if (!bad.empty()) {
            Out("wrong-input game %s Choose your Gun Valkyrie (USA) .iso.", bad.c_str());
            return 2;
        }
    }
    std::string folder = PrepareFolder(GameDir());
    if (!folder.empty()) {
        Out("%s", folder.c_str());
        return 1;
    }
    if (FreeBytes(GameDir()) < kBuildBytes) {
        Out("There is not enough free space to build the game: it needs about 2 GB free on this drive.");
        return 1;
    }
    ApplyOptions();

    Build build;
    build.Start(reuse);
    std::string lastText;
    float lastShown = -1.f;
    for (;;) {
        Sleep(250);
        std::string stage, text, detail;
        std::vector<std::string> errors;
        float p;
        bool done, failed;
        std::wstring logPath;
        {
            std::lock_guard<std::mutex> g(build.lock);
            stage = build.stage; text = build.stageText; detail = build.detail;
            p = build.progress; done = build.done; failed = build.failed;
            errors = build.errors; logPath = build.logPath;
        }
        if (failed) {
            for (auto &e : errors) Out("%s", e.c_str());
            Out("The build did not finish. Log: %s", Utf8(logPath).c_str());
            return 1;
        }
        if (done) {
            Out("progress 1 Ready to play");
            return 0;
        }
        float overall = OverallProgress(stage, p, done);
        if (text != lastText || overall - lastShown >= 0.01f) {
            Out("progress %.3f %s", overall, text.c_str());
            lastText = text;
            lastShown = overall;
        }
    }
}

static void Restart()
{
    // The fresh process prepares the game before it touches Direct3D (see the
    // top of this file).
    wchar_t exe[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 4);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        Log("restart failed: %lu", GetLastError());
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    // Per-monitor DPI awareness, looked up so the exe still starts on systems
    // without it.
    typedef BOOL(WINAPI * SetCtxFn)(HANDLE);
    if (auto set = (SetCtxFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                    "SetProcessDpiAwarenessContext"))
        set((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */);

    ParseCli();
    InitPaths();
    g_log = _wfopen(Join(g_paths.logs, L"launcher.log").c_str(), L"ab");
    Log("Gun Valkyrie launcher %s; tools %s; data %s", kVersion, Utf8(g_paths.tools).c_str(),
        Utf8(g_paths.data).c_str());
    LoadSettings();
    LoadMods();   // the game's own Mods page may have changed them; Aspect sets the window's shape

    // Order matters: prepare the game, if it is built, before any Direct3D.
    // No disc image yet (or it has moved): the setup screen. A disc image
    // and no finished build for it in the game folder: build.
    PruneLogs(L"game", 10);
    PruneLogs(L"build", 10);
    if (g_cli.prepare) {
        int rc = RunPrepare();
        Log("launcher exiting (prepare: exit %d)", rc);
        ExitProcess(rc);
    }
    bool haveIso = !g_isoPath.empty() && ValidateIso(g_isoPath).empty();
    if (BuildIsReady()) {
        if (PrepareGame()) Log("game prepared; log %s", Utf8(g_gameLog).c_str());
        else Log("prepare failed: %s", g_gameError.c_str());
        g_screen = Screen::Splash;
    } else if (haveIso && PrepareFolder(GameDir()).empty()) {
        g_screen = Screen::Build;
    } else {
        snprintf(g_isoInput, sizeof g_isoInput, "%s", Utf8(g_isoPath).c_str());
        g_screen = Screen::Setup;
    }

    WNDCLASSEXW fc = { sizeof fc };
    fc.lpfnWndProc = FrameProc;
    fc.hInstance = inst;
    fc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    fc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    fc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    fc.lpszClassName = L"GunValkyrieFrame";
    RegisterClassExW(&fc);

    WNDCLASSEXW wc = { sizeof wc };
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"GunValkyrieLauncher";
    RegisterClassExW(&wc);

    // 4:3, the game's own shape (16:9 with Aspect 16:9), so there are no bars
    // in a window. Sized to the primary monitor's DPI and kept within its work
    // area.
    HDC screen = GetDC(nullptr);
    float scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, screen);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int aw = g_wide ? 16 : 4, ah = g_wide ? 9 : 3;
    int ch = (int)(720 * scale), cw = ch * aw / ah;
    int maxH = (work.bottom - work.top) * 9 / 10;
    if (ch > maxH) { ch = maxH; cw = ch * aw / ah; }
    if (cw > (work.right - work.left) * 9 / 10) { cw = (work.right - work.left) * 9 / 10; ch = cw * ah / aw; }
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_frame = CreateWindowExW(0, fc.lpszClassName, L"Gun Valkyrie Recompilation", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr,
                              nullptr, inst, nullptr);
    HWND hwnd = g_frame ? CreateWindowExW(0, wc.lpszClassName, L"Gun Valkyrie Recompilation", WS_CHILD | WS_VISIBLE, 0, 0,
                                          cw, ch, g_frame, nullptr, inst, nullptr)
                        : nullptr;
    g_view = hwnd;
    LayoutView();
    if (!hwnd || !CreateDevice(hwnd)) {
        MessageBoxW(nullptr, L"Gun Valkyrie could not open its window (Direct3D 11 is required).",
                    L"Gun Valkyrie", MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_frame, SW_SHOWDEFAULT);
    if (g_fullscreen) SetFullscreen(true);
    UpdateWindow(g_frame);
    SetFocus(g_view);

    typedef UINT(WINAPI * DpiForWindowFn)(HWND);
    if (auto dpiFor = (DpiForWindowFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"))
        scale = dpiFor(g_frame) / 96.f;
    Theme::Scale = scale;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;   // nothing to remember between runs
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    Theme::LoadFonts(scale);
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    g_menuLive = true;

    if (g_screen == Screen::Build) StartBuild();
    // Testing aid: GV_AUTOPLAY=1 presses Play as soon as the splash is up.
    // --play (RecompLauncher) does the same.
    if (g_screen == Screen::Splash && g_gameRun && (g_cli.play || Env(L"GV_AUTOPLAY") == L"1"))
        g_playRequested = true;

    MSG msg;
    for (;;) {
        if (g_gameLive) {
            // The game draws on its own threads; this thread only delivers the
            // window's messages (the game's handler sits in front of ours).
            BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        bool quit = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit) break;
        if (IsIconic(hwnd)) { Sleep(50); continue; }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        Theme::Push();
        ImGui::PushFont(Theme::Body);
        switch (g_screen) {
        case Screen::Setup: DrawSetup(hwnd); break;
        case Screen::Build: DrawBuild(); break;
        case Screen::Splash: DrawSplash(hwnd); break;
        case Screen::Restarting:
            if (Theme::BeginPage("##restart")) {
                ImGui::SetCursorPosY(ImGui::GetWindowHeight() * 0.45f);
                Theme::CentredText("Starting Gun Valkyrie...", Theme::Text);
            }
            ImGui::End();
            break;
        }
        ImGui::PopFont();
        Theme::Pop();
        ImGui::Render();

        const float bg[4] = { Theme::Bg.x, Theme::Bg.y, Theme::Bg.z, 1.f };
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, bg);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);

        if (g_screen == Screen::Restarting) {
            Log("restarting");
            Restart();
            break;
        }
        if (g_playRequested) {
            g_playRequested = false;
            ApplyOptions();
            ReleaseMenu();
            g_gameLive = true;
            HANDLE t = CreateThread(nullptr, 16u << 20, GameThread, hwnd, STACK_SIZE_PARAM_IS_A_RESERVATION,
                                    nullptr);
            if (t) CloseHandle(t);
            else { Log("could not start the game thread: %lu", GetLastError()); break; }
        }
    }

    if (g_menuLive) ReleaseMenu();
    if (IsWindow(g_frame)) DestroyWindow(g_frame);
    Log("launcher exiting");
    // The game, once prepared, has threads of its own; end them with us.
    ExitProcess(0);
}
