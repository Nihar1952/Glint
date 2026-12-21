cmake_minimum_required(VERSION 3.20)
project(Glint LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static MSVC runtime: compiles into one portable Glint.exe for any Windows 11 PC
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(sqlite3_fts5 STATIC
    third_party/sqlite3/sqlite3.c
)
target_include_directories(sqlite3_fts5 PUBLIC third_party/sqlite3)
target_compile_definitions(sqlite3_fts5 PUBLIC
    SQLITE_ENABLE_FTS5
    SQLITE_THREADSAFE=1
)
target_compile_options(sqlite3_fts5 PRIVATE /W0 /utf-8)

add_executable(Glint WIN32
    src/main.cpp
    src/core/GlassRenderer.cpp
    src/core/GlintApp.cpp
    src/modules/ControlsModule.cpp
    src/modules/ClipboardModule.cpp
    src/modules/SearchModule.cpp
)

target_include_directories(Glint PRIVATE src third_party/sqlite3)

target_compile_definitions(Glint PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

target_compile_options(Glint PRIVATE
    /EHsc
    /utf-8
    /permissive-
    /W3
)

target_link_libraries(Glint PRIVATE
    d3d11
    dxgi
    d2d1
    dwrite
    dxguid
    dwmapi
    coremessaging
    windowsapp
    user32
    gdi32
    shell32
    mmdevapi
    ole32
    oleaut32
    dxva2
    winhttp
    wbemuuid
    windowscodecs
    sqlite3_fts5
)