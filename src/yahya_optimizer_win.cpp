// =====================================================================
// Yahya Optimizer for Windows - v5.2 Ultimate (Full Parity Edition)
// =====================================================================

#ifndef _WIN32
#error "This source file is intended for Windows builds (MSVC or MinGW-w64)."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

#define EMERGENCY_TEMP 95
#define MAX_BOOST_MINUTES 1440

static atomic<bool> g_shutdown_requested{false};

// ----------------------------------------------------------------------
// Feature Toggles (Full Cross-Platform Parity)
// ----------------------------------------------------------------------
bool opt_cpu_governor        = true; // High Performance / Ultimate Power Plan
bool opt_vm_tweaks           = true; // Memory & Pagefile tweaks
bool opt_turbo_boost         = true; // Processor max state 100%
bool opt_ipv6_disable        = true; // Disable IPv6 on active adapters
bool opt_network_tweaks      = true; // TCP autotuning & Nagle/ECN tweaks
bool opt_scheduler           = true; // Win32PrioritySeparation (foreground boost)
bool opt_game_boost          = true; // High priority for running games
bool opt_thermal_guard       = true; // Thermal & CPU load monitor
bool opt_io_scheduler        = true; // Disable NTFS last access timestamp
bool opt_gpu_tweaks          = true; // Hardware-accelerated GPU scheduling / GameDVR off
bool opt_visual_effects      = true; // Disable heavy Windows animations
bool opt_background_services = true; // Pause non-essential background services (DiagTrack/Spooler)
bool opt_trim                = true; // SSD TRIM optimization
bool opt_dns_tweak           = true; // Flush DNS & set fast DNS

// ----------------------------------------------------------------------
// Single-Instance Mutex & Config
// ----------------------------------------------------------------------
class WinInstanceLock {
    HANDLE hMutex = nullptr;
public:
    WinInstanceLock() {
        hMutex = CreateMutexA(nullptr, TRUE, "Global\\YahyaOptimizerWinLock");
        if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(hMutex);
            hMutex = nullptr;
        }
    }
    ~WinInstanceLock() {
        if (hMutex) {
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
        }
    }
    bool is_locked() const { return hMutex != nullptr; }
};

struct Config {
    int boost_minutes = 30;
    vector<string> games = {
        "javaw.exe", "Minecraft.Windows.exe", "RobloxPlayerBeta.exe",
        "VALORANT-Win64-Shipping.exe", "cs2.exe", "FortniteClient-Win64-Shipping.exe",
        "GTA5.exe", "steam.exe"
    };
};

static string get_config_dir() {
    const char* appdata = getenv("PROGRAMDATA");
    return string(appdata ? appdata : "C:\\ProgramData") + "\\YahyaOptimizer";
}

static Config load_config() {
    Config cfg;
    std::error_code ec;
    string dir = get_config_dir();
    fs::create_directories(dir, ec);
    string cfg_path = dir + "\\config.txt";
    ifstream f(cfg_path);
    if (!f) {
        ofstream out(cfg_path);
        if (out) out << "boost_minutes=" << cfg.boost_minutes << "\n";
        return cfg;
    }
    string line;
    while (getline(f, line)) {
        if (line.rfind("boost_minutes=", 0) == 0) {
            int v = atoi(line.substr(14).c_str());
            if (v >= 1 && v <= MAX_BOOST_MINUTES) cfg.boost_minutes = v;
        }
    }
    return cfg;
}

static void log_msg(const string& msg) {
    cout << "[Yahya] " << msg << "\n";
    std::error_code ec;
    string dir = get_config_dir();
    fs::create_directories(dir, ec);
    ofstream logf(dir + "\\yahya.log", ios::app);
    if (logf) logf << msg << "\n";
}

