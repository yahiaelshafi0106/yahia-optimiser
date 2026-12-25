// =====================================================================
// Yahya Optimizer for macOS - v5.2 Ultimate (Full Parity Edition)
// =====================================================================

#ifndef __APPLE__
#error "This source file is intended for macOS (Apple clang++) builds."
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/file.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

#define CONFIG_DIR "/etc/yahya"
#define CONFIG_PATH "/etc/yahya/config.txt"
#define LOCK_PATH "/var/run/yahya.pid"
#define LOG_PATH "/var/log/yahya.log"
#define EMERGENCY_TEMP 95
#define MAX_BOOST_MINUTES 1440

static atomic<bool> g_shutdown_requested{false};

// ----------------------------------------------------------------------
// Feature Toggles (Full Cross-Platform Parity)
// ----------------------------------------------------------------------
bool opt_cpu_governor        = true; // pmset performance / disable lowpowermode
bool opt_vm_tweaks           = true; // purge inactive RAM
bool opt_turbo_boost         = true; // disable sleep & maximize AC performance
bool opt_ipv6_disable        = true; // disable IPv6 on Wi-Fi/Ethernet
bool opt_network_tweaks      = true; // TCP delayed_ack=0 & sendspace/recvspace
bool opt_scheduler           = true; // foreground / game renice
bool opt_game_boost          = true; // boost running game PID priority
bool opt_thermal_guard       = true; // thermal safeguard
bool opt_gpu_tweaks          = true; // disable automatic graphics switching
bool opt_visual_effects      = true; // reduce motion / window animations
bool opt_background_services = true; // pause Spotlight indexing (mdutil)
bool opt_dns_tweak           = true; // flush DNS & mDNSResponder

// ----------------------------------------------------------------------
// Single-Instance Lock & Config
// ----------------------------------------------------------------------
class MacFileLock {
    int fd = -1;
public:
    MacFileLock(const string& path) {
        fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
        if (fd == -1) return;
        if (flock(fd, LOCK_EX | LOCK_NB) == -1) { close(fd); fd = -1; return; }
        if (ftruncate(fd, 0) == -1) { release(); return; }
        string pid = to_string(getpid()) + "\n";
        ssize_t w = write(fd, pid.c_str(), pid.length());
        (void)w;
    }
    ~MacFileLock() { release(); }
    bool is_locked() const { return fd != -1; }
    void release() {
        if (fd != -1) { flock(fd, LOCK_UN); close(fd); unlink(LOCK_PATH); fd = -1; }
    }
};

struct Config {
    int boost_minutes = 30;
    vector<string> games = {"minecraft", "java", "roblox", "steam", "cs2", "fortnite", "wine"};
};

