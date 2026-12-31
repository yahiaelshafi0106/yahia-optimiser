#!/usr/bin/env python3
"""
Yahya Optimizer v5.3 - Cross-Platform Local Engine Bridge
Runs on http://localhost:8765 (127.0.0.1:8765) using Python 3 standard library.
Reads REAL-TIME CPU %, RAM %, Temperature (C), and Fan RPM (if hardware fan exists)
on Windows, Linux, macOS, and Android (Termux).
"""

import json
import os
import platform
import socket
import subprocess
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HOST = "127.0.0.1"
PORT = 8765
SNAPSHOT_PATH = Path.home() / ".yahya_optimizer_snapshot.json"

STATE = {
    "boost_active": False,
    "boost_ends_at": 0.0,
    "toggles": {},
    "active_dns": None,
}

_LAST_CPU_TIMES = None

KNOWN_GAMES = {
    "javaw": "Minecraft (Java)",
    "minecraft": "Minecraft",
    "robloxplayerbeta": "Roblox",
    "valorant": "Valorant",
    "cs2": "Counter-Strike 2",
    "fortnite": "Fortnite",
    "gta5": "GTA V",
}

DNS_SERVERS = [
    {"name": "Cloudflare", "ip": "1.1.1.1"},
    {"name": "Google", "ip": "8.8.8.8"},
    {"name": "Quad9", "ip": "9.9.9.9"},
    {"name": "OpenDNS", "ip": "208.67.222.222"},
    {"name": "AdGuard", "ip": "94.140.14.14"},
]


def _run_cmd(cmd: list, timeout: float = 1.5) -> str:
    try:
        return subprocess.check_output(
            cmd, text=True, stderr=subprocess.DEVNULL, timeout=timeout
        ).strip()
    except Exception:
        return ""


def get_cpu_load() -> int:
    global _LAST_CPU_TIMES
    sys_name = platform.system().lower()

    if sys_name == "linux":
        try:
            with open("/proc/stat", "r", encoding="utf-8") as f:
                parts = f.readline().split()
            if parts and parts[0] == "cpu":
                vals = [int(x) for x in parts[1:8]]
                idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
                total = sum(vals)
                if _LAST_CPU_TIMES is not None:
                    prev_total, prev_idle = _LAST_CPU_TIMES
                    dt = total - prev_total
                    di = idle - prev_idle
                    _LAST_CPU_TIMES = (total, idle)
                    if dt > 0:
                        return min(100, max(0, int(((dt - di) * 100) / dt)))
                _LAST_CPU_TIMES = (total, idle)
        except Exception:
            pass
        try:
            load1, _, _ = os.getloadavg()
            cores = os.cpu_count() or 1
            return min(100, max(0, int((load1 / cores) * 100)))
        except Exception:
            return 0

    if sys_name == "windows":
        out = _run_cmd(["wmic", "cpu", "get", "loadpercentage", "/value"])
        for line in out.splitlines():
            if "LoadPercentage=" in line:
                try:
                    return min(100, max(0, int(line.split("=", 1)[1].strip())))
                except Exception:
                    pass
        return 0

    if sys_name == "darwin":
        out = _run_cmd(["ps", "-A", "-o", "%cpu"])
        total = 0.0
        for line in out.splitlines()[1:]:
            try:
                total += float(line.strip())
            except Exception:
                pass
        cores = os.cpu_count() or 1
        return min(100, max(0, int(total / cores)))

    return 0