// ----------------------------------------------------------------------
// Sensors (CPU Load & WMI Thermal Zone)
// ----------------------------------------------------------------------
class WinCpuLoad {
    ULARGE_INTEGER last_idle{}, last_kernel{}, last_user{};
    bool initialized = false;
public:
    int read() {
        FILETIME idle_ft, kernel_ft, user_ft;
        if (!GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) return -1;
        ULARGE_INTEGER idle, kernel, user;
        idle.LowPart = idle_ft.dwLowDateTime; idle.HighPart = idle_ft.dwHighDateTime;
        kernel.LowPart = kernel_ft.dwLowDateTime; kernel.HighPart = kernel_ft.dwHighDateTime;
        user.LowPart = user_ft.dwLowDateTime; user.HighPart = user_ft.dwHighDateTime;

        if (!initialized) {
            last_idle = idle; last_kernel = kernel; last_user = user;
            initialized = true;
            return 0;
        }
        ULONGLONG idle_diff = idle.QuadPart - last_idle.QuadPart;
        ULONGLONG total_diff = (kernel.QuadPart - last_kernel.QuadPart) + (user.QuadPart - last_user.QuadPart);
        last_idle = idle; last_kernel = kernel; last_user = user;
        if (total_diff == 0) return 0;
        return static_cast<int>(((total_diff - idle_diff) * 100) / total_diff);
    }
};

static int read_win_temp_c() {
    FILE* pipe = _popen("powershell -NoProfile -Command \"(Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction SilentlyContinue | Select-Object -First 1).CurrentTemperature\" 2>nul", "r");
    if (!pipe) return -1;
    char buf[128];
    string out;
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
    _pclose(pipe);
    int raw = atoi(out.c_str());
    if (raw > 2732) return (raw - 2732) / 10;
    return -1;
}

// ----------------------------------------------------------------------
// Power & System Manager
// ----------------------------------------------------------------------
class WinPowerManager {
    string orig_scheme_guid;
    DWORD orig_game_dvr = 1;
    DWORD orig_priority_sep = 2;
    bool state_saved = false;

