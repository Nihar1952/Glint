#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>

struct GlintSettings {
    bool animationsEnabled = true;
    float animationSpeed = 1.0f;
    double autoHideSeconds = 0.1;
    std::wstring themeId = L"frosted_glass";
    bool albumTintEnabled = true;
    double weatherLat = 18.6298;
    double weatherLon = 73.7997;
    std::wstring weatherCity = L"Chinchwad, Pune";

    static constexpr float kSpeedPresets[4] = { 0.6f, 1.0f, 1.5f, 2.0f };

    static std::wstring iniPath() {
        wchar_t buf[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        std::wstring dir = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : L".";
        dir += L"\\Glint";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }

    void load() {
        std::wstring path = iniPath();
        animationsEnabled = GetPrivateProfileIntW(L"Animation", L"Enabled", 1, path.c_str()) != 0;
        int speedPct = GetPrivateProfileIntW(L"Animation", L"SpeedPercent", 100, path.c_str());
        animationSpeed = std::clamp(speedPct / 100.0f, 0.5f, 2.5f);
        int hideMs = GetPrivateProfileIntW(L"Behavior", L"AutoHideMs", 100, path.c_str());
        autoHideSeconds = std::clamp(hideMs / 1000.0, 0.05, 10.0);

        wchar_t themeBuf[64]{};
        GetPrivateProfileStringW(L"Appearance", L"Theme", L"frosted_glass", themeBuf, 64, path.c_str());
        themeId = themeBuf;
        albumTintEnabled = GetPrivateProfileIntW(L"Appearance", L"AlbumTint", 1, path.c_str()) != 0;

        wchar_t latBuf[32]{};
        GetPrivateProfileStringW(L"Weather", L"Latitude", L"18.6298", latBuf, 32, path.c_str());
        wchar_t* latEnd = nullptr;
        double parsedLat = std::wcstod(latBuf, &latEnd);
        weatherLat = (latEnd != latBuf && std::isfinite(parsedLat))
            ? std::clamp(parsedLat, -90.0, 90.0)
            : 18.6298;

        wchar_t lonBuf[32]{};
        GetPrivateProfileStringW(L"Weather", L"Longitude", L"73.7997", lonBuf, 32, path.c_str());
        wchar_t* lonEnd = nullptr;
        double parsedLon = std::wcstod(lonBuf, &lonEnd);
        weatherLon = (lonEnd != lonBuf && std::isfinite(parsedLon))
            ? std::clamp(parsedLon, -180.0, 180.0)
            : 73.7997;

        wchar_t cityBuf[128]{};
        GetPrivateProfileStringW(L"Weather", L"City", L"Chinchwad, Pune", cityBuf, 128, path.c_str());
        weatherCity = (cityBuf[0] != L'\0') ? cityBuf : L"Chinchwad, Pune";
    }

    void save() const {
        std::wstring path = iniPath();
        WritePrivateProfileStringW(L"Animation", L"Enabled", animationsEnabled ? L"1" : L"0", path.c_str());
        int speedPct = static_cast<int>(std::round(animationSpeed * 100.0f));
        WritePrivateProfileStringW(L"Animation", L"SpeedPercent", std::to_wstring(speedPct).c_str(), path.c_str());
        int hideMs = static_cast<int>(std::round(autoHideSeconds * 1000.0));
        WritePrivateProfileStringW(L"Behavior", L"AutoHideMs", std::to_wstring(hideMs).c_str(), path.c_str());
        WritePrivateProfileStringW(L"Appearance", L"Theme", themeId.c_str(), path.c_str());
        WritePrivateProfileStringW(L"Appearance", L"AlbumTint", albumTintEnabled ? L"1" : L"0", path.c_str());

        wchar_t latBuf[32]{};
        std::swprintf(latBuf, 32, L"%.4f", weatherLat);
        WritePrivateProfileStringW(L"Weather", L"Latitude", latBuf, path.c_str());

        wchar_t lonBuf[32]{};
        std::swprintf(lonBuf, 32, L"%.4f", weatherLon);
        WritePrivateProfileStringW(L"Weather", L"Longitude", lonBuf, path.c_str());

        WritePrivateProfileStringW(L"Weather", L"City", weatherCity.c_str(), path.c_str());
    }
};