# ⚡ Yahya Optimizer (v5.2 Ultimate)

> يعطي دفعة للجهاز أياً كان نظام التشغيل — Cross-platform performance optimizer dashboard & local engine bridge.

[![License: MIT](https://img.shields.io/badge/License-MIT-00ffcc.svg)](LICENSE)

## ✨ Features
- **Live Telemetry & Sparklines**: Real-time CPU load, temperature, fan RPM, and RAM usage.
- **One-Click Boost & Presets**: Countdown boost timer with **Gaming**, **Extreme**, **Low-Latency Network**, and **Power Saver** presets.
- **Local Engine Bridge (`engine_bridge.py`)**: Zero-dependency Python 3 server (`127.0.0.1:8765`) for Windows, Linux, and macOS.
- **Game Auto-Detection**: Detects running games (Minecraft, Roblox, Valorant, CS2, Fortnite) and switches profiles automatically.
- **DNS & Ping Benchmark**: Measures latency to Cloudflare, Google, Quad9, OpenDNS, and AdGuard.
- **Background & Bloat Manager**: Inspect heavy background processes and lower/restore their priority.
- **Safe Backup & Rollback**: Export and import `.json` configuration snapshots.
- **PWA & Custom Themes**: Offline support via Service Worker (`sw.js`), AR/EN bilingual UI, and 4 neon themes.

## 🚀 Quick Start

### 1. Run the Local Engine Bridge (Optional, for live OS telemetry)
```bash
python3 engine_bridge.py
```
The bridge listens on `http://127.0.0.1:8765`.

### 2. Open the Dashboard
Serve the repository locally or open `index.html` in your browser:
```bash
python3 -m http.server 8080
```
Then visit `http://localhost:8080`.

### 3. Build Native Engines (C++17)
- **Linux** (requires `nlohmann-json3-dev` and `libspdlog-dev`):
  ```bash
  make linux
  sudo ./yahya-optimizer --help
  ```
- **Windows** (MinGW-w64):
  ```bash
  make windows
  ```
- **macOS** (Apple Clang):
  ```bash
  make macos
  sudo ./Yahya_Optimizer_Mac --help
  ```

## 📁 Project Structure
- `src/yahya_optimizer_linux.cpp` — Open-source Linux native C++17 optimizer engine
- `src/yahya_optimizer_win.cpp` — Open-source Windows native C++17 optimizer engine
- `src/yahya_optimizer_mac.cpp` — Open-source macOS native C++17 optimizer engine
- `Makefile` & `.github/workflows/build.yml` — Local & CI cross-platform build scripts
- `index.html` — Main responsive dashboard (AR/EN, themes, telemetry, presets, DNS, processes)
- `engine_bridge.py` — Cross-platform Python 3 local HTTP bridge
- `manifest.json` & `sw.js` — PWA offline caching
- `Yahya_Optimizer_Win.zip` / `Yahya_Optimizer_Linux.tar.xz` / `Yahya_Optimizer_Mac.tar.xz` — Prebuilt native packages

## 🤝 Contributing & Bug Reports
Contributions are welcome! Please read [CONTRIBUTING.md](CONTRIBUTING.md) first.

Found a bug? Please report it by sending an email to: **yahia.elshafi0106@gmail.com**

## 📄 License
This project is open-source under the [MIT License](LICENSE).
