# Linux CEF backend integration

On Linux, `lib_webview` selects a backend at runtime in this order:

1. CEF (`libcef.so` loaded via `dlopen` in subprocesses)
2. WebKitGTK (`dlopen`)
3. Unavailable (`Available::Error::NoWebKitGTK`)

## Client patch

Apply `0001-tdesktop-linux-cef-try-exec.patch` to the host application:

```bash
git apply Telegram/lib_webview/patches/0001-tdesktop-linux-cef-try-exec.patch
```

`Webview::Cef::TryExec(argc, argv)` handles `-cefwebviewhelper <socket>` and Chromium `--type=...` subprocesses before Qt initializes, and returns `std::nullopt` for normal launches.

## Build

Pass `CEF_ROOT` (via CMake variable or environment variable) on Linux to enable CEF automatically:

```bash
cmake ... \
  -DCEF_ROOT=/path/to/cef_binary \
  -DCEF_API_VERSION=13300
```

`CEF_API_VERSION` is optional (CEF 133+). When `CEF_ROOT` is not set or CEF is not found, `lib_webview` skips CEF silently and builds with WebKitGTK.

## Runtime files

Place `libcef.so`, `icudtl.dat`, `v8_context_snapshot.bin`, `resources.pak`, `chrome_*.pak`, and `locales/` in one of:

- `$TD_CEF_RUNTIME_DIR`
- `<exe_dir>/cef-webview/`
- `<exe_dir>/../libexec/cef-webview/`
- `/app/libexec/cef-webview/`
- `/usr/lib/cef/`, `/usr/lib64/cef/`, `/opt/cef/`

## Environment variables

- `TD_CEF_RUNTIME_DIR` — CEF runtime directory override.
- `TD_CEF_CACHE_ROOT` — root directory for per-account CEF profiles.
- `TD_WEBVIEW_NO_SANDBOX` — `1` to disable sandbox, `0` to keep it enabled (defaults to `1` under Flatpak).
