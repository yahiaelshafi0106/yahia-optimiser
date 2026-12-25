# Contributing to Yahya Optimizer

Thank you for your interest in contributing to **Yahya Optimizer**!

## How to Contribute

1. **Fork** the repository and create a new branch (`git checkout -b feature/your-feature`).
2. **Test** your changes locally:
   - Run `python3 engine_bridge.py` to test the local bridge API (`http://127.0.0.1:8765/status`).
   - Open `index.html` in a browser (or serve it with `python3 -m http.server 8080`).
3. **Verify** syntax before committing:
   - Python: `python3 -m py_compile engine_bridge.py`
   - JavaScript: validate inline `<script>` in `index.html`
4. **Open a Pull Request** with a clear description of the fix or feature.

## Reporting Bugs

Please open an issue including:
- Your OS (Windows, Linux, or macOS)
- Browser / Python version
- Steps to reproduce the issue
