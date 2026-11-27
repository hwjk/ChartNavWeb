#include "core/FileUtil.h"
#include "demo/DemoCharts.h"
#include "demo/DemoWorld.h"
#include "server/AirportSource.h"
#include "server/Log.h"
#include "server/ServerStack.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winreg.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};

BOOL WINAPI consoleHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT ||
        type == CTRL_SHUTDOWN_EVENT) {
        g_stop.store(true);
        return TRUE;
    }
    return FALSE;
}

std::filesystem::path executableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::filesystem::path(buffer).parent_path();
}

std::wstring widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        needed);
    return wide;
}

struct Options {
    int port = 0;
    std::filesystem::path xplaneRoot;
    std::filesystem::path chartsDir;
    std::filesystem::path dataDir;
    std::filesystem::path webDir;
    bool noBrowser = false;
    bool noDemoCharts = false;
    bool demo = false;
    bool help = false;
};

// Browsing charts without X-Plane must not require apt.dat; the airport map and
// calibration references stay unavailable until an X-Plane installation is
// supplied.
class BrowseOnlyAirportSource final : public chartnav::IAirportSource {
public:
    bool ready() const override { return true; }
    std::string status() const override {
        return "未检测到 X-Plane：仅浏览航图，机场地图与校准参考不可用";
    }
    std::shared_ptr<const chartnav::AirportInfo> get(std::string_view,
                                                     std::string& error) override {
        error = "未检测到 X-Plane，机场数据不可用";
        return {};
    }
    std::size_t count() const override { return 0; }
};

void printUsage() {
    std::printf(
        "ChartNav Web 外部服务器 %s\n"
        "\n"
        "用法: chartnav_serve [选项]\n"
        "\n"
        "  --port <端口>       固定端口（默认读取 Data/config.json，首次为 8091）\n"
        "  --xplane <目录>     指定 X-Plane 安装目录（默认自动检测；找不到时只浏览航图）\n"
        "  --demo              演示模式（内置机场与模拟飞行，不使用包内 Charts）\n"
        "  --charts <目录>     航图目录（默认 <插件目录>/Charts；演示模式为 <exe目录>/chartnav-demo/Charts）\n"
        "  --data <目录>       数据目录（默认 <插件目录>/Data；演示模式为 <exe目录>/chartnav-demo/Data）\n"
        "  --web <目录>        网页资源目录（默认使用插件目录中的 web/）\n"
        "  --no-demo-charts    演示模式不生成演示航图\n"
        "  --no-browser        启动后不自动打开浏览器\n"
        "  --help              显示本帮助\n"
        "\n"
        "真实模式监听本机 127.0.0.1 的 UDP 遥测端口，等待 X-Plane 插件发送飞行数据；\n"
        "网页、航图、证书与 HTTPS 全部由本程序提供，插件进程内不再运行任何服务器。\n"
        "未检测到 X-Plane 时仍读取本包 Charts 供浏览，机场地图与校准参考不可用；\n"
        "需要内置机场与模拟飞行时请显式加 --demo。\n",
        CHARTNAV_VERSION);
}

bool readPort(const std::wstring& value, int& port) {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(value.c_str(), &end, 10);
    if (end == value.c_str() || *end != L'\0' || parsed < 0 || parsed > 65535) {
        return false;
    }
    port = static_cast<int>(parsed);
    return true;
}

std::filesystem::path defaultWebDirectory(const std::filesystem::path& exeDir,
                                          const std::filesystem::path& pluginRoot) {
    std::error_code ec;
    const std::filesystem::path installed = pluginRoot / "web";
    if (std::filesystem::is_directory(installed, ec)) {
        return installed;
    }
    const std::filesystem::path beside = exeDir / "web";
    if (std::filesystem::is_directory(beside, ec)) {
        return beside;
    }
#ifdef CHARTNAV_WEB_SOURCE_DIR
    const std::filesystem::path sourceWeb = chartnav::fsutil::pathFromUtf8(CHARTNAV_WEB_SOURCE_DIR);
    if (std::filesystem::is_directory(sourceWeb, ec)) {
        return sourceWeb;
    }
#endif
    return (exeDir / ".." / ".." / "web").lexically_normal();
}

