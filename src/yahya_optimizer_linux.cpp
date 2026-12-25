// =====================================================================
// Yahya Optimizer for Linux - v5.2 Ultimate (Open Source Edition)
// =====================================================================

#define SPDLOG_HEADER_ONLY
#define FMT_HEADER_ONLY

#include <iostream>
#include <thread>
#include <csignal>
#include <chrono>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <atomic>
#include <ctime>
#include <cctype>
#include <cerrno>
#include <filesystem>
#include <memory>
#include <functional>
#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <sys/resource.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <linux/if.h>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/rotating_file_sink.h>

using namespace std::chrono_literals;
using namespace std;
using namespace std::chrono;
namespace fs = std::filesystem;
using json = nlohmann::json;

// ----------------------------------------------------------------------
// Constants
// ----------------------------------------------------------------------
#define CONFIG_DIR "/etc/yahya"
#define CONFIG_PATH "/etc/yahya/config.json"
#define LOG_PATH "/var/log/yahya.log"
#define LOCK_PATH "/var/run/yahya.pid"
#define RESOLV_BACKUP_PATH "/etc/yahya/resolv.conf.bak"
#define EMERGENCY_TEMP 95
#define MAX_BOOST_MINUTES 1440

// Global shutdown flag for clean signal handling
static atomic<bool> g_shutdown_requested{false};

// ----------------------------------------------------------------------
// Feature Toggles (25 Core Linux Modules)
// ----------------------------------------------------------------------
bool opt_cpu_governor        = true;
bool opt_vm_tweaks           = true;
bool opt_turbo_boost         = true;
bool opt_ipv6_disable        = true;
bool opt_network_tweaks      = true;
bool opt_scheduler           = true;
bool opt_game_boost          = true;
bool opt_fan_control         = true;
bool opt_io_scheduler        = true;
bool opt_hugepages           = true;
bool opt_numa_balancing      = true;
bool opt_autogroup           = true;
bool opt_cpu_idle            = true;
bool opt_bbr                 = true;
bool opt_irq_affinity        = true;
bool opt_swap_usage          = true;
bool opt_storage_to_ram      = true;      // ZRAM
bool opt_early_oom           = true;
bool opt_trim                = true;
bool opt_gpu_tweaks          = true;
bool opt_kernel_flags        = true;
bool opt_visual_effects      = true;
bool opt_background_services = true;
bool opt_boot_optimize       = true;
bool opt_dns_tweak           = true;