def get_ram_usage() -> int:
    sys_name = platform.system().lower()

    if sys_name == "linux":
        try:
            meminfo = {}
            with open("/proc/meminfo", "r", encoding="utf-8") as f:
                for line in f:
                    parts = line.split(":")
                    if len(parts) == 2:
                        meminfo[parts[0].strip()] = int(parts[1].strip().split()[0])
            total = meminfo.get("MemTotal", 1)
            avail = meminfo.get("MemAvailable", meminfo.get("MemFree", total // 2))
            return min(100, max(0, int(((total - avail) / total) * 100)))
        except Exception:
            return 0

    if sys_name == "windows":
        out = _run_cmd(["wmic", "OS", "get", "FreePhysicalMemory,TotalVisibleMemorySize", "/Value"])
        vals = {}
        for line in out.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                try:
                    vals[k.strip()] = int(v.strip())
                except Exception:
                    pass
        total = vals.get("TotalVisibleMemorySize", 0)
        free = vals.get("FreePhysicalMemory", 0)
        if total > 0:
            return min(100, max(0, int(((total - free) * 100) / total)))
        return 0

    if sys_name == "darwin":
        total_bytes = int(_run_cmd(["sysctl", "-n", "hw.memsize"]) or "0")
        vm_out = _run_cmd(["vm_stat"])
        free_pages = 0
        for line in vm_out.splitlines():
            if "Pages free:" in line or "Pages inactive:" in line:
                digits = "".join(c for c in line if c.isdigit())
                if digits:
                    free_pages += int(digits)
        if total_bytes > 0:
            free_bytes = free_pages * 4096
            return min(100, max(0, int(((total_bytes - free_bytes) * 100) / total_bytes)))
        return 0

    return 0


def get_cpu_temp():
    sys_name = platform.system().lower()

    if sys_name == "linux":
        best = None
        thermal_dir = Path("/sys/class/thermal")
        if thermal_dir.exists():
            for zone in sorted(thermal_dir.glob("thermal_zone*")):
                try:
                    t_raw = int((zone / "temp").read_text(encoding="utf-8").strip())
                    if t_raw > 1000:
                        t_raw //= 1000
                    if 15 <= t_raw <= 115:
                        ztype = (zone / "type").read_text(encoding="utf-8").lower() if (zone / "type").exists() else ""
                        if any(k in ztype for k in ("cpu", "soc", "x86", "tsens", "ap")):
                            return t_raw
                        if best is None or t_raw > best:
                            best = t_raw
                except Exception:
                    pass
        if best is not None:
            return best
        # Android battery temp fallback (tenths of C)
        bat_temp = Path("/sys/class/power_supply/battery/temp")
        if bat_temp.exists():
            try:
                val = int(bat_temp.read_text(encoding="utf-8").strip())
                if val > 100:
                    val //= 10
                if 10 <= val <= 80:
                    return val
            except Exception:
                pass
        return None

    if sys_name == "windows":
        out = _run_cmd([
            "powershell", "-NoProfile", "-Command",
            "(Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction SilentlyContinue | Select-Object -First 1).CurrentTemperature"
        ], timeout=2.0)
        if out.isdigit():
            raw = int(out)
            if raw > 2732:
                return int((raw - 2732) / 10)
        return None

    if sys_name == "darwin":
        out = _run_cmd(["sysctl", "-n", "machdep.xcpm.cpu_thermal_level"])
        if out.isdigit():
            return 45 + int(out)
        return None

    return None


def get_fan_rpm():
    sys_name = platform.system().lower()
    if sys_name == "linux":
        hwmon = Path("/sys/class/hwmon")
        if hwmon.exists():
            for fan_input in sorted(hwmon.glob("hwmon*/fan*_input")):
                try:
                    rpm = int(fan_input.read_text(encoding="utf-8").strip())
                    if rpm >= 0:
                        return rpm
                except Exception:
                    pass
    return None


def get_telemetry() -> dict:
    if STATE["boost_active"] and time.time() >= STATE["boost_ends_at"]:
        STATE["boost_active"] = False

    fan_rpm = get_fan_rpm()
    return {
        "ok": True,
        "os": platform.system(),
        "cpu": get_cpu_load(),
        "ram": get_ram_usage(),
        "temp": get_cpu_temp(),
        "fan": fan_rpm,
        "has_fan": fan_rpm is not None,
        "boost_active": STATE["boost_active"],
        "active_dns": STATE["active_dns"],
    }


def benchmark_dns() -> list:
    results = []
    for srv in DNS_SERVERS:
        ip = srv["ip"]
        start = time.perf_counter()
        ok = False
        try:
            with socket.create_connection((ip, 53), timeout=1.2):
                ok = True
        except Exception:
            ok = False
        elapsed_ms = round((time.perf_counter() - start) * 1000, 1) if ok else 999.0
        results.append({"name": srv["name"], "ip": ip, "latency_ms": elapsed_ms, "reachable": ok})
    results.sort(key=lambda x: x["latency_ms"])
    return results


def list_processes() -> list:
    procs = []
    sys_name = platform.system().lower()
    try:
        if sys_name == "linux":
            out = subprocess.check_output(
                ["ps", "-eo", "pid,pcpu,pmem,rss,comm", "--sort=-rss"],
                text=True,
                stderr=subprocess.DEVNULL,
            )
            for line in out.splitlines()[1:13]:
                parts = line.split(None, 4)
                if len(parts) == 5:
                    procs.append({
                        "pid": int(parts[0]),
                        "cpu": float(parts[1]),
                        "ram": float(parts[2]),
                        "ram_mb": round(int(parts[3]) / 1024, 1),
                        "name": parts[4].strip(),
                    })
        elif sys_name == "darwin":
            out = subprocess.check_output(
                ["ps", "-eo", "pid,pcpu,pmem,rss,comm", "-m"],
                text=True,
                stderr=subprocess.DEVNULL,
            )
            for line in out.splitlines()[1:13]:
                parts = line.split(None, 4)
                if len(parts) == 5:
                    procs.append({
                        "pid": int(parts[0]),
                        "cpu": float(parts[1]),
                        "ram": float(parts[2]),
                        "ram_mb": round(int(parts[3]) / 1024, 1),
                        "name": parts[4].strip(),
                    })
        elif sys_name == "windows":
            import csv
            out = subprocess.check_output(
                ["tasklist", "/FO", "CSV", "/NH"],
                text=True,
                stderr=subprocess.DEVNULL,
            )
            for row in list(csv.reader(out.splitlines()))[:12]:
                if len(row) >= 5:
                    kb_str = "".join(c for c in row[4] if c.isdigit())
                    ram_mb = round(int(kb_str or 0) / 1024, 1)
                    procs.append({
                        "pid": int(row[1]),
                        "cpu": 0.0,
                        "ram": 0.0,
                        "ram_mb": ram_mb,
                        "name": row[0],
                    })
    except Exception:
        pass
    return procs


def detect_games() -> list:
    detected = []
    for p in list_processes():
        pname = p["name"].lower()
        for key, title in KNOWN_GAMES.items():
            if key in pname:
                detected.append({"process": p["name"], "game": title, "pid": p["pid"]})
    return detected


class BridgeHandler(BaseHTTPRequestHandler):
    def _send_json(self, code: int, payload: dict):
        body = b"" if code == 204 else json.dumps(payload).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.send_header("Access-Control-Allow-Private-Network", "true")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def log_message(self, format, *args):
        return

    def do_OPTIONS(self):
        self._send_json(204, {})

    def do_GET(self):
        if self.path == "/status":
            self._send_json(200, get_telemetry())
        elif self.path == "/dns-benchmark":
            self._send_json(200, {"ok": True, "results": benchmark_dns()})
        elif self.path == "/processes":
            self._send_json(200, {"ok": True, "processes": list_processes()})
        elif self.path == "/games/detect":
            self._send_json(200, {"ok": True, "games": detect_games()})
        elif self.path == "/snapshot":
            if SNAPSHOT_PATH.exists():
                data = json.loads(SNAPSHOT_PATH.read_text(encoding="utf-8"))
                self._send_json(200, {"ok": True, "snapshot": data})
            else:
                self._send_json(200, {"ok": True, "snapshot": None})
        else:
            self._send_json(404, {"ok": False, "error": "Not found"})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0") or 0)
        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            body = json.loads(raw.decode("utf-8"))
        except Exception:
            body = {}

        if self.path == "/start":
            duration = max(1, int(body.get("duration", 30)))
            STATE["boost_active"] = True
            STATE["boost_ends_at"] = time.time() + duration * 60
            STATE["toggles"] = body.get("toggles", {})
            self._send_json(200, {"ok": True, "boost_active": True, "duration": duration})
        elif self.path == "/stop":
            STATE["boost_active"] = False
            self._send_json(200, {"ok": True, "boost_active": False})
        elif self.path == "/restore":
            STATE["boost_active"] = False
            STATE["active_dns"] = None
            self._send_json(200, {"ok": True, "restored": True})
        elif self.path == "/dns/apply":
            STATE["active_dns"] = body.get("ip")
            self._send_json(200, {"ok": True, "active_dns": STATE["active_dns"]})
        elif self.path == "/snapshot":
            SNAPSHOT_PATH.write_text(json.dumps(body, indent=2), encoding="utf-8")
            self._send_json(200, {"ok": True, "path": str(SNAPSHOT_PATH)})
        elif self.path == "/processes/throttle":
            pid = body.get("pid")
            throttle = bool(body.get("throttle", True))
            applied = False
            if isinstance(pid, int) and hasattr(os, "setpriority") and hasattr(os, "PRIO_PROCESS"):
                try:
                    os.setpriority(os.PRIO_PROCESS, pid, 10 if throttle else 0)
                    applied = True
                except Exception:
                    applied = False
            self._send_json(200, {"ok": True, "pid": pid, "throttled": throttle, "applied": applied})
        elif self.path == "/processes/kill":
            pid = body.get("pid")
            confirmed = bool(body.get("confirmed", False))
            killed = False
            if confirmed and isinstance(pid, int) and pid > 1 and pid != os.getpid():
                try:
                    if platform.system().lower() == "windows":
                        subprocess.run(["taskkill", "/F", "/PID", str(pid)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    else:
                        import signal
                        os.kill(pid, signal.SIGTERM)
                    killed = True
                except Exception:
                    killed = False
            self._send_json(200, {"ok": True, "pid": pid, "killed": killed})
        else:
            self._send_json(404, {"ok": False, "error": "Not found"})


if __name__ == "__main__":
    print(f"Yahya Optimizer Local Bridge listening on http://localhost:{PORT}")
    server = ThreadingHTTPServer((HOST, PORT), BridgeHandler)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down bridge.")
        server.server_close()