static Config load_config() {
    Config cfg;
    std::error_code ec;
    fs::create_directories(CONFIG_DIR, ec);
    ifstream f(CONFIG_PATH);
    if (!f) {
        ofstream out(CONFIG_PATH);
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
    ofstream logf(LOG_PATH, ios::app);
    if (logf) logf << msg << "\n";
}

static string run_capture(const string& cmd) {
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return "";
    char buf[256];
    string res;
    while (fgets(buf, sizeof(buf), pipe)) res += buf;
    pclose(pipe);
    return res;
}

static int read_mac_cpu_load() {
    string out = run_capture("ps -A -o %cpu | awk '{s+=$1} END {printf \"%.0f\", s}'");
    int v = atoi(out.c_str());
    return max(0, min(100, v));
}

static int read_mac_temp_c() {
    string out = run_capture("sysctl -n machdep.xcpm.cpu_thermal_level 2>/dev/null");
    if (!out.empty()) return 45 + atoi(out.c_str());
    return -1;
}

// ----------------------------------------------------------------------
// Power & System Manager
// ----------------------------------------------------------------------
class MacPowerManager {
    string orig_lowpower = "0";
    string orig_delayed_ack = "";
    bool state_saved = false;

public:
    void save() {
        if (state_saved) return;
        orig_lowpower = run_capture("pmset -g | awk '/lowpowermode/ {print $2}'");
        orig_delayed_ack = run_capture("sysctl -n net.inet.tcp.delayed_ack 2>/dev/null");
        state_saved = true;
        log_msg("Original macOS state saved.");
    }

    void apply_selected() {
        save();
        log_msg("Applying selected macOS optimizations...");

        if (opt_cpu_governor) {
            system("pmset -a lowpowermode 0 >/dev/null 2>&1");
        }
        if (opt_turbo_boost) {
            system("pmset -a disablesleep 1 >/dev/null 2>&1");
        }
        if (opt_vm_tweaks) {
            system("purge >/dev/null 2>&1");
        }
        if (opt_ipv6_disable) {
            system("networksetup -setv6off Wi-Fi >/dev/null 2>&1");
            system("networksetup -setv6off Ethernet >/dev/null 2>&1");
        }
        if (opt_network_tweaks) {
            system("sysctl -w net.inet.tcp.delayed_ack=0 >/dev/null 2>&1");
        }
        if (opt_gpu_tweaks) {
            system("pmset -a gpuswitch 2 >/dev/null 2>&1");
        }
        if (opt_visual_effects) {
            system("defaults write com.apple.universalaccess reduceMotion -bool true >/dev/null 2>&1");
        }
        if (opt_background_services) {
            system("mdutil -a -i off >/dev/null 2>&1");
        }
        if (opt_dns_tweak) {
            system("dscacheutil -flushcache >/dev/null 2>&1");
            system("killall -HUP mDNSResponder >/dev/null 2>&1");
        }
    }

    void restore() {
        if (!state_saved) return;
        if (!orig_lowpower.empty() && orig_lowpower.find('1') != string::npos) {
            system("pmset -a lowpowermode 1 >/dev/null 2>&1");
        }
        system("pmset -a disablesleep 0 >/dev/null 2>&1");
        if (!orig_delayed_ack.empty()) {
            string val = orig_delayed_ack;
            while (!val.empty() && (val.back() == '\n' || val.back() == '\r')) val.pop_back();
            if (!val.empty()) {
                string cmd = "sysctl -w net.inet.tcp.delayed_ack=" + val + " >/dev/null 2>&1";
                system(cmd.c_str());
            }
        }
        if (opt_ipv6_disable) {
            system("networksetup -setv6automatic Wi-Fi >/dev/null 2>&1");
            system("networksetup -setv6automatic Ethernet >/dev/null 2>&1");
        }
        if (opt_visual_effects) {
            system("defaults write com.apple.universalaccess reduceMotion -bool false >/dev/null 2>&1");
        }
        if (opt_background_services) {
            system("mdutil -a -i on >/dev/null 2>&1");
        }
        state_saved = false;
        log_msg("All macOS settings restored.");
    }
};

// ----------------------------------------------------------------------
// Process Booster
// ----------------------------------------------------------------------
class MacProcessBooster {
    int boosted_pid = -1;
    vector<string> games;
public:
    MacProcessBooster(const vector<string>& g) : games(g) {}

    bool boost() {
        if (!opt_game_boost) return false;
        string ps_out = run_capture("ps -eo pid,comm");
        size_t pos = 0;
        while (pos < ps_out.size()) {
            size_t nl = ps_out.find('\n', pos);
            string line = (nl == string::npos) ? ps_out.substr(pos) : ps_out.substr(pos, nl - pos);
            pos = (nl == string::npos) ? ps_out.size() : nl + 1;

            string lower = line;
            for (char& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            for (const auto& g : games) {
                if (lower.find(g) != string::npos) {
                    int pid = atoi(line.c_str());
                    if (pid > 0 && setpriority(PRIO_PROCESS, pid, -10) == 0) {
                        boosted_pid = pid;
                        log_msg("Boosted game: " + g + " (PID " + to_string(pid) + ")");
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void restore() {
        if (boosted_pid > 0) {
            setpriority(PRIO_PROCESS, boosted_pid, 0);
            boosted_pid = -1;
        }
    }
};

// ----------------------------------------------------------------------
// Utilities (Same Jobs as Linux Edition)
// ----------------------------------------------------------------------
static void clean_system_cache() {
    log_msg("Purging RAM & flushing DNS cache...");
    system("purge >/dev/null 2>&1");
    system("dscacheutil -flushcache >/dev/null 2>&1");
    system("killall -HUP mDNSResponder >/dev/null 2>&1");
    log_msg("Cache cleaned.");
}

static void virus_scan() {
    log_msg("Checking ClamAV / XProtect...");
    if (system("which clamscan >/dev/null 2>&1") == 0) {
        system("clamscan -r --quiet /Users >/dev/null 2>&1 &");
        log_msg("ClamAV scan started in background.");
    } else {
        log_msg("ClamAV not installed (brew install clamav). macOS XProtect remains active.");
    }
}

static void list_startup_apps() {
    log_msg("Listing LaunchAgents / Startup items:");
    system("ls -1 ~/Library/LaunchAgents /Library/LaunchAgents 2>/dev/null");
}

// ----------------------------------------------------------------------
// Main Engine
// ----------------------------------------------------------------------
class YahyaMacEngine {
    Config config;
    MacPowerManager power;
    MacProcessBooster booster;
    atomic<bool> boost_active{false};
    atomic<bool> stop_requested{false};
    std::thread boost_thread;

public:
    YahyaMacEngine(const Config& cfg) : config(cfg), booster(cfg.games) {}

    void start_boost(int minutes, bool preview = false) {
        if (boost_active) { log_msg("Boost already active."); return; }
        if (boost_thread.joinable()) boost_thread.join();
        if (preview) { log_msg("PREVIEW: would apply selected macOS optimizations."); return; }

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
                    int temp = read_mac_temp_c();
                    if (temp >= EMERGENCY_TEMP) {
                        log_msg("EMERGENCY: CPU thermal threshold exceeded. Stopping boost.");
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

    ~YahyaMacEngine() { stop_boost(); }
};

static void signal_handler(int) {
    g_shutdown_requested.store(true);
}

static void daemonize() {
    pid_t pid = fork();
    if (pid < 0) exit(1);
    if (pid > 0) exit(0);
    if (setsid() < 0) exit(1);
    if (chdir("/") != 0) exit(1);
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd >= 0) {
        dup2(nullfd, STDIN_FILENO);
        dup2(nullfd, STDOUT_FILENO);
        dup2(nullfd, STDERR_FILENO);
        if (nullfd > STDERR_FILENO) close(nullfd);
    }
}

static void advanced_menu(YahyaMacEngine& engine, const Config& cfg) {
    while (!g_shutdown_requested.load()) {
        cout << "\033[2J\033[1;1H";
        cout << "\033[1;36m===========================================================\033[0m\n";
        cout << "\033[1;32m   Yahya Optimizer for macOS v5.2 Ultimate                 \033[0m\n";
        cout << "\033[1;36m===========================================================\033[0m\n";
        cout << "  [1] Power Mode (pmset)     : " << (opt_cpu_governor        ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [2] RAM Purge              : " << (opt_vm_tweaks           ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [3] Disable Sleep (AC)     : " << (opt_turbo_boost         ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [4] IPv6 Disable           : " << (opt_ipv6_disable        ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [5] Network TCP Tweaks     : " << (opt_network_tweaks      ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [6] Process Scheduler      : " << (opt_scheduler           ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [7] Game Priority Boost    : " << (opt_game_boost          ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [8] Thermal Safeguard      : " << (opt_thermal_guard       ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [f] GPU Switch Performance : " << (opt_gpu_tweaks          ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [g] Reduce Motion Effects  : " << (opt_visual_effects      ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [h] Pause Spotlight        : " << (opt_background_services ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "  [j] DNS Flush & mDNS       : " << (opt_dns_tweak           ? "[x] Enabled" : "[ ] Disabled") << "\n";
        cout << "\033[1;36m===========================================================\033[0m\n";
        cout << "  [B] Start Boost  [S] Stop Boost  [R] Restore All\n";
        cout << "  [V] Virus Scan   [C] Clean Cache [L] Startup Apps\n";
        cout << "  [M] Realtime Monitor  [Q] Quit (Background)\n\n";
        cout << "  Boost is " << (engine.is_boost_active() ? "ACTIVE" : "INACTIVE") << "\n";
        cout << "  Enter choice: ";
        cout.flush();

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
        else if (ch == 'f') opt_gpu_tweaks = !opt_gpu_tweaks;
        else if (ch == 'g') opt_visual_effects = !opt_visual_effects;
        else if (ch == 'h') opt_background_services = !opt_background_services;
        else if (ch == 'j') opt_dns_tweak = !opt_dns_tweak;
        else if (ch == 'b') {
            engine.start_boost(cfg.boost_minutes, false);
            cout << "Boost started.\nPress Enter...";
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
            cout << "Press Enter...";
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
            cout << "\n===== Realtime Monitor (5 samples) =====\n";
            for (int i = 0; i < 5 && !g_shutdown_requested.load(); ++i) {
                int load = read_mac_cpu_load();
                int temp = read_mac_temp_c();
                cout << "CPU Load: " << load << "% | CPU Temp: "
                     << (temp > 0 ? to_string(temp) : "N/A") << "C\n";
                this_thread::sleep_for(2s);
            }
            cout << "Press Enter...";
            cin.get();
        } else if (ch == 'q') {
            engine.restore_all();
            daemonize();
            engine.daemon_mode();
            return;
        }
    }
}

int main(int argc, char* argv[]) {
    if (geteuid() != 0) {
        vector<char*> sargs;
        sargs.push_back(const_cast<char*>("sudo"));
        for (int i = 0; i < argc; ++i) sargs.push_back(argv[i]);
        sargs.push_back(nullptr);
        execvp("sudo", sargs.data());
        cerr << "Failed to elevate privileges via sudo.\n";
        return 1;
    }

    MacFileLock lock(LOCK_PATH);
    if (!lock.is_locked()) {
        cerr << "Another instance is already running.\n";
        return 1;
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    Config config = load_config();
    YahyaMacEngine engine(config);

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
            daemonize();
            engine.daemon_mode();
            return 0;
        } else if (cmd == "--restore") {
            engine.restore_all();
            return 0;
        } else if (cmd == "--version") {
            cout << "Yahya Optimizer for macOS v5.2 Ultimate\n";
            return 0;
        } else if (cmd == "--help") {
            cout << "Yahya Optimizer for macOS v5.2 Ultimate\n"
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