// ----------------------------------------------------------------------
// RAII Wrappers
// ----------------------------------------------------------------------
class FileLock {
    int fd = -1;
public:
    FileLock(const string& path) {
        fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
        if (fd == -1) return;
        if (flock(fd, LOCK_EX | LOCK_NB) == -1) { close(fd); fd = -1; return; }
        if (ftruncate(fd, 0) == -1) { release(); return; }
        string pid = to_string(getpid()) + "\n";
        ssize_t written = write(fd, pid.c_str(), pid.length());
        (void)written;
        fsync(fd);
    }
    ~FileLock() { release(); }
    bool is_locked() const { return fd != -1; }
    void release() {
        if (fd != -1) { flock(fd, LOCK_UN); close(fd); unlink(LOCK_PATH); fd = -1; }
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
};

class SysfsFile {
    string path;
public:
    SysfsFile(const string& p) : path(p) {}
    string read() const { ifstream f(path); string s; getline(f, s); return s; }
    bool write(const string& value) const {
        if (!can_write()) return false;
        ofstream f(path);
        if (f) { f << value; return true; }
        return false;
    }
    bool exists() const { std::error_code ec; return fs::exists(path, ec); }
    bool can_write() const { return access(path.c_str(), W_OK) == 0; }
    bool can_read() const { return access(path.c_str(), R_OK) == 0; }
};

// ----------------------------------------------------------------------
// Logging
// ----------------------------------------------------------------------
void init_logging() {
    try {
        fs::create_directories(CONFIG_DIR);
        auto logger = spdlog::rotating_logger_mt("yahya", LOG_PATH, 1024 * 1024 * 5, 3);
        spdlog::set_default_logger(logger);
        spdlog::set_level(spdlog::level::info);
        spdlog::info("=== Yahya Optimizer v5.2 Ultimate (Open Source) ===");
    } catch (...) {
        spdlog::info("Console logging only.");
    }
}

// ----------------------------------------------------------------------
// Config
// ----------------------------------------------------------------------
struct Config {
    int boost_minutes = 30;
    vector<string> games = {"minecraft", "java", "steam", "csgo", "fortnite", "valorant", "hl2", "lutris", "wine"};
    int fan_auto_threshold = 50;
    int fan_manual_threshold = 55;
};

Config load_config() {
    Config cfg;
    std::error_code ec;
    fs::create_directories(CONFIG_DIR, ec);
    ifstream f(CONFIG_PATH);
    if (!f) {
        json def = {
            {"boost_minutes", 30},
            {"games", cfg.games},
            {"fan_auto_threshold", 50},
            {"fan_manual_threshold", 55}
        };
        ofstream out(CONFIG_PATH);
        if (out) out << def.dump(4);
        return cfg;
    }
    try {
        json j = json::parse(f);
        cfg.boost_minutes = j.value("boost_minutes", 30);
        if (j.contains("games") && j["games"].is_array()) {
            cfg.games.clear();
            for (auto& g : j["games"]) cfg.games.push_back(g.get<string>());
        }
        cfg.fan_auto_threshold = j.value("fan_auto_threshold", 50);
        cfg.fan_manual_threshold = j.value("fan_manual_threshold", 55);
    } catch (...) { spdlog::warn("Invalid config, using defaults."); }
    return cfg;
}

// ----------------------------------------------------------------------
// CPU Temperature
// ----------------------------------------------------------------------
class TemperatureSensor {
public:
    static int read() {
        DIR* dir = opendir("/sys/class/thermal");
        if (!dir) return -1;
        int best = -1;
        struct dirent* entry;
        while ((entry = readdir(dir))) {
            if (strncmp(entry->d_name, "thermal_zone", 12) != 0) continue;
            string base = string("/sys/class/thermal/") + entry->d_name;
            SysfsFile type_file(base + "/type");
            SysfsFile temp_file(base + "/temp");
            if (!temp_file.exists()) continue;
            string type = type_file.read();
            int temp = safe_stoi(temp_file.read(), -1);
            if (temp > 0) {
                temp /= 1000;
                if (type.find("cpu") != string::npos || type.find("x86") != string::npos) {
                    if (temp > best) best = temp;
                } else if (best < 0 || temp > best) {
                    best = temp;
                }
            }
        }
        closedir(dir);
        return best;
    }
    static int safe_stoi(const string& s, int def) {
        if (s.empty()) return def;
        try { return stoi(s); } catch(...) { return def; }
    }
};

// ----------------------------------------------------------------------
// CPU Load
// ----------------------------------------------------------------------
class CpuLoad {
    unsigned long long last_idle = 0, last_total = 0;
public:
    int read() {
        ifstream f("/proc/stat");
        if (!f) return -1;
        string line;
        getline(f, line);
        istringstream iss(line);
        string cpu;
        unsigned long long user, nice, system, idle, iowait, irq, softirq, steal;
        if (!(iss >> cpu >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal))
            return -1;
        unsigned long long total = user + nice + system + idle + iowait + irq + softirq + steal;
        if (last_total == 0) { last_total = total; last_idle = idle; return 0; }
        unsigned long long total_diff = total - last_total;
        unsigned long long idle_diff = idle - last_idle;
        last_total = total; last_idle = idle;
        if (total_diff == 0) return 0;
        return (int)((total_diff - idle_diff) * 100 / total_diff);
    }
};

// ----------------------------------------------------------------------
// Fan Control
// ----------------------------------------------------------------------
class FanController {
    string pwm_path, enable_path;
    int pwm_max = 255;
    bool manual_mode = false;
    Config config;
public:
    FanController(const Config& cfg) : config(cfg) { detect(); }
    void detect() {
        std::error_code ec;
        if (!fs::exists("/sys/class/hwmon", ec)) {
            spdlog::warn("No hwmon directory found.");
            return;
        }
        for (const auto& entry : fs::directory_iterator("/sys/class/hwmon", ec)) {
            if (ec || !entry.is_directory(ec)) continue;
            string base = entry.path().string();
            for (int i = 0; i <= 7; ++i) {
                string pwm = base + "/pwm" + to_string(i);
                if (access(pwm.c_str(), F_OK) != 0) continue;
                pwm_path = pwm;
                string en = base + "/pwm" + to_string(i) + "_enable";
                if (access(en.c_str(), F_OK) == 0) enable_path = en;
                string maxf = base + "/pwm" + to_string(i) + "_max";
                if (access(maxf.c_str(), F_OK) == 0)
                    pwm_max = safe_stoi(read_file(maxf), 255);
                else
                    pwm_max = 255;
                spdlog::info("Fan detected: {} (max {})", pwm_path, pwm_max);
                break;
            }
            if (!pwm_path.empty()) break;
        }
        if (pwm_path.empty()) spdlog::warn("No fan control found.");
    }
    void update(int temp) {
        if (!opt_fan_control) {
            if (manual_mode) restore_auto();
            return;
        }
        if (pwm_path.empty() || temp < 0) return;
        if (!manual_mode) {
            if (temp >= config.fan_manual_threshold) {
                set_speed(calculate_speed(temp));
            }
        } else {
            if (temp < config.fan_auto_threshold) {
                restore_auto();
            } else {
                set_speed(calculate_speed(temp));
            }
        }
    }
    void restore_auto() {
        if (!enable_path.empty() && manual_mode && can_write(enable_path)) {
            write_file(enable_path, "2");
            manual_mode = false;
            spdlog::info("Fan restored to auto.");
        }
    }
private:
    int calculate_speed(int temp) const {
        if (temp >= 75) return 100;
        if (temp >= 65) return 80;
        if (temp >= 55) return 60;
        return 50;
    }
    void set_speed(int percent) {
        if (pwm_path.empty() || !can_write(pwm_path)) return;
        enable_manual();
        int pwm = (percent * pwm_max) / 100;
        pwm = max(0, min(pwm, pwm_max));
        write_file(pwm_path, to_string(pwm));
    }
    void enable_manual() {
        if (!enable_path.empty() && !manual_mode && can_write(enable_path)) {
            write_file(enable_path, "1");
            manual_mode = true;
        }
    }
    string read_file(const string& p) const { ifstream f(p); string s; getline(f, s); return s; }
    bool write_file(const string& p, const string& v) const { ofstream f(p); if (f) { f << v; return true; } return false; }
    bool can_write(const string& p) const { return access(p.c_str(), W_OK) == 0; }
    int safe_stoi(const string& s, int def) const { if (s.empty()) return def; try { return stoi(s); } catch(...) { return def; } }
};

// ----------------------------------------------------------------------
// Power Manager
// ----------------------------------------------------------------------
class PowerManager {
    map<int, string> original_governors;
    int original_swappiness = 60, original_dirty_ratio = 20, original_dirty_bg_ratio = 10;
    bool turbo_was_on = true;
    string orig_ipv6_all, orig_ipv6_def, orig_tcp_low, orig_tcp_fast;
    string orig_sched_min, orig_sched_wake;
    string orig_io_scheduler, orig_hugepages, orig_numa, orig_autogroup, orig_bbr;
    map<string, string> orig_idle_states;
    string orig_zram_disksize;
    bool dns_backed_up = false;
    bool stopped_bg_services = false;
    bool disabled_resolved = false;
    bool state_saved = false;

public:
    void save() {
        if (state_saved) return;
        std::error_code ec;
        int cores = sysconf(_SC_NPROCESSORS_ONLN);
        for (int i = 0; i < cores; ++i) {
            SysfsFile f("/sys/devices/system/cpu/cpu" + to_string(i) + "/cpufreq/scaling_governor");
            if (f.exists()) original_governors[i] = f.read();
        }
        original_swappiness = safe_stoi(read_file("/proc/sys/vm/swappiness"), 60);
        original_dirty_ratio = safe_stoi(read_file("/proc/sys/vm/dirty_ratio"), 20);
        original_dirty_bg_ratio = safe_stoi(read_file("/proc/sys/vm/dirty_background_ratio"), 10);

        SysfsFile intel("/sys/devices/system/cpu/intel_pstate/no_turbo");
        SysfsFile amd("/sys/devices/system/cpu/cpufreq/boost");
        if (intel.exists()) turbo_was_on = (intel.read() == "0");
        else if (amd.exists()) turbo_was_on = (amd.read() == "1");
        else turbo_was_on = true;

        orig_ipv6_all = read_file("/proc/sys/net/ipv6/conf/all/disable_ipv6");
        orig_ipv6_def = read_file("/proc/sys/net/ipv6/conf/default/disable_ipv6");
        orig_tcp_low = read_file("/proc/sys/net/ipv4/tcp_low_latency");
        orig_tcp_fast = read_file("/proc/sys/net/ipv4/tcp_fastopen");
        orig_sched_min = read_file("/proc/sys/kernel/sched_min_granularity_ns");
        orig_sched_wake = read_file("/proc/sys/kernel/sched_wakeup_granularity_ns");

        if (fs::exists("/sys/block", ec)) {
            for (const auto& entry : fs::directory_iterator("/sys/block", ec)) {
                if (ec || !entry.is_directory(ec)) continue;
                string path = entry.path().string() + "/queue/scheduler";
                SysfsFile f(path);
                if (f.exists()) { orig_io_scheduler = f.read(); break; }
            }
        }

        SysfsFile hp("/sys/kernel/mm/transparent_hugepage/enabled");
        if (hp.exists()) orig_hugepages = hp.read();
        SysfsFile numa("/proc/sys/kernel/numa_balancing");
        if (numa.exists()) orig_numa = numa.read();
        SysfsFile ag("/proc/sys/kernel/sched_autogroup_enabled");
        if (ag.exists()) orig_autogroup = ag.read();
        SysfsFile bbr("/proc/sys/net/ipv4/tcp_congestion_control");
        if (bbr.exists()) orig_bbr = bbr.read();

        for (int i = 0; i < cores; ++i) {
            string base = "/sys/devices/system/cpu/cpu" + to_string(i) + "/cpuidle";
            if (!fs::exists(base, ec)) continue;
            for (const auto& entry : fs::directory_iterator(base, ec)) {
                if (ec) continue;
                if (entry.path().filename().string().rfind("state", 0) == 0) {
                    SysfsFile f(entry.path().string() + "/disable");
                    if (f.exists()) orig_idle_states[entry.path().string()] = f.read();
                }
            }
        }

        SysfsFile zram("/sys/block/zram0/disksize");
        if (zram.exists()) orig_zram_disksize = zram.read();

        if (fs::exists("/etc/resolv.conf", ec)) {
            fs::copy_file("/etc/resolv.conf", RESOLV_BACKUP_PATH, fs::copy_options::overwrite_existing, ec);
            dns_backed_up = !ec;
        }

        state_saved = true;
        spdlog::info("Original state saved.");
    }