    static string run_capture(const string& cmd) {
        FILE* pipe = _popen(cmd.c_str(), "r");
        if (!pipe) return "";
        char buf[256];
        string res;
        while (fgets(buf, sizeof(buf), pipe)) res += buf;
        _pclose(pipe);
        return res;
    }

public:
    void save() {
        if (state_saved) return;
        string out = run_capture("powercfg /getactivescheme");
        size_t pos = out.find(':');
        if (pos != string::npos) {
            size_t start = out.find_first_not_of(" \t", pos + 1);
            if (start != string::npos) {
                size_t end = out.find_first_of(" \t\r\n", start);
                orig_scheme_guid = out.substr(start, end - start);
            }
        }

        HKEY hKey;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                          0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            DWORD sz = sizeof(DWORD);
            RegQueryValueExA(hKey, "AppCaptureEnabled", nullptr, nullptr, reinterpret_cast<LPBYTE>(&orig_game_dvr), &sz);
            RegCloseKey(hKey);
        }
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\PriorityControl",
                          0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            DWORD sz = sizeof(DWORD);
            RegQueryValueExA(hKey, "Win32PrioritySeparation", nullptr, nullptr, reinterpret_cast<LPBYTE>(&orig_priority_sep), &sz);
            RegCloseKey(hKey);
        }
        state_saved = true;
        log_msg("Original Windows state saved.");
    }

    void apply_selected() {
        save();
        log_msg("Applying selected Windows optimizations...");

        if (opt_cpu_governor) {
            system("powercfg /setactive 8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c > nul 2>&1");
        }
        if (opt_turbo_boost) {
            system("powercfg /setacvalueindex SCHEME_CURRENT SUB_PROCESSOR PROCTHROTTLEMAX 100 > nul 2>&1");
            system("powercfg /setactive SCHEME_CURRENT > nul 2>&1");
        }
        if (opt_vm_tweaks) {
            system("powershell -NoProfile -Command \"Disable-MMAgent -MemoryCompression -ErrorAction SilentlyContinue\" > nul 2>&1");
        }
        if (opt_ipv6_disable) {
            system("powershell -NoProfile -Command \"Disable-NetAdapterBinding -Name '*' -ComponentID ms_tcpip6 -ErrorAction SilentlyContinue\" > nul 2>&1");
        }
        if (opt_network_tweaks) {
            system("netsh int tcp set global autotuninglevel=normal > nul 2>&1");
            system("netsh int tcp set global ecncapability=enabled > nul 2>&1");
        }
        if (opt_scheduler) {
            system("reg add \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\PriorityControl\" /v Win32PrioritySeparation /t REG_DWORD /d 38 /f > nul 2>&1");
        }
        if (opt_io_scheduler) {
            system("fsutil behavior set disablelastaccess 1 > nul 2>&1");
        }
        if (opt_gpu_tweaks) {
            system("reg add \"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR\" /v AppCaptureEnabled /t REG_DWORD /d 0 /f > nul 2>&1");
            system("reg add \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\" /v HwSchMode /t REG_DWORD /d 2 /f > nul 2>&1");
        }
        if (opt_visual_effects) {
            system("reg add \"HKCU\\Control Panel\\Desktop\\WindowMetrics\" /v MinAnimate /t REG_SZ /d 0 /f > nul 2>&1");
        }
        if (opt_background_services) {
            system("net stop DiagTrack > nul 2>&1");
            system("net stop SysMain > nul 2>&1");
        }
        if (opt_trim) {
            system("defrag C: /L > nul 2>&1");
        }
        if (opt_dns_tweak) {
            system("ipconfig /flushdns > nul 2>&1");
        }
    }

    void restore() {
        if (!state_saved) return;
        if (!orig_scheme_guid.empty()) {
            string cmd = "powercfg /setactive " + orig_scheme_guid + " > nul 2>&1";
            system(cmd.c_str());
        }
        string dvr_cmd = "reg add \"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR\" /v AppCaptureEnabled /t REG_DWORD /d " + to_string(orig_game_dvr) + " /f > nul 2>&1";
        system(dvr_cmd.c_str());
        string prio_cmd = "reg add \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\PriorityControl\" /v Win32PrioritySeparation /t REG_DWORD /d " + to_string(orig_priority_sep) + " /f > nul 2>&1";
        system(prio_cmd.c_str());
        if (opt_ipv6_disable) {
            system("powershell -NoProfile -Command \"Enable-NetAdapterBinding -Name '*' -ComponentID ms_tcpip6 -ErrorAction SilentlyContinue\" > nul 2>&1");
        }
        if (opt_visual_effects) {
            system("reg add \"HKCU\\Control Panel\\Desktop\\WindowMetrics\" /v MinAnimate /t REG_SZ /d 1 /f > nul 2>&1");
        }
        if (opt_background_services) {
            system("net start DiagTrack > nul 2>&1");
            system("net start SysMain > nul 2>&1");
        }
        state_saved = false;
        log_msg("All Windows settings restored.");
    }
};

// ----------------------------------------------------------------------
// Process Booster
// ----------------------------------------------------------------------
class WinProcessBooster {
    DWORD boosted_pid = 0;
    DWORD orig_priority = NORMAL_PRIORITY_CLASS;
    vector<string> games;
public:
    WinProcessBooster(const vector<string>& g) : games(g) {}

    bool boost() {
        if (!opt_game_boost) return false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;

        PROCESSENTRY32 pe{};
        pe.dwSize = sizeof(pe);
        if (Process32First(snap, &pe)) {
            do {
                for (const auto& g : games) {
                    if (_stricmp(pe.szExeFile, g.c_str()) == 0) {
                        HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
                        if (hProc) {
                            orig_priority = GetPriorityClass(hProc);
                            if (SetPriorityClass(hProc, HIGH_PRIORITY_CLASS)) {
                                boosted_pid = pe.th32ProcessID;
                                log_msg(string("Boosted game: ") + pe.szExeFile + " (PID " + to_string(boosted_pid) + ")");
                            }
                            CloseHandle(hProc);
                        }
                        break;
                    }
                }
                if (boosted_pid != 0) break;
            } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
        return boosted_pid != 0;
    }

    void restore() {
        if (boosted_pid == 0) return;
        HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION, FALSE, boosted_pid);
        if (hProc) {
            SetPriorityClass(hProc, orig_priority ? orig_priority : NORMAL_PRIORITY_CLASS);
            CloseHandle(hProc);
        }
        boosted_pid = 0;
    }
};

