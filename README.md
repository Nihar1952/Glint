# Glint

Glint is a lightweight, event-driven Windows Dynamic Island utility built with C++20, Direct2D, WinRT, and embedded SQLite FTS5.

## Features

- **Controls**: Live SMTC media deck with album-art Oklab tinting, click-to-expand seek bar, multi-session vertical card swapping, volume/brightness sliders with per-app volume mixer, weather, and live connected Bluetooth device name display.
- **Search**: Embedded SQLite FTS5 background file indexer with debounced prefix search, blinking input caret, keyboard navigation, and Reveal-in-Explorer support.
- **Clipboard + Shelf**: Event-driven clipboard history (`AddClipboardFormatListener`) with pinned/staged items and two-way drag-and-drop for text, files, and images.
- **Low Overhead**: Zero idle polling while hidden, 0.5s hover wake delay, and 0.25s auto-hide.

## Option 1: Download & Run (No Setup Required)

1. Go to the **Releases** section on GitHub and download `Glint.zip`.
2. Extract `Glint.zip` anywhere on your PC.
3. Run `Glint.exe`.
   - If Windows SmartScreen displays a warning, click **More info** → **Run anyway**.

### Quick Controls

- **Open**: Hover at the top-center edge of the screen for 0.5s, or press `Alt + Space`.
- **Switch Modules**: Use the mouse scroll wheel or click the `<` / `>` arrows.
- **Auto-Hide**: Hides automatically 0.25s after your cursor leaves the pill.
- **Quit**: Click the top-right power/stop icon (`✕`).
- **Config**: Saved to `%LOCALAPPDATA%\Glint\settings.ini`.

## Option 2: Build from Source

### Prerequisites

- Windows 10/11 (x64)
- Visual Studio or Visual Studio Build Tools with **Desktop development with C++** (MSVC)
- CMake 3.20+
- Ninja

### Build Commands (Developer PowerShell)

```powershell
git clone https://github.com/Nihar1952/Glint.git
cd Glint
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The Release executable is built at `build\Glint.exe` (statically linked against the MSVC runtime for standalone portability).