    void apply_selected() {
        std::error_code ec;
        spdlog::info("Applying all selected optimizations...");

        if (opt_cpu_governor) {
            int cores = sysconf(_SC_NPROCESSORS_ONLN);
            for (int i = 0; i < cores; ++i) {
                SysfsFile f("/sys/devices/system/cpu/cpu" + to_string(i) + "/cpufreq/scaling_governor");
                if (f.can_write()) f.write("performance");
            }
            spdlog::info("  CPU Governor -> performance");
        }

        if (opt_vm_tweaks) {
            write_file("/proc/sys/vm/swappiness", "10");
            write_file("/proc/sys/vm/dirty_ratio", "5");
            write_file("/proc/sys/vm/dirty_background_ratio", "3");
            spdlog::info("  VM Tweaks applied");
        }

        if (opt_turbo_boost) {
            SysfsFile intel("/sys/devices/system/cpu/intel_pstate/no_turbo");
            SysfsFile amd("/sys/devices/system/cpu/cpufreq/boost");
            if (intel.can_write()) intel.write("0");
            else if (amd.can_write()) amd.write("1");
            spdlog::info("  Turbo Boost enabled");
        }

        if (opt_ipv6_disable) {
            write_file("/proc/sys/net/ipv6/conf/all/disable_ipv6", "1");
            write_file("/proc/sys/net/ipv6/conf/default/disable_ipv6", "1");
            spdlog::info("  IPv6 disabled");
        }

        if (opt_network_tweaks) {
            write_file("/proc/sys/net/ipv4/tcp_low_latency", "1");
            write_file("/proc/sys/net/ipv4/tcp_fastopen", "3");
            spdlog::info("  Network TCP tweaks applied");
        }

        if (opt_scheduler) {
            write_file("/proc/sys/kernel/sched_min_granularity_ns", "500000");
            write_file("/proc/sys/kernel/sched_wakeup_granularity_ns", "500000");
            spdlog::info("  Scheduler tweaks applied");
        }

        if (opt_io_scheduler && fs::exists("/sys/block", ec)) {
            for (const auto& entry : fs::directory_iterator("/sys/block", ec)) {
                if (ec || !entry.is_directory(ec)) continue;
                string path = entry.path().string() + "/queue/scheduler";
                SysfsFile f(path);
                if (f.can_write()) {
                    string content = f.read();
                    if (content.find("mq-deadline") != string::npos)
                        f.write("mq-deadline");
                    else if (content.find("none") != string::npos)
                        f.write("none");
                }
            }
            spdlog::info("  I/O Scheduler set to mq-deadline/none");
        }

        if (opt_hugepages) {
            SysfsFile f("/sys/kernel/mm/transparent_hugepage/enabled");
            if (f.can_write()) f.write("always");
            spdlog::info("  Transparent Hugepages enabled");
        }

        if (opt_numa_balancing) {
            SysfsFile f("/proc/sys/kernel/numa_balancing");
            if (f.can_write()) f.write("0");
            spdlog::info("  NUMA balancing disabled");
        }

        if (opt_autogroup) {
            SysfsFile f("/proc/sys/kernel/sched_autogroup_enabled");
            if (f.can_write()) f.write("0");
            spdlog::info("  Scheduler autogroup disabled");
        }

        if (opt_cpu_idle) {
            int cores = sysconf(_SC_NPROCESSORS_ONLN);
            for (int i = 0; i < cores; ++i) {
                string base = "/sys/devices/system/cpu/cpu" + to_string(i) + "/cpuidle";
                if (!fs::exists(base, ec)) continue;
                for (const auto& entry : fs::directory_iterator(base, ec)) {
                    if (ec) continue;
                    if (entry.path().filename().string().rfind("state", 0) == 0) {
                        SysfsFile f(entry.path().string() + "/disable");
                        if (f.can_write()) f.write("1");
                    }
                }
            }
            spdlog::info("  CPU idle states disabled");
        }

        if (opt_bbr) {
            SysfsFile f("/proc/sys/net/ipv4/tcp_congestion_control");
            if (f.can_write()) {
                f.write("bbr");
                spdlog::info("  TCP congestion control set to BBR");
            } else {
                spdlog::warn("  BBR not supported on this kernel");
            }
        }

        if (opt_irq_affinity && fs::exists("/proc/irq", ec)) {
            int cores = sysconf(_SC_NPROCESSORS_ONLN);
            if (cores >= 2) {
                int target_core = min(cores - 1, 63);
                unsigned long long mask_val = (1ULL << target_core);
                char buf[32];
                snprintf(buf, sizeof(buf), "%llx", mask_val);
                for (const auto& entry : fs::directory_iterator("/proc/irq", ec)) {
                    if (ec || !entry.is_directory(ec)) continue;
                    string path = entry.path().string() + "/smp_affinity";
                    SysfsFile f(path);
                    if (f.can_write()) f.write(buf);
                }
                spdlog::info("  IRQ affinity set to core {}", target_core);
            }
        }

        if (opt_swap_usage) {
            SysfsFile f("/proc/sys/vm/swappiness");
            if (f.can_write()) {
                f.write("5");
                spdlog::info("  Swap usage reduced (swappiness=5)");
            }
        }

        if (opt_storage_to_ram) {
            system("modprobe zram 2>/dev/null");
            SysfsFile zram_reset("/sys/block/zram0/reset");
            SysfsFile zram("/sys/block/zram0/disksize");
            if (zram.exists()) {
                system("swapoff /dev/zram0 2>/dev/null");
                if (zram_reset.can_write()) zram_reset.write("1");
                if (zram.write("4G")) {
                    system("mkswap /dev/zram0 2>/dev/null");
                    system("swapon /dev/zram0 -p 100 2>/dev/null");
                    spdlog::info("  ZRAM enabled (4GB swap)");
                }
            } else {
                spdlog::warn("  ZRAM not supported on this kernel");
            }
        }

        if (opt_early_oom) {
            if (system("pgrep -x earlyoom >/dev/null 2>&1") != 0) {
                system("which earlyoom >/dev/null 2>&1 && earlyoom -m 10 -s 20 >/dev/null 2>&1 &");
                spdlog::info("  Early OOM started");
            }
        }

        if (opt_trim) {
            system("fstrim -a 2>/dev/null");
            spdlog::info("  TRIM executed");
        }

        if (opt_gpu_tweaks) {
            SysfsFile nvidia("/sys/module/nvidia/parameters/PowerMizerEnable");
            if (nvidia.exists()) nvidia.write("0x0001");
            SysfsFile amd_gpu("/sys/class/drm/card0/device/power_dpm_force_performance_level");
            if (amd_gpu.exists()) amd_gpu.write("high");
            SysfsFile intel_gpu("/sys/class/drm/card0/gt_min_freq_mhz");
            if (intel_gpu.exists()) intel_gpu.write("max");
            spdlog::info("  GPU tweaks applied");
        }

        if (opt_kernel_flags) {
            string cmdline = read_file("/proc/cmdline");
            if (cmdline.find("intel_pstate=active") == string::npos) {
                spdlog::warn("  Kernel flags require reboot to take effect (skipped)");
            }
        }

        if (opt_visual_effects) {
            system("gsettings set org.gnome.desktop.interface enable-animations false 2>/dev/null");
            spdlog::info("  Visual effects disabled (GNOME)");
        }

        if (opt_background_services) {
            system("systemctl stop bluetooth 2>/dev/null");
            system("systemctl stop cups 2>/dev/null");
            stopped_bg_services = true;
            spdlog::info("  Background services stopped");
        }

        if (opt_boot_optimize) {
            system("systemctl stop systemd-resolved 2>/dev/null");
            disabled_resolved = true;
            spdlog::info("  Boot optimization applied (resolved stopped)");
        }

        if (opt_dns_tweak) {
            ofstream resolv("/etc/resolv.conf");
            if (resolv) {
                resolv << "nameserver 8.8.8.8\nnameserver 1.1.1.1\n";
                spdlog::info("  DNS set to Google/Cloudflare");
            }
        }
    }

