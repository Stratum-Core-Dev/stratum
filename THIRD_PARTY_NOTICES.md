# Third-Party Notices & Asset Attribution

**STRATUM** is written clean-room in native C++20 x64 with minimal external dependencies. All core VFS hooks (`StratumVFS_x64.dll`), SHM v2 indexing (`StratumRun.exe`), CAS packing (`StratumPack.exe`), RFC 1950/1951/1952 inflate, Bethesda `BTDX v1` (`.ba2`) and `BSA v105` (`.bsa`) readers/writers, `BSDIFF40`/`OCTODELTA` patchers, and FOMOD XML parsers are original clean-room implementations under **GNU AGPLv3**.

## Build & Runtime Components

### 1. Microsoft Edge WebView2 SDK & `WebView2Loader.dll`
- **Publisher:** Microsoft Corporation
- **Usage:** Embedded desktop UI rendering inside `StratumUI.exe` (`tools/webview2`, redistributed `WebView2Loader.dll`).
- **License:** Microsoft WebView2 SDK Redistributable License (`https://www.nuget.org/packages/Microsoft.Web.WebView2`).

### 2. llvm-mingw / MinGW-w64 / libc++ / winpthreads Runtime
- **Project:** llvm-mingw (`https://github.com/mstorsjo/llvm-mingw`), LLVM libc++, MinGW-w64
- **Usage:** C++20 UCRT x64 toolchain and statically linked standard runtime libraries (`-static-libgcc`, `-static-libstdc++`, `-lwinpthread`).
- **Licenses:** Apache-2.0 with LLVM Exception, ZPL 2.1, MIT / BSD-3-Clause (MinGW-w64 & winpthreads).

### 3. Windows Platform System Libraries
- Standard OS DLLs linked dynamically at runtime (`kernel32.dll`, `ntdll.dll`, `user32.dll`, `gdi32.dll`, `shell32.dll`, `ole32.dll`, `dwmapi.dll`, `ws2_32.dll`, `bcrypt.dll`, `cabinet.dll`, `winhttp.dll`, `dxgi.dll`, `pdh.dll`, `version.dll`).

## Test Fixtures & Assets
- All automated test scripts (`tests/`) generate synthetic temporary text, dummy binary `.ba2`/`.bsa`/`.dds`/`.esp`, and synthetic `.wabbajack` fixtures on the fly at test runtime.
- **No third-party game files, copyrighted mod assets, or proprietary archives are committed to this repository.**
- UI icons, SVG graphics, stylesheets, and locale files under `ui/web/` are original assets created for STRATUM and licensed under GNU AGPLv3.