bool looksLikeXplaneRoot(const std::filesystem::path& root) {
    if (root.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(root / "X-Plane.exe", ec) ||
           std::filesystem::is_regular_file(root / "X-Plane 12.exe", ec) ||
           std::filesystem::is_directory(root / "Resources" / "plugins", ec);
}

// The server usually runs from an extracted package outside X-Plane, so also
// find the simulator by its running process, Steam libraries and common paths.
std::filesystem::path xplaneRootFromRunningProcess() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::filesystem::path root;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"X-Plane.exe") != 0) {
                continue;
            }
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                               entry.th32ProcessID);
            if (!process) {
                continue;
            }
            std::wstring buffer(MAX_PATH, L'\0');
            DWORD length = static_cast<DWORD>(buffer.size());
            if (QueryFullProcessImageNameW(process, 0, buffer.data(), &length)) {
                root = std::filesystem::path(buffer.substr(0, length)).parent_path();
            }
            CloseHandle(process);
            if (!root.empty()) {
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return root;
}

std::filesystem::path steamRootFromRegistry() {
    wchar_t buffer[1024] = {};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                     RRF_RT_REG_SZ, nullptr, buffer, &size) == ERROR_SUCCESS) {
        return std::filesystem::path(buffer);
    }
    return {};
}

std::vector<std::filesystem::path> steamLibraryRoots() {
    std::vector<std::filesystem::path> roots;
    const std::filesystem::path steam = steamRootFromRegistry();
    if (steam.empty()) {
        return roots;
    }
    roots.push_back(steam);
    std::ifstream input(steam / "steamapps" / "libraryfolders.vdf");
    std::string line;
    while (std::getline(input, line)) {
        const std::string lower = chartnav::fsutil::toLowerAscii(line);
        const std::size_t key = lower.find("\"path\"");
        if (key == std::string::npos) {
            continue;
        }
        const std::size_t first = line.find('"', key + 6);
        if (first == std::string::npos) {
            continue;
        }
        const std::size_t second = line.find('"', first + 1);
        if (second == std::string::npos) {
            continue;
        }
        std::string value = line.substr(first + 1, second - first - 1);
        std::string unescaped;
        unescaped.reserve(value.size());
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (value[i] == '\\' && i + 1 < value.size() && value[i + 1] == '\\') {
                unescaped.push_back('\\');
                ++i;
            } else {
                unescaped.push_back(value[i]);
            }
        }
        if (!unescaped.empty()) {
            roots.push_back(chartnav::fsutil::pathFromUtf8(unescaped));
        }
    }
    return roots;
}

std::vector<std::filesystem::path> commonXplaneCandidates() {
    std::vector<std::filesystem::path> roots;
    const DWORD drives = GetLogicalDrives();
    for (wchar_t letter = L'C'; letter <= L'Z'; ++letter) {
        if ((drives & (1u << (letter - L'A'))) == 0) {
            continue;
        }
        const std::wstring drive = std::wstring(1, letter) + L":\\";
        if (GetDriveTypeW(drive.c_str()) != DRIVE_FIXED) {
            continue;
        }
        const std::filesystem::path base(drive);
        for (const wchar_t* name : {L"X-Plane 11", L"X-Plane 12"}) {
            roots.push_back(base / name);
        }
        for (const wchar_t* library : {L"SteamLibrary", L"Games"}) {
            for (const wchar_t* name : {L"X-Plane 11", L"X-Plane 12"}) {
                roots.push_back(base / library / "steamapps" / "common" / name);
            }
        }
        for (const wchar_t* name : {L"X-Plane 11", L"X-Plane 12"}) {
            roots.push_back(base / "Program Files (x86)" / "Steam" / "steamapps" / "common" /
                            name);
        }
    }
    return roots;
}

// <X-Plane>/Resources/plugins/ChartNav Web/tools/chartnav_serve.exe
std::filesystem::path detectXplaneRoot(const std::filesystem::path& exeDir) {
    const std::filesystem::path pluginRoot = exeDir.parent_path();
    const std::filesystem::path relativeCandidate =
        pluginRoot.parent_path().parent_path().parent_path();
    if (looksLikeXplaneRoot(relativeCandidate)) {
        return relativeCandidate;
    }

    const std::filesystem::path running = xplaneRootFromRunningProcess();
    if (looksLikeXplaneRoot(running)) {
        return running;
    }

    for (const std::filesystem::path& library : steamLibraryRoots()) {
        for (const wchar_t* name : {L"X-Plane 11", L"X-Plane 12"}) {
            const std::filesystem::path candidate =
                library / "steamapps" / "common" / name;
            if (looksLikeXplaneRoot(candidate)) {
                return candidate;
            }
        }
    }
    for (const std::filesystem::path& candidate : commonXplaneCandidates()) {
        if (looksLikeXplaneRoot(candidate)) {
            return candidate;
        }
    }
    return {};
}