    void restore() {
        if (!state_saved) { spdlog::warn("No state saved to restore."); return; }
        std::error_code ec;
        for (auto& kv : original_governors) {
            SysfsFile f("/sys/devices/system/cpu/cpu" + to_string(kv.first) + "/cpufreq/scaling_governor");
            if (f.can_write()) f.write(kv.second);
        }
        write_file("/proc/sys/vm/swappiness", to_string(original_swappiness));
        write_file("/proc/sys/vm/dirty_ratio", to_string(original_dirty_ratio));
        write_file("/proc/sys/vm/dirty_background_ratio", to_string(original_dirty_bg_ratio));

        SysfsFile intel("/sys/devices/system/cpu/intel_pstate/no_turbo");
        SysfsFile amd("/sys/devices/system/cpu/cpufreq/boost");
        if (intel.can_write()) intel.write(turbo_was_on ? "0" : "1");
        else if (amd.can_write()) amd.write(turbo_was_on ? "1" : "0");

        if (!orig_tcp_low.empty()) write_file("/proc/sys/net/ipv4/tcp_low_latency", orig_tcp_low);
        if (!orig_tcp_fast.empty()) write_file("/proc/sys/net/ipv4/tcp_fastopen", orig_tcp_fast);
        if (!orig_sched_min.empty()) write_file("/proc/sys/kernel/sched_min_granularity_ns", orig_sched_min);
        if (!orig_sched_wake.empty()) write_file("/proc/sys/kernel/sched_wakeup_granularity_ns", orig_sched_wake);
        if (!orig_ipv6_all.empty()) write_file("/proc/sys/net/ipv6/conf/all/disable_ipv6", orig_ipv6_all);
        if (!orig_ipv6_def.empty()) write_file("/proc/sys/net/ipv6/conf/default/disable_ipv6", orig_ipv6_def);

        if (!orig_io_scheduler.empty() && fs::exists("/sys/block", ec)) {
            for (const auto& entry : fs::directory_iterator("/sys/block", ec)) {
                if (ec || !entry.is_directory(ec)) continue;
                SysfsFile f(entry.path().string() + "/queue/scheduler");
                if (f.can_write()) f.write(orig_io_scheduler);
                break;
            }
        }
        if (!orig_hugepages.empty()) {
            SysfsFile f("/sys/kernel/mm/transparent_hugepage/enabled");
            if (f.can_write()) f.write(orig_hugepages);
        }
        if (!orig_numa.empty()) {
            SysfsFile f("/proc/sys/kernel/numa_balancing");
            if (f.can_write()) f.write(orig_numa);
        }
        if (!orig_autogroup.empty()) {
            SysfsFile f("/proc/sys/kernel/sched_autogroup_enabled");
            if (f.can_write()) f.write(orig_autogroup);
        }
        if (!orig_bbr.empty()) {
            SysfsFile f("/proc/sys/net/ipv4/tcp_congestion_control");
            if (f.can_write()) f.write(orig_bbr);
        }
        for (auto& kv : orig_idle_states) {
            SysfsFile f(kv.first);
            if (f.can_write()) f.write(kv.second);
        }

        if (!orig_zram_disksize.empty()) {
            system("swapoff /dev/zram0 2>/dev/null");
            SysfsFile zram_reset("/sys/block/zram0/reset");
            if (zram_reset.can_write()) zram_reset.write("1");
        }

        if (dns_backed_up && fs::exists(RESOLV_BACKUP_PATH, ec)) {
            fs::copy_file(RESOLV_BACKUP_PATH, "/etc/resolv.conf", fs::copy_options::overwrite_existing, ec);
            dns_backed_up = false;
        }

        if (opt_visual_effects) {
            system("gsettings set org.gnome.desktop.interface enable-animations true 2>/dev/null");
        }
        if (stopped_bg_services) {
            system("systemctl start bluetooth 2>/dev/null");
            system("systemctl start cups 2>/dev/null");
            stopped_bg_services = false;
        }
        if (disabled_resolved) {
            system("systemctl start systemd-resolved 2>/dev/null");
            disabled_resolved = false;
        }

        state_saved = false;
        spdlog::info("All settings restored.");
    }