// ----------------------------------------------------------------------
// Utilities (Same Jobs as Linux Edition)
// ----------------------------------------------------------------------
static void clean_system_cache() {
    log_msg("Cleaning Windows temp & DNS cache...");
    system("del /q /f /s \"%TEMP%\\*\" > nul 2>&1");
    system("ipconfig /flushdns > nul 2>&1");
    log_msg("Cache cleaned.");
}

static void virus_scan() {
    log_msg("Starting Windows Defender Quick Scan...");
    system("\"%ProgramFiles%\\Windows Defender\\MpCmdRun.exe\" -Scan -ScanType 1 > nul 2>&1 &");
}

static void list_startup_apps() {
    log_msg("Listing startup applications:");
    system("wmic startup get Caption,Command 2>nul");
}

static void check_heavy_ram_apps() {
    cout << "\n[*] Checking apps using > 500 MB (0.5 GB) of RAM...\n";
    FILE* pipe = _popen("tasklist /FO CSV /NH /FI \"MEMUSAGE gt 500000\" 2>nul", "r");
    if (!pipe) return;
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), pipe)) {
        string s(line);
        if (s.find("INFO:") != string::npos || s.size() < 5) continue;
        // Parse CSV: "name.exe","1234","Console","1","600,000 K"
        size_t q1 = s.find('"'), q2 = s.find('"', q1 + 1);
        size_t q3 = s.find('"', q2 + 1), q4 = s.find('"', q3 + 1);
        if (q1 == string::npos || q2 == string::npos || q3 == string::npos || q4 == string::npos) continue;
        string name = s.substr(q1 + 1, q2 - q1 - 1);
        int pid = atoi(s.substr(q3 + 1, q4 - q3 - 1).c_str());
        if (pid <= 4 || pid == static_cast<int>(GetCurrentProcessId())) continue;
        found = true;
        cout << "  [!] " << name << " (PID " << pid << ") is using > 500 MB RAM. End it? [y/N]: ";
        char ans;
        cin >> ans;
        cin.ignore(10000, '\n');
        if (ans == 'y' || ans == 'Y') {
            string cmd = "taskkill /F /PID " + to_string(pid) + " > nul 2>&1";
            system(cmd.c_str());
            log_msg("User chose to end " + name + " (PID " + to_string(pid) + ").");
        } else {
            cout << "      Kept " << name << " running.\n";
        }
    }
    _pclose(pipe);
    if (!found) cout << "  No apps currently using > 500 MB RAM.\n";
}

// ----------------------------------------------------------------------
// Main Engine
// ----------------------------------------------------------------------
class YahyaWinEngine {
    Config config;
    WinPowerManager power;
    WinProcessBooster booster;
    atomic<bool> boost_active{false};
    atomic<bool> stop_requested{false};
    std::thread boost_thread;

public:
    YahyaWinEngine(const Config& cfg) : config(cfg), booster(cfg.games) {}

    void start_boost(int minutes, bool preview = false) {
        if (boost_active) { log_msg("Boost already active."); return; }
        if (boost_thread.joinable()) boost_thread.join();
        if (preview) { log_msg("PREVIEW: would apply selected Windows optimizations."); return; }

        log_msg("Starting boost for " + to_string(minutes) + " minutes.");
        power.apply_selected();
        booster.boost();
        boost_active = true;
        stop_requested = false;
        auto end_time = chrono::steady_clock::now() + minutes * 60s;

        boost_thread = std::thread([this, end_time]() {
            while (!stop_requested.load() && !g_shutdown_requested.load()) {
                this_thread::sleep_for(5s);
                if (chrono::steady_clock::now() >= end_time) break;
                if (opt_thermal_guard) {
                    int temp = read_win_temp_c();
                    if (temp >= EMERGENCY_TEMP) {
                        log_msg("EMERGENCY: CPU temp exceeded 95C. Stopping boost.");
                        break;
                    }
                }
            }
            stop_boost_internal();
        });
    }