std::filesystem::path detectPluginRoot(const std::filesystem::path& exeDir) {
    std::error_code ec;
    const std::filesystem::path beside = exeDir.parent_path();
    if (std::filesystem::is_directory(beside / "web", ec)) {
        return beside;
    }
#ifdef CHARTNAV_WEB_SOURCE_DIR
    const std::filesystem::path sourceRoot =
        chartnav::fsutil::pathFromUtf8(CHARTNAV_WEB_SOURCE_DIR).parent_path();
    if (std::filesystem::is_directory(sourceRoot / "web", ec)) {
        return sourceRoot;
    }
#endif
    return beside;
}

std::filesystem::path resolvePdfium(const std::filesystem::path& exeDir,
                                    const std::filesystem::path& pluginRoot) {
    std::error_code ec;
    for (const auto& candidate :
         {exeDir / "pdfium.dll", pluginRoot / "tools" / "pdfium.dll",
          pluginRoot / "64" / "pdfium.dll"}) {
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
#ifdef CHARTNAV_PDFIUM_BUILD_PATH
    return chartnav::fsutil::pathFromUtf8(CHARTNAV_PDFIUM_BUILD_PATH);
#else
    return {};
#endif
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"ChartNav Web Server");
    Options options;
    const std::filesystem::path exeDir = executableDirectory();
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
            options.help = true;
        } else if (arg == L"--port") {
            if (!hasValue || !readPort(argv[++i], options.port)) {
                std::fprintf(stderr, "无效的端口参数\n");
                return 2;
            }
        } else if (arg == L"--xplane") {
            if (!hasValue) {
                std::fprintf(stderr, "--xplane 需要一个目录\n");
                return 2;
            }
            options.xplaneRoot = argv[++i];
        } else if (arg == L"--charts") {
            if (!hasValue) {
                std::fprintf(stderr, "--charts 需要一个目录\n");
                return 2;
            }
            options.chartsDir = argv[++i];
        } else if (arg == L"--data") {
            if (!hasValue) {
                std::fprintf(stderr, "--data 需要一个目录\n");
                return 2;
            }
            options.dataDir = argv[++i];
        } else if (arg == L"--web") {
            if (!hasValue) {
                std::fprintf(stderr, "--web 需要一个目录\n");
                return 2;
            }
            options.webDir = argv[++i];
        } else if (arg == L"--no-browser") {
            options.noBrowser = true;
        } else if (arg == L"--no-demo-charts") {
            options.noDemoCharts = true;
        } else if (arg == L"--demo") {
            options.demo = true;
        } else {
            std::fprintf(stderr, "未知参数: %ls\n", arg.c_str());
            printUsage();
            return 2;
        }
    }
    if (options.help) {
        printUsage();
        return 0;
    }

    const std::filesystem::path pluginRoot = detectPluginRoot(exeDir);
    const std::filesystem::path demoRoot = exeDir / "chartnav-demo";
    std::filesystem::path xplaneRoot = options.xplaneRoot;
    if (!options.demo && xplaneRoot.empty()) {
        xplaneRoot = detectXplaneRoot(exeDir);
    }
    const bool live = !options.demo;
    const bool browseOnly = live && xplaneRoot.empty();
    if (live && !browseOnly) {
        std::error_code existsError;
        if (!std::filesystem::is_directory(xplaneRoot, existsError)) {
            std::fprintf(stderr, "X-Plane 目录不存在: %ls\n", xplaneRoot.c_str());
            return 2;
        }
    }

    const std::filesystem::path dataRoot = live ? pluginRoot : demoRoot;
    if (options.chartsDir.empty()) {
        options.chartsDir = dataRoot / "Charts";
    }
    if (options.dataDir.empty()) {
        options.dataDir = dataRoot / "Data";
    }
    if (options.webDir.empty()) {
        options.webDir = defaultWebDirectory(exeDir, pluginRoot);
    }
    std::error_code ec;
    std::filesystem::create_directories(options.chartsDir, ec);
    std::filesystem::create_directories(options.dataDir, ec);
    chartnav::logInit(options.dataDir / "chartnav-serve.log");
    chartnav::logBanner(std::string("ChartNav Web server ") + CHARTNAV_VERSION);

    HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    if (!comInitialized && comResult != RPC_E_CHANGED_MODE) {
        chartnav::logError("COM init failed: 0x%08lX", static_cast<unsigned long>(comResult));
    }

    if (live) {
        if (browseOnly) {
            chartnav::logInfo("Browse-only mode: X-Plane installation not detected");
        } else {
            chartnav::logInfo("Live mode: X-Plane %s",
                              chartnav::fsutil::pathToUtf8(xplaneRoot).c_str());
        }
        chartnav::logInfo("Charts %s", chartnav::fsutil::pathToUtf8(options.chartsDir).c_str());
        chartnav::logInfo("Data %s", chartnav::fsutil::pathToUtf8(options.dataDir).c_str());
        chartnav::logInfo("Web %s", chartnav::fsutil::pathToUtf8(options.webDir).c_str());
    } else {
        chartnav::logInfo("Demo mode: built-in airport and simulated flight");
    }

    if (!live && !options.noDemoCharts) {
        std::string demoError;
        if (!chartnav::generateDemoCharts(options.chartsDir, demoError)) {
            chartnav::logError("演示航图生成失败: %s", demoError.c_str());
            std::fprintf(stderr, "演示航图生成失败: %s\n", demoError.c_str());
            if (comInitialized) {
                CoUninitialize();
            }
            chartnav::logShutdown();
            return 1;
        }
        chartnav::logInfo("Demo charts generated: %s",
                          chartnav::fsutil::pathToUtf8(options.chartsDir).c_str());
    }

    chartnav::ServerStack stack;
    if (!live) {
        stack.setAirportSource(chartnav::makeDemoAirportSource());
    } else if (browseOnly) {
        stack.setAirportSource(std::make_unique<BrowseOnlyAirportSource>());
    }

    chartnav::ServerStackOptions serverOptions;
    serverOptions.pluginRoot = dataRoot;
    serverOptions.xplaneRoot = live ? xplaneRoot : std::filesystem::path{};
    serverOptions.chartsDir = options.chartsDir;
    serverOptions.dataDir = options.dataDir;
    serverOptions.webDir = options.webDir;
    serverOptions.pdfiumPath = resolvePdfium(exeDir, pluginRoot);
    serverOptions.version = CHARTNAV_VERSION;
    serverOptions.portOverride = options.port;
    serverOptions.listenTelemetry = live;

    std::string error;
    if (!stack.start(serverOptions, error)) {
        chartnav::logError("Startup failed: %s", error.c_str());
        std::fprintf(stderr, "启动失败: %s\n", error.c_str());
        if (comInitialized) {
            CoUninitialize();
        }
        chartnav::logShutdown();
        return 1;
    }

    chartnav::DemoWorld world;
    if (live) {
        chartnav::logInfo("Waiting for plugin telemetry on udp://127.0.0.1:%d",
                          stack.config().ipcPort);
    } else {
        world.startFlight(stack);
        chartnav::logInfo("Demo flight around ZBAD active (destination ZBAA)");
    }

    std::printf("\nChartNav Web 外部服务器 %s 已启动\n\n", CHARTNAV_VERSION);
    for (const std::string& url : stack.urls()) {
        std::printf("  %s\n", url.c_str());
    }
    if (live) {
        std::printf("\n等待 X-Plane 插件遥测：udp://127.0.0.1:%d\n",
                    stack.config().ipcPort);
        if (browseOnly) {
            std::printf("未检测到 X-Plane：仅浏览本包 Charts，机场地图与校准参考不可用。\n");
        }
        std::printf("插件只发送飞行数据；网页、航图与 HTTPS 都由本程序提供。\n");
        std::printf("关闭本窗口或按 Ctrl+C 停止网页服务器。\n");
    } else {
        std::printf("\n演示模式：内置机场与模拟飞行。按 Ctrl+C 停止。\n");
    }
    std::printf("手机与电脑连接同一 Wi-Fi 时，使用上面的局域网地址。\n");
    if (!options.noBrowser) {
        // Loopback HTTP avoids a certificate warning when the browser opens.
        std::string target = stack.server() && stack.server()->httpPort() > 0
                                 ? "http://127.0.0.1:" +
                                       std::to_string(stack.server()->httpPort()) + "/"
                                 : stack.url();
        if (!target.empty()) {
            const std::wstring url = widen(target);
            ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    SetConsoleCtrlHandler(consoleHandler, TRUE);
    while (!g_stop.load(std::memory_order_relaxed)) {
        Sleep(150);
    }

    chartnav::logInfo("Shutting down");
    world.stopFlight();
    stack.stop();
    if (comInitialized) {
        CoUninitialize();
    }
    chartnav::logShutdown();
    return 0;
}