    bool is_saved() const { return state_saved; }

private:
    string read_file(const string& p) const { ifstream f(p); string s; getline(f, s); return s; }
    bool write_file(const string& p, const string& v) const { SysfsFile f(p); return f.write(v); }
    int safe_stoi(const string& s, int def) const { if (s.empty()) return def; try { return stoi(s); } catch(...) { return def; } }
};

// ----------------------------------------------------------------------
// Process Booster
// ----------------------------------------------------------------------
class ProcessBooster {
    int boosted_pid = -1, original_nice = 0, original_oom = 0;
    cpu_set_t original_affinity;
    bool affinity_saved = false;
    vector<string> games;
    int physical_cores;

public:
    ProcessBooster(const vector<string>& game_list) : games(game_list) {
        physical_cores = detect_physical_cores();
        if (physical_cores < 1) physical_cores = sysconf(_SC_NPROCESSORS_ONLN);
    }

    bool boost() {
        if (!opt_game_boost) { spdlog::info("Game boost disabled."); return false; }
        vector<pair<int, string>> procs;
        DIR* proc = opendir("/proc");
        if (!proc) return false;
        struct dirent* entry;
        while ((entry = readdir(proc))) {
            if (!isdigit(static_cast<unsigned char>(entry->d_name[0]))) continue;
            int pid = atoi(entry->d_name);
            string stat_path = "/proc/" + to_string(pid) + "/stat";
            ifstream statf(stat_path);
            if (!statf) continue;
            string line;
            getline(statf, line);
            size_t open_paren = line.find('(');
            size_t close_paren = line.rfind(')');
            if (open_paren == string::npos || close_paren == string::npos || close_paren <= open_paren) continue;
            string pname = line.substr(open_paren + 1, close_paren - open_paren - 1);
            procs.push_back({pid, pname});
        }
        closedir(proc);

        int target_pid = -1;
        string target_name;
        for (const string& game : games) {
            for (const auto& p : procs) {
                if (p.second.find(game) != string::npos) {
                    target_pid = p.first;
                    target_name = p.second;
                    break;
                }
            }
            if (target_pid > 0) break;
        }
        if (target_pid <= 0) { spdlog::info("No matching game found."); return false; }

        errno = 0;
        original_nice = getpriority(PRIO_PROCESS, target_pid);
        if (errno != 0) original_nice = 0;

        CPU_ZERO(&original_affinity);
        if (sched_getaffinity(target_pid, sizeof(original_affinity), &original_affinity) == 0)
            affinity_saved = true;

        cpu_set_t mask;
        CPU_ZERO(&mask);
        if (physical_cores >= 4) {
            CPU_SET(physical_cores - 2, &mask);
            CPU_SET(physical_cores - 1, &mask);
        } else {
            for (int i = 0; i < physical_cores; ++i) CPU_SET(i, &mask);
        }
        if (sched_setaffinity(target_pid, sizeof(mask), &mask) != 0)
            spdlog::warn("Failed to set CPU affinity for PID {}", target_pid);

        if (setpriority(PRIO_PROCESS, target_pid, -15) != 0)
            spdlog::warn("Failed to set nice level for PID {}", target_pid);

        SysfsFile oom_file("/proc/" + to_string(target_pid) + "/oom_score_adj");
        original_oom = safe_stoi(oom_file.read(), 0);
        if (!oom_file.write("-1000"))
            spdlog::warn("Failed to set OOM score for PID {}", target_pid);

        boosted_pid = target_pid;
        spdlog::info("Boosted game: {} (PID {})", target_name, target_pid);
        return true;
    }