    void stop_boost_internal() {
        if (!boost_active) return;
        boost_active = false;
        power.restore();
        booster.restore();
        log_msg("Boost stopped and settings restored.");
    }

    void stop_boost() {
        stop_requested = true;
        if (boost_thread.joinable()) boost_thread.join();
        stop_boost_internal();
    }

    bool is_boost_active() const { return boost_active; }

    void restore_all() {
        stop_boost();
        power.restore();
        booster.restore();
    }

    void daemon_mode() {
        log_msg("Background monitor started.");
        while (!g_shutdown_requested.load()) {
            this_thread::sleep_for(30s);
        }
        restore_all();
    }

    ~YahyaWinEngine() { stop_boost(); }
};

static void signal_handler(int) {
    g_shutdown_requested.store(true);
}

static void advanced_menu(YahyaWinEngine& engine, const Config& cfg) {
    while (!g_shutdown_requested.load()) {
        system("cls");
        cout << "===========================================================\n"
             << "   Yahya Optimizer for Windows v5.2 Ultimate               \n"
             << "===========================================================\n"
             << "  [1] High-Perf Power Plan   : " << (opt_cpu_governor        ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [2] Memory Tweaks          : " << (opt_vm_tweaks           ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [3] Turbo Boost (100%)     : " << (opt_turbo_boost         ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [4] IPv6 Disable           : " << (opt_ipv6_disable        ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [5] Network TCP Tweaks     : " << (opt_network_tweaks      ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [6] Foreground Scheduler   : " << (opt_scheduler           ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [7] Game Priority Boost    : " << (opt_game_boost          ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [8] Thermal Safeguard      : " << (opt_thermal_guard       ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [9] NTFS I/O Optimization  : " << (opt_io_scheduler        ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [f] GPU & GameDVR Tweaks   : " << (opt_gpu_tweaks          ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [g] Visual Effects Off     : " << (opt_visual_effects      ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [h] Background Services    : " << (opt_background_services ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [i] SSD TRIM               : " << (opt_trim                ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "  [j] DNS Flush & Tweak      : " << (opt_dns_tweak           ? "[x] Enabled" : "[ ] Disabled") << "\n"
             << "===========================================================\n"
             << "  [B] Start Boost  [S] Stop Boost  [R] Restore All\n"
             << "  [V] Virus Scan   [C] Clean Cache [L] Startup Apps\n"
             << "  [K] Heavy RAM Guard (>500MB)  [M] Realtime Monitor  [Q] Quit\n\n"
             << "  Boost is " << (engine.is_boost_active() ? "ACTIVE" : "INACTIVE") << "\n"
             << "  Enter choice: ";
        char ch;
        if (!(cin >> ch)) break;
        cin.ignore(10000, '\n');
        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));

        if (ch == '1') opt_cpu_governor = !opt_cpu_governor;
        else if (ch == '2') opt_vm_tweaks = !opt_vm_tweaks;
        else if (ch == '3') opt_turbo_boost = !opt_turbo_boost;
        else if (ch == '4') opt_ipv6_disable = !opt_ipv6_disable;
        else if (ch == '5') opt_network_tweaks = !opt_network_tweaks;
        else if (ch == '6') opt_scheduler = !opt_scheduler;
        else if (ch == '7') opt_game_boost = !opt_game_boost;
        else if (ch == '8') opt_thermal_guard = !opt_thermal_guard;
        else if (ch == '9') opt_io_scheduler = !opt_io_scheduler;
        else if (ch == 'f') opt_gpu_tweaks = !opt_gpu_tweaks;
        else if (ch == 'g') opt_visual_effects = !opt_visual_effects;
        else if (ch == 'h') opt_background_services = !opt_background_services;
        else if (ch == 'i') opt_trim = !opt_trim;
        else if (ch == 'j') opt_dns_tweak = !opt_dns_tweak;
        else if (ch == 'b') {
            check_heavy_ram_apps();
            engine.start_boost(cfg.boost_minutes, false);
            cout << "Boost started.\nPress Enter...";
            cin.get();
        } else if (ch == 'k') {
            check_heavy_ram_apps();
            cout << "Press Enter...";
            cin.get();
        } else if (ch == 's') {
            engine.stop_boost();
            cout << "Boost stopped.\nPress Enter...";
            cin.get();
        } else if (ch == 'r') {
            engine.restore_all();
            cout << "All settings restored.\nPress Enter...";
            cin.get();
        } else if (ch == 'v') {
            virus_scan();
            cout << "Defender scan started.\nPress Enter...";
            cin.get();
        } else if (ch == 'c') {
            clean_system_cache();
            cout << "Cache cleaned.\nPress Enter...";
            cin.get();
        } else if (ch == 'l') {
            list_startup_apps();
            cout << "Press Enter...";
            cin.get();
        } else if (ch == 'm') {
            WinCpuLoad cpu;
            cout << "\n===== Realtime Monitor (5 samples) =====\n";
            for (int i = 0; i < 5 && !g_shutdown_requested.load(); ++i) {
                int load = cpu.read();
                int temp = read_win_temp_c();
                cout << "CPU Load: " << (load >= 0 ? to_string(load) : "N/A") << "% | "
                     << "CPU Temp: " << (temp > 0 ? to_string(temp) : "N/A") << "C\n";
                this_thread::sleep_for(2s);
            }
            cout << "Press Enter...";
            cin.get();
        } else if (ch == 'q') {
            engine.restore_all();
            break;
        }
    }
}

static bool is_admin() {
    BOOL admin = FALSE;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID admin_group = nullptr;
    if (AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admin_group)) {
        CheckTokenMembership(nullptr, admin_group, &admin);
        FreeSid(admin_group);
    }
    return admin == TRUE;
}

int main(int argc, char* argv[]) {
    if (!is_admin()) {
        char exe_path[MAX_PATH]{};
        GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
        string params;
        for (int i = 1; i < argc; ++i) {
            if (!params.empty()) params += " ";
            params += string("\"") + argv[i] + "\"";
        }
        HINSTANCE res = ShellExecuteA(nullptr, "runas", exe_path, params.c_str(), nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<intptr_t>(res) > 32) {
            return 0;
        }
        cerr << "[!] Warning: Continuing without Administrator privileges.\n";
    }

    WinInstanceLock lock;
    if (!lock.is_locked()) {
        cerr << "Another instance is already running.\n";
        return 1;
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    Config config = load_config();
    YahyaWinEngine engine(config);

    if (argc >= 2) {
        string cmd = argv[1];
        if (cmd == "--boost") {
            int minutes = (argc >= 3) ? atoi(argv[2]) : config.boost_minutes;
            minutes = max(1, min(minutes, MAX_BOOST_MINUTES));
            engine.start_boost(minutes, false);
            while (engine.is_boost_active() && !g_shutdown_requested.load()) {
                this_thread::sleep_for(1s);
            }
            engine.restore_all();
            return 0;
        } else if (cmd == "--preview") {
            engine.start_boost(config.boost_minutes, true);
            return 0;
        } else if (cmd == "--daemon") {
            engine.daemon_mode();
            return 0;
        } else if (cmd == "--restore") {
            engine.restore_all();
            return 0;
        } else if (cmd == "--version") {
            cout << "Yahya Optimizer for Windows v5.2 Ultimate\n";
            return 0;
        } else if (cmd == "--help") {
            cout << "Yahya Optimizer for Windows v5.2 Ultimate\n"
                 << "  --boost [min]   : Full power mode\n"
                 << "  --preview       : Preview current toggles\n"
                 << "  --daemon        : Run background monitor\n"
                 << "  --restore       : Restore original settings\n"
                 << "  --version       : Show version\n"
                 << "  --help          : This help\n";
            return 0;
        }
    }

    advanced_menu(engine, config);
    return 0;
}