    void restore() {
        if (boosted_pid <= 0) return;
        SysfsFile oom_file("/proc/" + to_string(boosted_pid) + "/oom_score_adj");
        oom_file.write(to_string(original_oom));
        setpriority(PRIO_PROCESS, boosted_pid, original_nice);
        if (affinity_saved)
            sched_setaffinity(boosted_pid, sizeof(original_affinity), &original_affinity);
        spdlog::info("Restored game priority for PID {}", boosted_pid);
        boosted_pid = -1;
        affinity_saved = false;
    }

private:
    int detect_physical_cores() {
        ifstream cpuinfo("/proc/cpuinfo");
        if (!cpuinfo.is_open()) return sysconf(_SC_NPROCESSORS_ONLN);
        map<int, int> socket_cores;
        int current_phys_id = -1, cores_in_current = 0;
        string line;
        while (getline(cpuinfo, line)) {
            if (line.find("physical id") == 0) {
                size_t pos = line.find(":");
                if (pos != string::npos)
                    current_phys_id = safe_stoi(line.substr(pos + 1), -1);
            } else if (line.find("cpu cores") == 0) {
                size_t pos = line.find(":");
                if (pos != string::npos) {
                    cores_in_current = safe_stoi(line.substr(pos + 1), 0);
                    if (current_phys_id >= 0 && cores_in_current > 0)
                        socket_cores[current_phys_id] = cores_in_current;
                }
            }
        }
        if (!socket_cores.empty()) {
            int total = 0;
            for (auto& kv : socket_cores) total += kv.second;
            return total;
        }
        return sysconf(_SC_NPROCESSORS_ONLN);
    }
    int safe_stoi(const string& s, int def) const { if (s.empty()) return def; try { return stoi(s); } catch(...) { return def; } }
};

// ----------------------------------------------------------------------
// Utility Functions
// ----------------------------------------------------------------------
void clean_system_cache() {
    spdlog::info("Cleaning system cache...");
    sync();
    SysfsFile drop("/proc/sys/vm/drop_caches");
    if (drop.can_write()) { drop.write("3"); spdlog::info("Cache dropped."); }
    else { spdlog::warn("Cannot drop cache (run as root)."); }
    system("systemctl restart systemd-resolved 2>/dev/null || true");
    spdlog::info("Cache cleaned.");
}

void virus_scan() {
    spdlog::info("Starting virus scan with ClamAV...");
    if (system("which clamscan >/dev/null 2>&1") != 0) {
        spdlog::warn("ClamAV not installed. Install with: sudo apt install clamav");
        return;
    }
    int ret = system("clamscan -r --quiet /home 2>/dev/null &");
    if (ret == 0) {
        spdlog::info("ClamAV scan started in background.");
    } else {
        spdlog::warn("Failed to start ClamAV scan.");
    }
}

void list_startup_apps() {
    std::error_code ec;
    spdlog::info("Startup applications:");
    system("systemctl --user list-unit-files --type=service --state=enabled 2>/dev/null | head -20");
    string home = getenv("HOME") ? getenv("HOME") : "/home/user";
    string autostart = home + "/.config/autostart/";
    if (fs::exists(autostart, ec)) {
        spdlog::info("Autostart .desktop files:");
        for (const auto& entry : fs::directory_iterator(autostart, ec)) {
            if (!ec && entry.path().extension() == ".desktop") {
                spdlog::info("  {}", entry.path().filename().string());
            }
        }
    }
}

void signal_handler(int);
void daemonize();

// ----------------------------------------------------------------------
// Main Engine
// ----------------------------------------------------------------------
class YahyaEngine {
    Config config;
    PowerManager power;
    ProcessBooster booster;
    FanController fan;
    atomic<bool> boost_active{false};
    atomic<bool> stop_requested{false};
    std::thread boost_thread;

public:
    YahyaEngine() : booster(config.games), fan(config) {}

    void load_config() {
        config = ::load_config();
        fan = FanController(config);
    }

    void start_boost(int minutes, bool preview = false) {
        if (boost_active) {
            spdlog::warn("Boost already active.");
            return;
        }
        if (boost_thread.joinable()) {
            boost_thread.join();
        }

        if (preview) {
            cout << "PREVIEW: CPU_Gov=" << opt_cpu_governor
                 << " VM=" << opt_vm_tweaks
                 << " Turbo=" << opt_turbo_boost
                 << " IPv6_Off=" << opt_ipv6_disable
                 << " Net=" << opt_network_tweaks
                 << " Sched=" << opt_scheduler
                 << " GameBoost=" << opt_game_boost
                 << " Fan=" << opt_fan_control << "\n";
            spdlog::info("PREVIEW: would apply all selected optimizations.");
            return;
        }

        spdlog::info("Starting boost for {} minutes with selected features.", minutes);
        power.save();
        power.apply_selected();

        if (opt_game_boost) {
            booster.boost();
        } else {
            spdlog::info("Game boost skipped (disabled).");
        }

        boost_active = true;
        stop_requested = false;
        auto end_time = steady_clock::now() + minutes * 60s;

        boost_thread = std::thread([this, end_time]() {
            while (!stop_requested.load() && !g_shutdown_requested.load()) {
                std::this_thread::sleep_for(5s);
                if (steady_clock::now() >= end_time) {
                    spdlog::info("Boost time elapsed.");
                    break;
                }
                int temp = TemperatureSensor::read();
                if (temp < 0) continue;
                if (temp >= EMERGENCY_TEMP) {
                    spdlog::warn("EMERGENCY: CPU {}°C exceeds {}°C. Stopping boost.", temp, EMERGENCY_TEMP);
                    break;
                }
                if (temp > 85) {
                    spdlog::warn("High temperature: {}°C", temp);
                }
                fan.update(temp);
            }
            stop_boost_internal();
        });
    }

    void stop_boost_internal() {
        if (!boost_active) return;
        boost_active = false;
        power.restore();
        booster.restore();
        fan.restore_auto();
        spdlog::info("Boost stopped and settings restored.");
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
        fan.restore_auto();
        spdlog::info("All settings restored.");
    }

    void daemon_mode() {
        spdlog::info("Daemon started, monitoring temperature every 30s.");
        while (!g_shutdown_requested.load()) {
            int temp = TemperatureSensor::read();
            if (temp >= 0) {
                if (temp > 85) spdlog::warn("High temperature: {}°C", temp);
                fan.update(temp);
            }
            this_thread::sleep_for(30s);
        }
        restore_all();
    }

    ~YahyaEngine() {
        stop_boost();
    }
};

// ----------------------------------------------------------------------
// Advanced TUI (Text User Interface)
// ----------------------------------------------------------------------
void advanced_menu(YahyaEngine& engine) {
    while (!g_shutdown_requested.load()) {
        cout << "\033[2J\033[1;1H";
        cout << "\033[1;36m═══════════════════════════════════════════════════════════\033[0m\n";
        cout << "\033[1;32m   Yahya Optimizer v5.2 Ultimate (25 Linux Modules)   \033[0m\n";
        cout << "\033[1;36m═══════════════════════════════════════════════════════════\033[0m\n";
        cout << "  [1] CPU Governor          : " << (opt_cpu_governor   ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [2] VM Tweaks             : " << (opt_vm_tweaks      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [3] Turbo Boost           : " << (opt_turbo_boost    ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [4] IPv6 Disable          : " << (opt_ipv6_disable   ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [5] Network Tweaks        : " << (opt_network_tweaks ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [6] Scheduler Tweaks      : " << (opt_scheduler      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [7] Game Boost            : " << (opt_game_boost     ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [8] Fan Control           : " << (opt_fan_control    ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [9] I/O Scheduler         : " << (opt_io_scheduler   ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [a] Hugepages             : " << (opt_hugepages      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [b] NUMA Balancing        : " << (opt_numa_balancing ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [c] Autogroup             : " << (opt_autogroup      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [d] CPU Idle              : " << (opt_cpu_idle       ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [e] BBR Congestion        : " << (opt_bbr            ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [f] IRQ Affinity          : " << (opt_irq_affinity   ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [g] Swap Usage            : " << (opt_swap_usage     ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [h] Storage->RAM (ZRAM)   : " << (opt_storage_to_ram ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [i] Early OOM             : " << (opt_early_oom      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [j] TRIM (SSD)            : " << (opt_trim           ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [k] GPU Tweaks            : " << (opt_gpu_tweaks     ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [l] Kernel Flags          : " << (opt_kernel_flags   ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [m] Visual Effects        : " << (opt_visual_effects ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [n] Background Services   : " << (opt_background_services ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [o] Boot Optimization     : " << (opt_boot_optimize  ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "  [p] DNS Tweak             : " << (opt_dns_tweak      ? "\033[1;32m[x] Enabled\033[0m" : "\033[1;31m[ ] Disabled\033[0m") << "\n";
        cout << "\033[1;36m═══════════════════════════════════════════════════════════\033[0m\n";
        cout << "  [B] Start Boost  [S] Stop Boost  [R] Restore All\n";
        cout << "  [V] Virus Scan  [C] Clean Cache  [L] Startup Apps\n";
        cout << "  [M] Realtime Monitor (10s)  [Q] Quit (Background)\n";
        cout << "\n  Boost is " << (engine.is_boost_active() ? "\033[1;32mACTIVE\033[0m" : "\033[1;31mINACTIVE\033[0m") << "\n";
        cout << "  Enter choice: ";
        cout.flush();

        char ch;
        if (!(cin >> ch)) break;
        cin.ignore(10000, '\n');
        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));

        if (ch >= '1' && ch <= '9') {
            int idx = ch - '1';
            switch (idx) {
                case 0: opt_cpu_governor   = !opt_cpu_governor;   break;
                case 1: opt_vm_tweaks      = !opt_vm_tweaks;      break;
                case 2: opt_turbo_boost    = !opt_turbo_boost;    break;
                case 3: opt_ipv6_disable   = !opt_ipv6_disable;   break;
                case 4: opt_network_tweaks = !opt_network_tweaks; break;
                case 5: opt_scheduler      = !opt_scheduler;      break;
                case 6: opt_game_boost     = !opt_game_boost;     break;
                case 7: opt_fan_control    = !opt_fan_control;    break;
                case 8: opt_io_scheduler   = !opt_io_scheduler;   break;
            }
            continue;
        }
        if (ch >= 'a' && ch <= 'p') {
            int idx = ch - 'a';
            switch (idx) {
                case 0: opt_hugepages      = !opt_hugepages;      break;
                case 1: opt_numa_balancing = !opt_numa_balancing; break;
                case 2: opt_autogroup      = !opt_autogroup;      break;
                case 3: opt_cpu_idle       = !opt_cpu_idle;       break;
                case 4: opt_bbr            = !opt_bbr;            break;
                case 5: opt_irq_affinity   = !opt_irq_affinity;   break;
                case 6: opt_swap_usage     = !opt_swap_usage;     break;
                case 7: opt_storage_to_ram = !opt_storage_to_ram; break;
                case 8: opt_early_oom      = !opt_early_oom;      break;
                case 9: opt_trim           = !opt_trim;           break;
                case 10: opt_gpu_tweaks    = !opt_gpu_tweaks;     break;
                case 11: opt_kernel_flags  = !opt_kernel_flags;   break;
                case 12: opt_visual_effects = !opt_visual_effects; break;
                case 13: opt_background_services = !opt_background_services; break;
                case 14: opt_boot_optimize = !opt_boot_optimize;  break;
                case 15: opt_dns_tweak     = !opt_dns_tweak;      break;
            }
            continue;
        }

        switch (ch) {
            case 'b':
                if (engine.is_boost_active()) {
                    cout << "Boost already running.\nPress Enter...";
                    cin.get();
                    break;
                }
                engine.start_boost(load_config().boost_minutes, false);
                cout << "Boost started.\nPress Enter...";
                cin.get();
                break;
            case 's':
                if (engine.is_boost_active()) {
                    engine.stop_boost();
                    cout << "Boost stopped.\nPress Enter...";
                } else {
                    cout << "Boost not active.\nPress Enter...";
                }
                cin.get();
                break;
            case 'r':
                engine.restore_all();
                cout << "All settings restored.\nPress Enter...";
                cin.get();
                break;
            case 'v':
                virus_scan();
                cout << "Virus scan started.\nPress Enter...";
                cin.get();
                break;
            case 'c':
                clean_system_cache();
                cout << "Cache cleaned.\nPress Enter...";
                cin.get();
                break;
            case 'l':
                list_startup_apps();
                cout << "Startup apps listed in log.\nPress Enter...";
                cin.get();
                break;
            case 'm': {
                CpuLoad cpu_load;
                cout << "\033[2J\033[1;1H";
                cout << "===== Realtime Monitor (5 samples) =====\n";
                for (int i = 0; i < 5 && !g_shutdown_requested.load(); ++i) {
                    int load = cpu_load.read();
                    int temp = TemperatureSensor::read();
                    cout << "CPU Load: " << (load >= 0 ? to_string(load) : "N/A") << "% | "
                         << "CPU Temp: " << (temp > 0 ? to_string(temp) : "N/A") << "°C\n";
                    this_thread::sleep_for(2s);
                }
                cout << "Press Enter...";
                cin.get();
                break;
            }
            case 'q':
                if (engine.is_boost_active()) {
                    cout << "Boost is active. Stopping and going to background...\n";
                    engine.stop_boost();
                }
                daemonize();
                engine.daemon_mode();
                return;
            default:
                cout << "Invalid option.\nPress Enter...";
                cin.get();
                break;
        }
    }
}

// ----------------------------------------------------------------------
// Signal Handler
// ----------------------------------------------------------------------
void signal_handler(int) {
    g_shutdown_requested.store(true);
}

// ----------------------------------------------------------------------
// Daemonize
// ----------------------------------------------------------------------
void daemonize() {
    pid_t pid = fork();
    if (pid < 0) exit(1);
    if (pid > 0) exit(0);
    if (setsid() < 0) exit(1);
    if (chdir("/") != 0) exit(1);
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd < 0) exit(1);
    dup2(nullfd, STDIN_FILENO);
    dup2(nullfd, STDOUT_FILENO);
    dup2(nullfd, STDERR_FILENO);
    if (nullfd > STDERR_FILENO) close(nullfd);
    spdlog::info("Daemonized successfully.");
}

// ----------------------------------------------------------------------
// main()
// ----------------------------------------------------------------------
int main(int argc, char* argv[]) {
    if (geteuid() != 0) {
        const char* pkexec_path = "/usr/bin/pkexec";
        if (access(pkexec_path, X_OK) == 0 && getenv("DISPLAY") != nullptr) {
            vector<char*> cargs;
            cargs.push_back(const_cast<char*>(pkexec_path));
            for (int i = 0; i < argc; ++i) cargs.push_back(argv[i]);
            cargs.push_back(nullptr);
            execvp(cargs[0], cargs.data());
        }

        vector<char*> sargs;
        sargs.push_back(const_cast<char*>("sudo"));
        for (int i = 0; i < argc; ++i) sargs.push_back(argv[i]);
        sargs.push_back(nullptr);
        execvp("sudo", sargs.data());
        cerr << "Failed to elevate privileges via sudo.\n";
        return 1;
    }

    FileLock lock(LOCK_PATH);
    if (!lock.is_locked()) {
        cerr << "Another instance is already running." << endl;
        return 1;
    }

    init_logging();
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    Config config = load_config();
    YahyaEngine engine;
    engine.load_config();

    if (argc >= 2) {
        string cmd = argv[1];
        if (cmd == "--boost") {
            int minutes = (argc >= 3) ? atoi(argv[2]) : config.boost_minutes;
            minutes = max(1, min(minutes, MAX_BOOST_MINUTES));
            engine.start_boost(minutes, false);
            while (engine.is_boost_active() && !g_shutdown_requested.load()) {
                std::this_thread::sleep_for(1s);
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
            std::cout << "Yahya Optimizer for Linux v5.2 Ultimate (Open Source)\n";
            return 0;
        } else if (cmd == "--help") {
            std::cout << "Yahya Optimizer for Linux v5.2 Ultimate\n"
                      << "  --boost [min]   : Full power mode\n"
                      << "  --preview       : Preview current toggles\n"
                      << "  --daemon        : Run background temperature monitor\n"
                      << "  --restore       : Restore original settings\n"
                      << "  --version       : Show version\n"
                      << "  --help          : This help\n";
            return 0;
        }
    }

    advanced_menu(engine);
    return 0;
}
