#include "ControlsModule.h"
#include "BluetoothDeviceQuery.h"
#include "TintExtractor.h"

#include <audiopolicy.h>
#include <endpointvolume.h>
#include <highlevelmonitorconfigurationapi.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <oleauto.h>
#include <physicalmonitorenumerationapi.h>
#include <wbemidl.h>
#include <winhttp.h>

#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <unordered_map>

namespace {

bool ptInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

bool colorsDiffer(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b) {
    return std::fabs(a.r - b.r) > 0.01f ||
           std::fabs(a.g - b.g) > 0.01f ||
           std::fabs(a.b - b.b) > 0.01f;
}

std::wstring toLowerStr(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

std::wstring prettifyAppName(std::wstring raw) {
    if (raw.empty()) return L"";
    size_t slash = raw.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        raw = raw.substr(slash + 1);
    }
    size_t bang = raw.find(L'!');
    if (bang != std::wstring::npos && bang + 1 < raw.size()) {
        std::wstring tail = raw.substr(bang + 1);
        if (_wcsicmp(tail.c_str(), L"App") != 0 && _wcsicmp(tail.c_str(), L"Application") != 0) {
            raw = tail;
        } else {
            raw = raw.substr(0, bang);
        }
    }
    size_t us = raw.find(L'_');
    if (us != std::wstring::npos && raw.find(L'.') != std::wstring::npos) {
        std::wstring prefix = raw.substr(0, us);
        size_t dot = prefix.find_last_of(L'.');
        if (dot != std::wstring::npos && dot + 1 < prefix.size()) {
            raw = prefix.substr(dot + 1);
        } else {
            raw = prefix;
        }
    }
    if (raw.size() > 4) {
        std::wstring ext = toLowerStr(raw.substr(raw.size() - 4));
        if (ext == L".exe") {
            raw.resize(raw.size() - 4);
        }
    }

    std::wstring low = toLowerStr(raw);
    if (low.find(L"spotify") != std::wstring::npos) return L"Spotify";
    if (low.find(L"chrome") != std::wstring::npos) return L"Chrome";
    if (low.find(L"msedge") != std::wstring::npos || low == L"edge") return L"Edge";
    if (low.find(L"firefox") != std::wstring::npos) return L"Firefox";
    if (low.find(L"brave") != std::wstring::npos) return L"Brave";
    if (low.find(L"opera") != std::wstring::npos) return L"Opera";
    if (low.find(L"vlc") != std::wstring::npos) return L"VLC";
    if (low.find(L"zunemusic") != std::wstring::npos || low == L"microsoft.media.player") return L"Media Player";
    if (low.find(L"applemusic") != std::wstring::npos) return L"Apple Music";
    if (low.find(L"discord") != std::wstring::npos) return L"Discord";
    if (low.find(L"foobar") != std::wstring::npos) return L"foobar2000";

    if (!raw.empty()) {
        raw[0] = static_cast<wchar_t>(std::towupper(raw[0]));
    }
    return raw;
}

std::wstring resolveProcessNameFromPid(DWORD pid) {
    if (pid == 0) return L"";
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return L"";
    wchar_t pathBuf[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &len) && len > 0) {
        out = prettifyAppName(std::wstring(pathBuf, len));
    }
    CloseHandle(hProc);
    return out;
}

std::wstring shortWeatherDesc(int code) {
    if (code == 0) return L"Clear";
    if (code <= 3) return L"Cloudy";
    if (code == 45 || code == 48) return L"Fog";
    if (code >= 51 && code <= 67) return L"Rain";
    if (code >= 71 && code <= 77) return L"Snow";
    if (code >= 80 && code <= 82) return L"Showers";
    if (code >= 95) return L"Storm";
    return L"Mild";
}

std::wstring formatTimestamp(double seconds) {
    if (seconds < 0.0 || !std::isfinite(seconds)) seconds = 0.0;
    long long total = static_cast<long long>(std::floor(seconds));
    long long hrs = total / 3600;
    long long mins = (total % 3600) / 60;
    long long secs = total % 60;
    wchar_t buf[32]{};
    if (hrs > 0) {
        std::swprintf(buf, 32, L"%lld:%02lld:%02lld", hrs, mins, secs);
    } else {
        std::swprintf(buf, 32, L"%lld:%02lld", mins, secs);
    }
    return buf;
}

bool parseJsonNumberAfterKey(const std::string& json, const char* key, double& outVal, size_t startPos = 0) {
    size_t pos = json.find(key, startPos);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + std::strlen(key));
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size()) return false;
    char* endPtr = nullptr;
    double val = std::strtod(json.c_str() + pos, &endPtr);
    if (endPtr == json.c_str() + pos) return false;
    outVal = val;
    return true;
}

struct EnumMonitorCtx {
    int targetBrightness = -1;
    bool readOnly = true;
    int readBrightness = -1;
    bool anyHandled = false;
};

BOOL CALLBACK monitorBrightnessEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM data) {
    auto* ctx = reinterpret_cast<EnumMonitorCtx*>(data);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hMon, &count) || count == 0) {
        return TRUE;
    }
    std::vector<PHYSICAL_MONITOR> mons(count);
    if (!GetPhysicalMonitorsFromHMONITOR(hMon, count, mons.data())) {
        return TRUE;
    }
    for (DWORD i = 0; i < count; ++i) {
        if (ctx->readOnly) {
            DWORD minB = 0, curB = 0, maxB = 100;
            if (GetMonitorBrightness(mons[i].hPhysicalMonitor, &minB, &curB, &maxB) && maxB > minB) {
                ctx->readBrightness = static_cast<int>(
                    std::round(100.0 * (curB - minB) / static_cast<double>(maxB - minB))
                );
                ctx->anyHandled = true;
                break;
            }
        } else {
            DWORD minB = 0, curB = 0, maxB = 100;
            if (GetMonitorBrightness(mons[i].hPhysicalMonitor, &minB, &curB, &maxB) && maxB > minB) {
                DWORD newB = minB + static_cast<DWORD>(
                    std::round((std::clamp(ctx->targetBrightness, 0, 100) / 100.0) * (maxB - minB))
                );
                if (SetMonitorBrightness(mons[i].hPhysicalMonitor, newB)) {
                    ctx->anyHandled = true;
                }
            }
        }
    }
    DestroyPhysicalMonitors(count, mons.data());
    return TRUE;
}

bool queryWmiBrightness(int& outPercent) {
    winrt::com_ptr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(locator.put())))) {
        return false;
    }
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    winrt::com_ptr<IWbemServices> svc;
    HRESULT hr = locator->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, svc.put());
    SysFreeString(ns);
    if (FAILED(hr) || !svc) return false;

    CoSetProxyBlanket(svc.get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness");
    winrt::com_ptr<IEnumWbemClassObject> enumerator;
    hr = svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, enumerator.put());
    SysFreeString(lang);
    SysFreeString(query);
    if (FAILED(hr) || !enumerator) return false;

    winrt::com_ptr<IWbemClassObject> obj;
    ULONG returned = 0;
    if (SUCCEEDED(enumerator->Next(1500, 1, obj.put(), &returned)) && returned == 1 && obj) {
        VARIANT vt;
        VariantInit(&vt);
        if (SUCCEEDED(obj->Get(L"CurrentBrightness", 0, &vt, nullptr, nullptr))) {
            if (vt.vt == VT_UI1) {
                outPercent = static_cast<int>(vt.bVal);
                VariantClear(&vt);
                return true;
            }
            if (vt.vt == VT_I4 || vt.vt == VT_UI4) {
                outPercent = static_cast<int>(vt.lVal);
                VariantClear(&vt);
                return true;
            }
        }
        VariantClear(&vt);
    }
    return false;
}

bool setWmiBrightness(int percent) {
    winrt::com_ptr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(locator.put())))) {
        return false;
    }
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    winrt::com_ptr<IWbemServices> svc;
    HRESULT hr = locator->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, svc.put());
    SysFreeString(ns);
    if (FAILED(hr) || !svc) return false;

    CoSetProxyBlanket(svc.get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

    BSTR className = SysAllocString(L"WmiMonitorBrightnessMethods");
    winrt::com_ptr<IWbemClassObject> cls;
    hr = svc->GetObject(className, 0, nullptr, cls.put(), nullptr);
    if (FAILED(hr) || !cls) {
        SysFreeString(className);
        return false;
    }

    BSTR methodName = SysAllocString(L"WmiSetBrightness");
    winrt::com_ptr<IWbemClassObject> inParamsDef;
    hr = cls->GetMethod(methodName, 0, inParamsDef.put(), nullptr);
    if (FAILED(hr) || !inParamsDef) {
        SysFreeString(methodName);
        SysFreeString(className);
        return false;
    }

    winrt::com_ptr<IWbemClassObject> inParams;
    hr = inParamsDef->SpawnInstance(0, inParams.put());
    if (FAILED(hr) || !inParams) {
        SysFreeString(methodName);
        SysFreeString(className);
        return false;
    }

    VARIANT vtTimeout;
    VariantInit(&vtTimeout);
    vtTimeout.vt = VT_I4;
    vtTimeout.lVal = 0;
    inParams->Put(L"Timeout", 0, &vtTimeout, 0);
    VariantClear(&vtTimeout);

    VARIANT vtBright;
    VariantInit(&vtBright);
    vtBright.vt = VT_UI1;
    vtBright.bVal = static_cast<BYTE>(std::clamp(percent, 0, 100));
    inParams->Put(L"Brightness", 0, &vtBright, 0);
    VariantClear(&vtBright);

    winrt::com_ptr<IEnumWbemClassObject> instances;
    hr = svc->CreateInstanceEnum(className, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, instances.put());
    SysFreeString(className);

    bool anyOk = false;
    if (SUCCEEDED(hr) && instances) {
        winrt::com_ptr<IWbemClassObject> inst;
        ULONG ret = 0;
        while (SUCCEEDED(instances->Next(1500, 1, inst.put(), &ret)) && ret == 1 && inst) {
            VARIANT vtPath;
            VariantInit(&vtPath);
            if (SUCCEEDED(inst->Get(L"__PATH", 0, &vtPath, nullptr, nullptr)) && vtPath.vt == VT_BSTR && vtPath.bstrVal) {
                if (SUCCEEDED(svc->ExecMethod(vtPath.bstrVal, methodName, 0, nullptr, inParams.get(), nullptr, nullptr))) {
                    anyOk = true;
                }
            }
            VariantClear(&vtPath);
            inst = nullptr;
        }
    }
    SysFreeString(methodName);
    return anyOk;
}

winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession findSessionByAppId(
    winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager const& mgr,
    const std::wstring& appId
) {
    if (!mgr) return nullptr;
    if (!appId.empty()) {
        try {
            auto sessions = mgr.GetSessions();
            for (auto const& s : sessions) {
                if (s && std::wstring(s.SourceAppUserModelId().c_str()) == appId) {
                    return s;
                }
            }
        } catch (...) {}
    }
    return mgr.GetCurrentSession();
}

} // namespace

ControlsModule::ControlsModule() {
    m_swapSpring.stiffness = 320.0f;
    m_swapSpring.damping = 28.0f;
    m_swapSpring.settleEps = 0.004f;
    m_swapSpring.snap(1.0f);
    startWorker();
}

ControlsModule::~ControlsModule() {
    stopWorker();
}

D2D1_SIZE_F ControlsModule::preferredSize() const {
    float h = 168.0f;
    if (m_mediaExpanded) {
        h += 56.0f;
    }
    if (m_volumeExpanded) {
        int rows = std::clamp(m_audioAppCount.load(), 1, kMaxVisibleAudioApps);
        h += static_cast<float>(rows) * 34.0f + 12.0f;
    }
    return D2D1::SizeF(560.0f, h);
}

D2D1_COLOR_F ControlsModule::accentTint() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_albumTintEnabled && !m_state.sessions.empty()) {
        int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
        const auto& s = m_state.sessions[idx];
        if (s.isPlaying && s.hasAlbumTint) {
            return s.albumTint;
        }
    }
    return kDefaultTint;
}

void ControlsModule::setNotifyHwnd(HWND hwnd, UINT msgId) {
    m_notifyHwnd = hwnd;
    m_notifyMsg = msgId;
}

void ControlsModule::setMediaTintCallback(MediaTintCallback cb) {
    m_mediaTintCb = std::move(cb);
}

void ControlsModule::setAlbumTintEnabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_albumTintEnabled = enabled;
        m_dirtyMediaTint = true;
    }
    postUiUpdate();
}

void ControlsModule::setWeatherLocation(double lat, double lon, const std::wstring& city) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.weatherLat = lat;
        m_state.weatherLon = lon;
        m_state.weatherCity = city.empty() ? L"Chinchwad, Pune" : city;
        m_state.weatherLoaded = false;
    }
    m_lastWeatherFetch = std::chrono::steady_clock::time_point{};
    if (m_awake) {
        queueRefresh(true, false);
    }
}

bool ControlsModule::processPendingUpdates() {
    bool fireMediaCb = false;
    bool playing = false;
    D2D1_COLOR_F tint = kDefaultTint;
    bool uiDirty = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        uiDirty = m_dirtyUi || m_dirtyMediaTint;
        m_dirtyUi = false;
        m_dirtyMediaTint = false;

        if (!m_state.sessions.empty()) {
            int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
            const auto& s = m_state.sessions[idx];
            playing = s.isPlaying;
            tint = (m_albumTintEnabled && s.isPlaying && s.hasAlbumTint) ? s.albumTint : kDefaultTint;
        } else {
            playing = false;
            tint = kDefaultTint;
        }

        if (playing != m_lastNotifiedPlaying || colorsDiffer(tint, m_lastNotifiedTint)) {
            m_lastNotifiedPlaying = playing;
            m_lastNotifiedTint = tint;
            fireMediaCb = true;
        }
    }

    if (fireMediaCb && m_mediaTintCb) {
        m_mediaTintCb(playing, tint);
    }
    return uiDirty;
}

void ControlsModule::postUiUpdate() {
    if (m_notifyHwnd && m_notifyMsg != 0) {
        PostMessageW(m_notifyHwnd, m_notifyMsg, 0, 0);
    }
}

void ControlsModule::startWorker() {
    m_stopWorker = false;
    m_worker = std::thread([this]() { workerLoop(); });
}

void ControlsModule::stopWorker() {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_stopWorker = true;
    }
    m_taskCv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void ControlsModule::queueRefresh(bool refreshWeather, bool refreshAudioApps) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskWakeRefresh = true;
        if (refreshWeather) {
            m_taskWeatherRefresh = true;
        }
        if (refreshAudioApps) {
            m_taskAudioAppsRefresh = true;
        }
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueAudioAppsRefresh() {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskAudioAppsRefresh = true;
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueMediaAction(MediaAction action, const std::wstring& sourceAppId) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskMediaAction = true;
        m_pendingMediaAction = action;
        m_pendingMediaAppId = sourceAppId;
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueSeek(double targetRelSec, const std::wstring& sourceAppId) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskSeek = true;
        m_pendingSeekSec = std::max(0.0, targetRelSec);
        m_pendingSeekAppId = sourceAppId;
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueAppVolumeWrite(const std::wstring& appKey, float scalar, bool toggleMute) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskAppVolumeWrite = true;
        m_pendingAppKey = appKey;
        m_pendingAppVolume = std::clamp(scalar, 0.0f, 1.0f);
        m_pendingAppMuteToggle = toggleMute;
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueBrightnessWrite(int percent) {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskBrightnessWrite = true;
        m_pendingBrightness = std::clamp(percent, 0, 100);
    }
    m_taskCv.notify_one();
}

void ControlsModule::queueBluetoothToggle() {
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskBtToggle = true;
    }
    m_taskCv.notify_one();
}

void ControlsModule::onTick() {
    // Live timeline is computed in render() from steady_clock.
}

void ControlsModule::stepAnimation(float simDt) {
    if (!m_hasOutgoing && m_swapSpring.settled()) return;
    if (simDt <= 0.0f) {
        m_swapSpring.snap(1.0f);
        m_hasOutgoing = false;
        m_outgoingArtBitmap = nullptr;
        return;
    }
    m_swapSpring.step(simDt);
    if (m_swapSpring.settled()) {
        m_hasOutgoing = false;
        m_outgoingArtBitmap = nullptr;
    }
}

bool ControlsModule::isAnimating() const {
    return m_hasOutgoing || !m_swapSpring.settled();
}

void ControlsModule::onWake() {
    m_awake = true;
    auto now = std::chrono::steady_clock::now();
    bool needWeather = (m_lastWeatherFetch.time_since_epoch().count() == 0) ||
                       (std::chrono::duration<double>(now - m_lastWeatherFetch).count() > 900.0);
    if (needWeather) {
        m_lastWeatherFetch = now;
    }
    // Refresh audio sessions on wake (zero background polling while closed)
    queueRefresh(needWeather, true);
}

void ControlsModule::onSleep() {
    m_awake = false;
    m_dragTarget = DragTarget::None;
    m_dragAppRow = -1;
    m_dragAppKey.clear();
    m_swapSpring.snap(1.0f);
    m_hasOutgoing = false;
    m_outgoingArtBitmap = nullptr;
}

void ControlsModule::workerLoop() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    while (true) {
        bool doRefresh = false;
        bool doWeather = false;
        bool doAudioApps = false;
        bool doBtToggle = false;
        bool doBrightWrite = false;
        int targetBright = 80;
        bool doVolWrite = false;
        float targetVol = 0.5f;
        bool toggleMute = false;
        bool doAppVolWrite = false;
        std::wstring targetAppKey;
        float targetAppVol = 1.0f;
        bool toggleAppMute = false;
        bool doMedia = false;
        MediaAction mediaAct = MediaAction::PlayPause;
        std::wstring mediaAppId;
        bool doSeek = false;
        double targetSeekRelSec = 0.0;
        std::wstring seekAppId;

        {
            std::unique_lock<std::mutex> lock(m_taskMutex);
            auto hasWork = [&]() {
                return m_stopWorker || m_taskWakeRefresh || m_taskWeatherRefresh ||
                       m_taskAudioAppsRefresh || m_taskBtToggle || m_taskBrightnessWrite ||
                       m_taskVolumeWrite || m_taskAppVolumeWrite || m_taskMediaAction || m_taskSeek;
            };
            if (m_awake) {
                m_taskCv.wait_for(lock, std::chrono::milliseconds(1400), hasWork);
            } else {
                m_taskCv.wait(lock, hasWork);
            }

            if (m_stopWorker) break;

            doRefresh = m_taskWakeRefresh;           m_taskWakeRefresh = false;
            doWeather = m_taskWeatherRefresh;        m_taskWeatherRefresh = false;
            doAudioApps = m_taskAudioAppsRefresh;    m_taskAudioAppsRefresh = false;
            doBtToggle = m_taskBtToggle;             m_taskBtToggle = false;
            doBrightWrite = m_taskBrightnessWrite;   m_taskBrightnessWrite = false;
            targetBright = m_pendingBrightness;
            doVolWrite = m_taskVolumeWrite;          m_taskVolumeWrite = false;
            targetVol = m_pendingVolume;
            toggleMute = m_pendingMuteToggle;        m_pendingMuteToggle = false;
            doAppVolWrite = m_taskAppVolumeWrite;    m_taskAppVolumeWrite = false;
            targetAppKey = std::move(m_pendingAppKey);
            targetAppVol = m_pendingAppVolume;
            toggleAppMute = m_pendingAppMuteToggle;  m_pendingAppMuteToggle = false;
            doMedia = m_taskMediaAction;             m_taskMediaAction = false;
            mediaAct = m_pendingMediaAction;
            mediaAppId = std::move(m_pendingMediaAppId);
            doSeek = m_taskSeek;                     m_taskSeek = false;
            targetSeekRelSec = m_pendingSeekSec;
            seekAppId = std::move(m_pendingSeekAppId);
        }

        if (doMedia) {
            try {
                auto mgr = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                if (auto session = findSessionByAppId(mgr, mediaAppId)) {
                    if (mediaAct == MediaAction::Prev) session.TrySkipPreviousAsync().get();
                    else if (mediaAct == MediaAction::Next) session.TrySkipNextAsync().get();
                    else session.TryTogglePlayPauseAsync().get();
                }
            } catch (...) {}
            doRefresh = true;
        }

        if (doSeek) {
            try {
                auto mgr = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                if (auto session = findSessionByAppId(mgr, seekAppId)) {
                    double startSec = 0.0;
                    double durSec = 0.0;
                    {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        for (const auto& s : m_state.sessions) {
                            if (s.sourceAppId == seekAppId) {
                                startSec = s.timelineStartSec;
                                durSec = s.timelineDurationSec;
                                break;
                            }
                        }
                    }
                    double clampedRel = (durSec > 0.0) ? std::clamp(targetSeekRelSec, 0.0, durSec) : std::max(0.0, targetSeekRelSec);
                    winrt::Windows::Foundation::TimeSpan targetTs{
                        static_cast<int64_t>(std::llround((startSec + clampedRel) * 10000000.0))
                    };
                    session.TryChangePlaybackPositionAsync(targetTs.count()).get();
                }
            } catch (...) {}
        }

        if (doVolWrite) {
            setAudioVolumeOnWorker(targetVol, toggleMute);
        }
        if (doAppVolWrite) {
            setAppAudioVolumeOnWorker(targetAppKey, targetAppVol, toggleAppMute);
        }
        if (doAudioApps) {
            pollAudioSessionsOnWorker();
        }
        if (doBrightWrite) {
            writeBrightnessOnWorker(targetBright);
        }
        if (doBtToggle) {
            toggleBluetoothOnWorker();
        }
        if (doWeather) {
            fetchWeatherOnWorker();
        }

        if (doRefresh || m_awake) {
            pollMediaOnWorker();
            pollAudioOnWorker();
            if (!doBrightWrite) {
                pollBrightnessOnWorker();
            }
            if (!doBtToggle) {
                pollBluetoothOnWorker();
            }
        }
    }

    winrt::uninit_apartment();
}

void ControlsModule::pollMediaOnWorker() {
    std::vector<MediaSessionInfo> newSessions;
    std::wstring osCurrentAppId;
    auto nowSteady = std::chrono::steady_clock::now();

    std::vector<MediaSessionInfo> prevSessions;
    std::wstring prevSelectedId;
    std::chrono::steady_clock::time_point seekHoldUntil;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        prevSessions = m_state.sessions;
        prevSelectedId = m_state.selectedSourceAppId;
        seekHoldUntil = m_seekHoldUntil;
    }

    try {
        auto mgr = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        if (mgr) {
            if (auto cur = mgr.GetCurrentSession()) {
                osCurrentAppId = cur.SourceAppUserModelId().c_str();
            }
            auto sessions = mgr.GetSessions();
            for (auto const& session : sessions) {
                if (!session) continue;
                MediaSessionInfo info;
                info.sourceAppId = session.SourceAppUserModelId().c_str();
                info.appLabel = prettifyAppName(info.sourceAppId);
                if (info.appLabel.empty()) info.appLabel = L"Media";

                auto pb = session.GetPlaybackInfo();
                if (pb) {
                    info.isPlaying = (pb.PlaybackStatus() ==
                        winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);
                }

                if (auto tl = session.GetTimelineProperties()) {
                    double s = tl.StartTime().count() / 10000000.0;
                    double e = tl.EndTime().count() / 10000000.0;
                    double p = tl.Position().count() / 10000000.0;
                    if (e > s) {
                        info.hasTimeline = true;
                        info.timelineStartSec = s;
                        info.timelineDurationSec = e - s;
                        double relPos = std::clamp(p - s, 0.0, info.timelineDurationSec);
                        double ageSec = 0.0;
                        if (info.isPlaying && tl.LastUpdatedTime().time_since_epoch().count() > 0) {
                            double rawAge = (winrt::clock::now() - tl.LastUpdatedTime()).count() / 10000000.0;
                            if (rawAge > 0.0 && rawAge < 86400.0) {
                                ageSec = rawAge;
                            }
                        }
                        info.timelineBasePosSec = std::clamp(relPos + ageSec, 0.0, info.timelineDurationSec);
                        info.timelineAnchor = nowSteady;
                    }
                }

                const MediaSessionInfo* prevMatch = nullptr;
                for (const auto& ps : prevSessions) {
                    if (ps.sourceAppId == info.sourceAppId) {
                        prevMatch = &ps;
                        break;
                    }
                }

                if (prevMatch && info.sourceAppId == prevSelectedId && nowSteady < seekHoldUntil) {
                    info.hasTimeline = prevMatch->hasTimeline;
                    info.timelineStartSec = prevMatch->timelineStartSec;
                    info.timelineDurationSec = prevMatch->timelineDurationSec;
                    info.timelineBasePosSec = prevMatch->timelineBasePosSec;
                    info.timelineAnchor = prevMatch->timelineAnchor;
                }

                auto props = session.TryGetMediaPropertiesAsync().get();
                if (props) {
                    info.title = props.Title().c_str();
                    info.artist = props.Artist().c_str();

                    bool sameTrack = prevMatch &&
                                     prevMatch->title == info.title &&
                                     prevMatch->artist == info.artist &&
                                     !prevMatch->artBgra.empty();
                    if (sameTrack) {
                        info.artBgra = prevMatch->artBgra;
                        info.artW = prevMatch->artW;
                        info.artH = prevMatch->artH;
                        info.artGeneration = prevMatch->artGeneration;
                        info.albumTint = prevMatch->albumTint;
                        info.hasAlbumTint = prevMatch->hasAlbumTint;
                    } else if (auto thumb = props.Thumbnail()) {
                        auto stream = thumb.OpenReadAsync().get();
                        if (stream) {
                            auto decoder = winrt::Windows::Graphics::Imaging::BitmapDecoder::CreateAsync(stream).get();
                            if (decoder) {
                                auto pxData = decoder.GetPixelDataAsync(
                                    winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
                                    winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied,
                                    winrt::Windows::Graphics::Imaging::BitmapTransform(),
                                    winrt::Windows::Graphics::Imaging::ExifOrientationMode::RespectExifOrientation,
                                    winrt::Windows::Graphics::Imaging::ColorManagementMode::DoNotColorManage
                                ).get();
                                if (pxData) {
                                    auto bytes = pxData.DetachPixelData();
                                    uint32_t w = decoder.PixelWidth();
                                    uint32_t h = decoder.PixelHeight();
                                    if (w > 0 && h > 0 && bytes.size() >= static_cast<size_t>(w) * h * 4) {
                                        info.artBgra.assign(bytes.begin(), bytes.end());
                                        info.artW = w;
                                        info.artH = h;
                                        info.albumTint = TintExtractor::extractDominantTint(
                                            info.artBgra.data(), w, h, kDefaultTint);
                                        info.hasAlbumTint = true;
                                        info.artGeneration = prevMatch ? (prevMatch->artGeneration + 1) : 1;
                                    }
                                }
                            }
                        }
                    }
                }

                newSessions.push_back(std::move(info));
            }
        }
    } catch (...) {}

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        int nextIdx = 0;
        if (!newSessions.empty()) {
            if (!m_state.initialSessionPicked || m_state.selectedSourceAppId.empty()) {
                int osIdx = -1;
                for (int i = 0; i < static_cast<int>(newSessions.size()); ++i) {
                    if (newSessions[i].sourceAppId == osCurrentAppId) {
                        osIdx = i;
                        break;
                    }
                }
                nextIdx = (osIdx >= 0) ? osIdx : 0;
                m_state.initialSessionPicked = true;
            } else {
                int found = -1;
                for (int i = 0; i < static_cast<int>(newSessions.size()); ++i) {
                    if (newSessions[i].sourceAppId == m_state.selectedSourceAppId) {
                        found = i;
                        break;
                    }
                }
                if (found >= 0) {
                    nextIdx = found;
                } else {
                    nextIdx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(newSessions.size()) - 1);
                }
            }
            m_state.selectedSourceAppId = newSessions[nextIdx].sourceAppId;
        } else {
            m_state.selectedSourceAppId.clear();
            m_state.initialSessionPicked = false;
            nextIdx = 0;
        }

        bool countChanged = (newSessions.size() != m_state.sessions.size()) || (nextIdx != m_state.selectedSessionIdx);
        bool activeChanged = false;
        bool tintOrPlayChanged = false;

        if (!newSessions.empty()) {
            const auto& ns = newSessions[nextIdx];
            if (m_state.sessions.empty()) {
                activeChanged = true;
                tintOrPlayChanged = true;
            } else {
                int oldIdx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
                const auto& os = m_state.sessions[oldIdx];
                if (ns.sourceAppId != os.sourceAppId ||
                    ns.title != os.title ||
                    ns.artist != os.artist ||
                    ns.artGeneration != os.artGeneration ||
                    ns.hasTimeline != os.hasTimeline ||
                    std::fabs(ns.timelineDurationSec - os.timelineDurationSec) > 0.25 ||
                    (m_mediaExpanded && std::fabs(ns.timelineBasePosSec - os.timelineBasePosSec) > 0.8)) {
                    activeChanged = true;
                }
                if (ns.isPlaying != os.isPlaying ||
                    ns.hasAlbumTint != os.hasAlbumTint ||
                    colorsDiffer(ns.albumTint, os.albumTint)) {
                    tintOrPlayChanged = true;
                }
            }
        } else if (!m_state.sessions.empty()) {
            activeChanged = true;
            tintOrPlayChanged = true;
        }

        m_state.sessions = std::move(newSessions);
        m_state.selectedSessionIdx = nextIdx;
        m_mediaSessionCount.store(static_cast<int>(m_state.sessions.size()));

        if (tintOrPlayChanged) {
            m_dirtyMediaTint = true;
            notify = true;
        }
        if (countChanged || activeChanged) {
            m_dirtyUi = true;
            notify = true;
        }
    }

    if (notify) {
        postUiUpdate();
    }
}

void ControlsModule::pollAudioOnWorker() {
    float vol = 0.0f;
    bool muted = false;
    bool avail = false;

    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(enumerator.put())))) {
        winrt::com_ptr<IMMDevice> device;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) && device) {
            winrt::com_ptr<IAudioEndpointVolume> ep;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(ep.put()))) && ep) {
                BOOL m = FALSE;
                if (SUCCEEDED(ep->GetMasterVolumeLevelScalar(&vol)) && SUCCEEDED(ep->GetMute(&m))) {
                    muted = (m != FALSE);
                    avail = true;
                }
            }
        }
    }

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (avail != m_state.volumeAvailable || muted != m_state.muted || std::fabs(vol - m_state.volume) > 0.01f) {
            m_state.volumeAvailable = avail;
            m_state.volume = std::clamp(vol, 0.0f, 1.0f);
            m_state.muted = muted;
            m_dirtyUi = true;
            notify = true;
        }
    }
    if (notify) postUiUpdate();
}

void ControlsModule::pollAudioSessionsOnWorker() {
    std::vector<AudioAppInfo> merged;
    const DWORD selfPid = GetCurrentProcessId();

    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(enumerator.put())))) {
        winrt::com_ptr<IMMDevice> device;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) && device) {
            winrt::com_ptr<IAudioSessionManager2> mgr;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.put()))) && mgr) {
                winrt::com_ptr<IAudioSessionEnumerator> sessionEnum;
                if (SUCCEEDED(mgr->GetSessionEnumerator(sessionEnum.put())) && sessionEnum) {
                    int count = 0;
                    sessionEnum->GetCount(&count);
                    std::unordered_map<std::wstring, size_t> indexByKey;

                    for (int i = 0; i < count; ++i) {
                        winrt::com_ptr<IAudioSessionControl> ctrl;
                        if (FAILED(sessionEnum->GetSession(i, ctrl.put())) || !ctrl) continue;

                        AudioSessionState state = AudioSessionStateInactive;
                        if (FAILED(ctrl->GetState(&state)) || state == AudioSessionStateExpired) {
                            continue;
                        }

                        winrt::com_ptr<IAudioSessionControl2> ctrl2;
                        if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(ctrl2.put()))) || !ctrl2) continue;

                        DWORD pid = 0;
                        ctrl2->GetProcessId(&pid);
                        if (pid == selfPid) continue;

                        bool isSysSounds = (ctrl2->IsSystemSoundsSession() == S_OK);

                        std::wstring friendly;
                        LPWSTR rawDisp = nullptr;
                        if (SUCCEEDED(ctrl->GetDisplayName(&rawDisp)) && rawDisp) {
                            if (rawDisp[0] != L'\0' && rawDisp[0] != L'@') {
                                friendly = rawDisp;
                            }
                            CoTaskMemFree(rawDisp);
                        }

                        if (friendly.empty() && pid != 0 && !isSysSounds) {
                            friendly = resolveProcessNameFromPid(pid);
                        }

                        if (friendly.empty()) continue;

                        winrt::com_ptr<ISimpleAudioVolume> simpleVol;
                        if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(simpleVol.put()))) || !simpleVol) continue;

                        float vol = 1.0f;
                        BOOL muted = FALSE;
                        simpleVol->GetMasterVolume(&vol);
                        simpleVol->GetMute(&muted);

                        std::wstring key = toLowerStr(friendly);
                        bool isActive = (state == AudioSessionStateActive);

                        auto it = indexByKey.find(key);
                        if (it == indexByKey.end()) {
                            AudioAppInfo entry;
                            entry.key = key;
                            entry.displayName = friendly;
                            entry.volume = std::clamp(vol, 0.0f, 1.0f);
                            entry.muted = (muted != FALSE);
                            entry.active = isActive;
                            if (pid != 0) entry.pids.push_back(pid);
                            indexByKey[key] = merged.size();
                            merged.push_back(std::move(entry));
                        } else {
                            auto& existing = merged[it->second];
                            if (pid != 0 && std::find(existing.pids.begin(), existing.pids.end(), pid) == existing.pids.end()) {
                                existing.pids.push_back(pid);
                            }
                            if (isActive && !existing.active) {
                                existing.active = true;
                                existing.volume = std::clamp(vol, 0.0f, 1.0f);
                                existing.muted = (muted != FALSE);
                            }
                        }
                    }
                }
            }
        }
    }

    std::sort(merged.begin(), merged.end(), [](const AudioAppInfo& a, const AudioAppInfo& b) {
        if (a.active != b.active) return a.active > b.active;
        return _wcsicmp(a.displayName.c_str(), b.displayName.c_str()) < 0;
    });

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.audioApps = std::move(merged);
        m_audioAppCount.store(static_cast<int>(m_state.audioApps.size()));
        m_dirtyUi = true;
    }
    postUiUpdate();
}

void ControlsModule::setAudioVolumeOnWorker(float scalar, bool toggleMute) {
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(enumerator.put())))) {
        return;
    }
    winrt::com_ptr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) || !device) {
        return;
    }
    winrt::com_ptr<IAudioEndpointVolume> ep;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(ep.put()))) || !ep) {
        return;
    }
    if (toggleMute) {
        BOOL curMute = FALSE;
        if (SUCCEEDED(ep->GetMute(&curMute))) {
            ep->SetMute(!curMute, nullptr);
        }
    } else {
        ep->SetMasterVolumeLevelScalar(std::clamp(scalar, 0.0f, 1.0f), nullptr);
        if (scalar > 0.01f) {
            ep->SetMute(FALSE, nullptr);
        }
    }
    pollAudioOnWorker();
}

void ControlsModule::setAppAudioVolumeOnWorker(const std::wstring& appKey, float scalar, bool toggleMute) {
    if (appKey.empty()) return;
    const DWORD selfPid = GetCurrentProcessId();

    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(enumerator.put())))) {
        return;
    }
    winrt::com_ptr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) || !device) {
        return;
    }
    winrt::com_ptr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.put()))) || !mgr) {
        return;
    }
    winrt::com_ptr<IAudioSessionEnumerator> sessionEnum;
    if (FAILED(mgr->GetSessionEnumerator(sessionEnum.put())) || !sessionEnum) {
        return;
    }

    int count = 0;
    sessionEnum->GetCount(&count);
    bool targetMuteState = false;
    bool muteResolved = false;

    for (int i = 0; i < count; ++i) {
        winrt::com_ptr<IAudioSessionControl> ctrl;
        if (FAILED(sessionEnum->GetSession(i, ctrl.put())) || !ctrl) continue;

        AudioSessionState state = AudioSessionStateInactive;
        if (FAILED(ctrl->GetState(&state)) || state == AudioSessionStateExpired) continue;

        winrt::com_ptr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(ctrl2.put()))) || !ctrl2) continue;

        DWORD pid = 0;
        ctrl2->GetProcessId(&pid);
        if (pid == selfPid) continue;
        bool isSysSounds = (ctrl2->IsSystemSoundsSession() == S_OK);

        std::wstring friendly;
        LPWSTR rawDisp = nullptr;
        if (SUCCEEDED(ctrl->GetDisplayName(&rawDisp)) && rawDisp) {
            if (rawDisp[0] != L'\0' && rawDisp[0] != L'@') {
                friendly = rawDisp;
            }
            CoTaskMemFree(rawDisp);
        }
        if (friendly.empty() && pid != 0 && !isSysSounds) {
            friendly = resolveProcessNameFromPid(pid);
        }
        if (friendly.empty() || toLowerStr(friendly) != appKey) continue;

        winrt::com_ptr<ISimpleAudioVolume> simpleVol;
        if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(simpleVol.put()))) || !simpleVol) continue;

        if (toggleMute) {
            if (!muteResolved) {
                BOOL curMute = FALSE;
                if (SUCCEEDED(simpleVol->GetMute(&curMute))) {
                    targetMuteState = (curMute == FALSE);
                    muteResolved = true;
                }
            }
            if (muteResolved) {
                simpleVol->SetMute(targetMuteState ? TRUE : FALSE, nullptr);
            }
        } else {
            simpleVol->SetMasterVolume(std::clamp(scalar, 0.0f, 1.0f), nullptr);
            if (scalar > 0.01f) {
                simpleVol->SetMute(FALSE, nullptr);
            }
        }
    }

    if (toggleMute && muteResolved) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& a : m_state.audioApps) {
            if (a.key == appKey) {
                a.muted = targetMuteState;
                m_dirtyUi = true;
                break;
            }
        }
        postUiUpdate();
    }
}

void ControlsModule::pollBrightnessOnWorker() {
    int percent = 80;
    bool avail = queryWmiBrightness(percent);
    if (!avail) {
        EnumMonitorCtx ctx{};
        ctx.readOnly = true;
        EnumDisplayMonitors(nullptr, nullptr, monitorBrightnessEnumProc, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.anyHandled && ctx.readBrightness >= 0) {
            percent = ctx.readBrightness;
            avail = true;
        }
    }

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (avail != m_state.brightnessAvailable || (avail && percent != m_state.brightness)) {
            m_state.brightnessAvailable = avail;
            m_state.brightness = std::clamp(percent, 0, 100);
            m_dirtyUi = true;
            notify = true;
        }
    }
    if (notify) postUiUpdate();
}

void ControlsModule::writeBrightnessOnWorker(int percent) {
    bool ok = setWmiBrightness(percent);
    EnumMonitorCtx ctx{};
    ctx.readOnly = false;
    ctx.targetBrightness = percent;
    EnumDisplayMonitors(nullptr, nullptr, monitorBrightnessEnumProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.anyHandled) ok = true;

    if (ok) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.brightnessAvailable = true;
        m_state.brightness = std::clamp(percent, 0, 100);
        m_dirtyUi = true;
    }
    postUiUpdate();
}

void ControlsModule::pollBluetoothOnWorker() {
    bool avail = false;
    bool on = false;
    std::wstring devName;
    try {
        auto radios = winrt::Windows::Devices::Radios::Radio::GetRadiosAsync().get();
        if (radios) {
            for (auto const& r : radios) {
                if (r.Kind() == winrt::Windows::Devices::Radios::RadioKind::Bluetooth) {
                    avail = true;
                    on = (r.State() == winrt::Windows::Devices::Radios::RadioState::On);
                    break;
                }
            }
        }
    } catch (...) {}

    if (avail && on) {
        devName = BluetoothDeviceQuery::queryConnectedDeviceName();
    }

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (avail != m_state.bluetoothAvailable ||
            on != m_state.bluetoothOn ||
            devName != m_state.bluetoothDeviceName ||
            m_state.bluetoothBusy) {
            m_state.bluetoothAvailable = avail;
            m_state.bluetoothOn = on;
            m_state.bluetoothDeviceName = std::move(devName);
            m_state.bluetoothBusy = false;
            m_dirtyUi = true;
            notify = true;
        }
    }
    if (notify) postUiUpdate();
}

void ControlsModule::toggleBluetoothOnWorker() {
    try {
        auto access = winrt::Windows::Devices::Radios::Radio::RequestAccessAsync().get();
        if (access == winrt::Windows::Devices::Radios::RadioAccessStatus::Allowed) {
            auto radios = winrt::Windows::Devices::Radios::Radio::GetRadiosAsync().get();
            if (radios) {
                for (auto const& r : radios) {
                    if (r.Kind() == winrt::Windows::Devices::Radios::RadioKind::Bluetooth) {
                        auto next = (r.State() == winrt::Windows::Devices::Radios::RadioState::On)
                            ? winrt::Windows::Devices::Radios::RadioState::Off
                            : winrt::Windows::Devices::Radios::RadioState::On;
                        r.SetStateAsync(next).get();
                        break;
                    }
                }
            }
        }
    } catch (...) {}
    pollBluetoothOnWorker();
}

void ControlsModule::fetchWeatherOnWorker() {
    double lat = 18.6298;
    double lon = 73.7997;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        lat = m_state.weatherLat;
        lon = m_state.weatherLon;
        m_state.weatherBusy = true;
        m_dirtyUi = true;
    }
    postUiUpdate();

    wchar_t pathBuf[256]{};
    std::swprintf(
        pathBuf, 256,
        L"/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code",
        lat, lon
    );

    std::string body;
    HINTERNET hSession = WinHttpOpen(L"Glint/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (hSession) {
        WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 4000);
        HINTERNET hConnect = WinHttpConnect(hSession, L"api.open-meteo.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (hConnect) {
            HINTERNET hReq = WinHttpOpenRequest(
                hConnect, L"GET", pathBuf, nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE
            );
            if (hReq) {
                if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hReq, nullptr)) {
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                        std::string chunk(avail, '\0');
                        DWORD read = 0;
                        if (WinHttpReadData(hReq, chunk.data(), avail, &read) && read > 0) {
                            body.append(chunk.data(), read);
                        } else {
                            break;
                        }
                    }
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hConnect);
        }
        WinHttpCloseHandle(hSession);
    }

    double tempC = 0.0;
    double wCodeD = -1.0;
    bool ok = false;
    size_t curPos = body.find("\"current\"");
    if (curPos != std::string::npos) {
        if (parseJsonNumberAfterKey(body, "\"temperature_2m\"", tempC, curPos)) {
            parseJsonNumberAfterKey(body, "\"weather_code\"", wCodeD, curPos);
            ok = true;
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.weatherBusy = false;
        if (ok) {
            m_state.weatherLoaded = true;
            m_state.weatherTempC = tempC;
            m_state.weatherCode = static_cast<int>(std::round(wCodeD));
        }
        m_dirtyUi = true;
    }
    postUiUpdate();
}

ControlsModule::Layout ControlsModule::computeLayout(
    const D2D1_RECT_F& c,
    bool hasMultiMedia,
    int audioAppCount
) const {
    Layout l{};
    float w = std::max(100.0f, c.right - c.left);
    float leftW = std::round(w * 0.50f);
    float rightX = c.left + leftW + 10.0f;

    float mediaH = m_mediaExpanded ? 162.0f : 108.0f;
    l.mediaCard = D2D1::RectF(c.left, c.top + 2.0f, c.left + leftW, c.top + 2.0f + mediaH);

    l.artRect = D2D1::RectF(l.mediaCard.left + 10.0f, l.mediaCard.top + 10.0f,
                            l.mediaCard.left + 66.0f, l.mediaCard.top + 66.0f);

    float textLeft = l.artRect.right + 10.0f;
    float textRight = l.mediaCard.right - 10.0f;
    if (hasMultiMedia) {
        l.stackBadgeRect = D2D1::RectF(textRight - 28.0f, l.mediaCard.top + 8.0f,
                                       textRight, l.mediaCard.top + 24.0f);
        l.appBadgeRect = D2D1::RectF(l.stackBadgeRect.left - 58.0f, l.mediaCard.top + 8.0f,
                                     l.stackBadgeRect.left - 4.0f, l.mediaCard.top + 24.0f);
        l.titleRect = D2D1::RectF(textLeft, l.mediaCard.top + 9.0f,
                                  l.appBadgeRect.left - 4.0f, l.mediaCard.top + 29.0f);
    } else {
        l.titleRect = D2D1::RectF(textLeft, l.mediaCard.top + 10.0f,
                                  textRight, l.mediaCard.top + 32.0f);
    }
    l.artistRect = D2D1::RectF(textLeft, l.mediaCard.top + 31.0f,
                               textRight, l.mediaCard.top + 49.0f);

    float btnY1 = l.mediaCard.top + 70.0f;
    float btnY2 = l.mediaCard.top + 96.0f;
    float btnCenterX = (textLeft + textRight) * 0.5f;
    l.prevBtn = D2D1::RectF(btnCenterX - 54.0f, btnY1, btnCenterX - 22.0f, btnY2);
    l.playBtn = D2D1::RectF(btnCenterX - 18.0f, btnY1, btnCenterX + 18.0f, btnY2);
    l.nextBtn = D2D1::RectF(btnCenterX + 22.0f, btnY1, btnCenterX + 54.0f, btnY2);

    l.seekRow = D2D1::RectF(l.mediaCard.left + 10.0f, l.mediaCard.top + 112.0f,
                            l.mediaCard.right - 10.0f, l.mediaCard.top + 148.0f);
    l.seekElapsedRect = D2D1::RectF(l.seekRow.left, l.seekRow.top, l.seekRow.left + 40.0f, l.seekRow.bottom);
    l.seekDurationRect = D2D1::RectF(l.seekRow.right - 40.0f, l.seekRow.top, l.seekRow.right, l.seekRow.bottom);
    float seekMidY = (l.seekRow.top + l.seekRow.bottom) * 0.5f;
    l.seekTrack = D2D1::RectF(l.seekElapsedRect.right + 6.0f, seekMidY - 2.5f,
                              l.seekDurationRect.left - 6.0f, seekMidY + 2.5f);
    l.seekHitRect = D2D1::RectF(l.seekRow.left, l.seekRow.top - 2.0f, l.seekRow.right, l.seekRow.bottom + 4.0f);

    float rowH = 30.0f;
    float yCur = c.top + 2.0f;
    l.volCard = D2D1::RectF(rightX, yCur, c.right, yCur + rowH);
    l.volMuteHit = D2D1::RectF(rightX + 4.0f, yCur + 2.0f, rightX + 34.0f, yCur + rowH - 2.0f);
    l.volChevronBtn = D2D1::RectF(c.right - 24.0f, yCur + 2.0f, c.right - 2.0f, yCur + rowH - 2.0f);
    l.volPctRect = D2D1::RectF(l.volChevronBtn.left - 36.0f, yCur, l.volChevronBtn.left - 2.0f, yCur + rowH);
    l.volTrack = D2D1::RectF(rightX + 38.0f, yCur + 10.0f, l.volPctRect.left - 4.0f, yCur + 20.0f);
    yCur += rowH + 6.0f;

    if (m_volumeExpanded) {
        int visRows = std::clamp(audioAppCount, 1, kMaxVisibleAudioApps);
        float dropH = static_cast<float>(visRows) * 34.0f + 6.0f;
        l.volDropdownCard = D2D1::RectF(rightX, yCur, c.right, yCur + dropH);

        for (int i = 0; i < std::min(audioAppCount, kMaxVisibleAudioApps); ++i) {
            float ry = yCur + 3.0f + static_cast<float>(i) * 34.0f;
            AppRowLayout rl{};
            rl.rowRect = D2D1::RectF(rightX + 4.0f, ry, c.right - 4.0f, ry + 32.0f);
            rl.labelHit = D2D1::RectF(rl.rowRect.left + 4.0f, rl.rowRect.top, rl.rowRect.left + 78.0f, rl.rowRect.bottom);
            rl.pctRect = D2D1::RectF(rl.rowRect.right - 36.0f, rl.rowRect.top, rl.rowRect.right - 4.0f, rl.rowRect.bottom);
            float midY = (rl.rowRect.top + rl.rowRect.bottom) * 0.5f;
            rl.trackRect = D2D1::RectF(rl.labelHit.right + 6.0f, midY - 4.0f, rl.pctRect.left - 4.0f, midY + 4.0f);
            l.appRows.push_back(rl);
        }
        yCur += dropH + 6.0f;
    }

    l.brightCard = D2D1::RectF(rightX, yCur, c.right, yCur + rowH);
    l.brightTrack = D2D1::RectF(rightX + 38.0f, yCur + 10.0f, c.right - 44.0f, yCur + 20.0f);
    yCur += rowH + 8.0f;

    float halfRight = (c.right - rightX - 6.0f) * 0.44f;
    l.btBtn = D2D1::RectF(rightX, yCur, rightX + halfRight, yCur + rowH);
    l.weatherCard = D2D1::RectF(l.btBtn.right + 6.0f, yCur, c.right, yCur + rowH);

    return l;
}

void ControlsModule::ensureTextFormats(IDWriteFactory* dwrite) {
    if (!dwrite) return;
    auto addEllipsis = [&](IDWriteTextFormat* fmt) {
        if (!fmt) return;
        winrt::com_ptr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(fmt, ellipsis.put()))) {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            fmt->SetTrimming(&trim, ellipsis.get());
        }
    };

    if (!m_boldFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 12.5f, L"en-us", m_boldFormat.put());
        if (m_boldFormat) {
            m_boldFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_boldFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_boldFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_boldFormat.get());
        }
    }
    if (!m_subFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 11.0f, L"en-us", m_subFormat.put());
        if (m_subFormat) {
            m_subFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_subFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_subFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_subFormat.get());
        }
    }
    if (!m_smallFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.5f, L"en-us", m_smallFormat.put());
        if (m_smallFormat) {
            m_smallFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            m_smallFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_smallFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    if (!m_timeLeftFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.5f, L"en-us", m_timeLeftFormat.put());
        if (m_timeLeftFormat) {
            m_timeLeftFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_timeLeftFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_timeLeftFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_timeLeftFormat.get());
        }
    }
    if (!m_badgeFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 9.5f, L"en-us", m_badgeFormat.put());
        if (m_badgeFormat) {
            m_badgeFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_badgeFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_badgeFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_badgeFormat.get());
        }
    }
    if (!m_centerFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 11.0f, L"en-us", m_centerFormat.put());
        if (m_centerFormat) {
            m_centerFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_centerFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_centerFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_centerFormat.get());
        }
    }
}

void ControlsModule::drawSingleMediaCard(
    ID2D1DeviceContext* dc,
    const Layout& l,
    const D2D1_RECT_F& contentRect,
    const MediaSessionInfo& session,
    ID2D1Bitmap1* artBitmap,
    float cardOpacity,
    float scale,
    float offsetY,
    bool hasMultiMedia,
    int displayIdx,
    int totalSessions,
    double livePosSec,
    bool isOutgoing
) {
    if (cardOpacity <= 0.01f) return;

    D2D1::Matrix3x2F prevTransform = D2D1::Matrix3x2F::Identity();
    dc->GetTransform(&prevTransform);
    if (std::fabs(scale - 1.0f) > 0.001f || std::fabs(offsetY) > 0.05f) {
        float cx = (l.mediaCard.left + l.mediaCard.right) * 0.5f;
        float cy = (l.mediaCard.top + l.mediaCard.bottom) * 0.5f;
        D2D1::Matrix3x2F xf = D2D1::Matrix3x2F::Scale(scale, scale, D2D1::Point2F(cx, cy)) *
                              D2D1::Matrix3x2F::Translation(0.0f, offsetY) *
                              prevTransform;
        dc->SetTransform(xf);
    }

    winrt::com_ptr<ID2D1SolidColorBrush> frontCardBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.085f * cardOpacity), frontCardBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> rimBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * cardOpacity), rimBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> pillBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f * cardOpacity), pillBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> textBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.94f * cardOpacity), textBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> subBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.68f * cardOpacity), subBrush.put());

    D2D1_COLOR_F accentCol = (totalSessions > 0 && session.hasAlbumTint && m_albumTintEnabled)
        ? session.albumTint
        : kDefaultTint;
    winrt::com_ptr<ID2D1SolidColorBrush> accentBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(accentCol.r, accentCol.g, accentCol.b, 0.88f * cardOpacity), accentBrush.put());

    D2D1_ROUNDED_RECT frontRr = D2D1::RoundedRect(l.mediaCard, 13.0f, 13.0f);
    dc->FillRoundedRectangle(frontRr, frontCardBg.get());
    if (hasMultiMedia) {
        dc->DrawRoundedRectangle(frontRr, rimBrush.get(), 1.0f);
    }

    if (artBitmap) {
        winrt::com_ptr<ID2D1RoundedRectangleGeometry> artClip;
        winrt::com_ptr<ID2D1Factory> factory;
        dc->GetFactory(factory.put());
        if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(
                D2D1::RoundedRect(l.artRect, 9.0f, 9.0f), artClip.put()))) {
            winrt::com_ptr<ID2D1Layer> layer;
            if (SUCCEEDED(dc->CreateLayer(layer.put()))) {
                dc->PushLayer(D2D1::LayerParameters(l.artRect, artClip.get()), layer.get());
                dc->DrawBitmap(artBitmap, l.artRect, cardOpacity, D2D1_INTERPOLATION_MODE_LINEAR);
                dc->PopLayer();
            }
        }
    } else {
        dc->FillRoundedRectangle(D2D1::RoundedRect(l.artRect, 9.0f, 9.0f), pillBg.get());
        if (m_centerFormat) {
            const wchar_t* note = L"\u266A";
            dc->DrawTextW(note, 1, m_centerFormat.get(), l.artRect, subBrush.get());
        }
    }

    if (hasMultiMedia && m_badgeFormat && totalSessions >= 2) {
        dc->FillRoundedRectangle(D2D1::RoundedRect(l.appBadgeRect, 6.0f, 6.0f), pillBg.get());
        dc->DrawTextW(session.appLabel.c_str(), static_cast<UINT32>(session.appLabel.size()),
                      m_badgeFormat.get(), l.appBadgeRect, subBrush.get());

        wchar_t stackBuf[16]{};
        std::swprintf(stackBuf, 16, L"%d/%d", displayIdx + 1, totalSessions);
        dc->FillRoundedRectangle(D2D1::RoundedRect(l.stackBadgeRect, 6.0f, 6.0f), pillBg.get());
        dc->DrawTextW(stackBuf, static_cast<UINT32>(std::wcslen(stackBuf)),
                      m_badgeFormat.get(), l.stackBadgeRect, textBrush.get());
    }

    bool hasSession = (totalSessions > 0);
    std::wstring titleText = hasSession
        ? (session.title.empty() ? L"Media Active" : session.title)
        : L"No Media Playing";
    std::wstring artistText = hasSession
        ? (session.artist.empty() ? session.appLabel : session.artist)
        : L"Play audio to tint glass";

    if (m_boldFormat) {
        dc->DrawTextW(titleText.c_str(), static_cast<UINT32>(titleText.size()),
                      m_boldFormat.get(), l.titleRect, textBrush.get());
    }
    if (m_subFormat) {
        dc->DrawTextW(artistText.c_str(), static_cast<UINT32>(artistText.size()),
                      m_subFormat.get(), l.artistRect, subBrush.get());
    }

    dc->FillRoundedRectangle(D2D1::RoundedRect(l.prevBtn, 8.0f, 8.0f), pillBg.get());
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.playBtn, 9.0f, 9.0f),
                             (hasSession && session.isPlaying) ? accentBrush.get() : pillBg.get());
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.nextBtn, 8.0f, 8.0f), pillBg.get());

    if (m_centerFormat) {
        dc->DrawTextW(L"\u23EE", 1, m_centerFormat.get(), l.prevBtn, textBrush.get());
        const wchar_t* playSym = (hasSession && session.isPlaying) ? L"\u23F8" : L"\u25B6";
        dc->DrawTextW(playSym, 1, m_centerFormat.get(), l.playBtn, textBrush.get());
        dc->DrawTextW(L"\u23ED", 1, m_centerFormat.get(), l.nextBtn, textBrush.get());
    }

    float contentH = contentRect.bottom - contentRect.top;
    if (m_mediaExpanded && contentH > 122.0f) {
        float seekAlpha = std::clamp((contentH - 122.0f) / 36.0f, 0.0f, 1.0f) * cardOpacity;
        if (seekAlpha > 0.02f) {
            winrt::com_ptr<ID2D1SolidColorBrush> seekTrackBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f * seekAlpha), seekTrackBrush.put());
            winrt::com_ptr<ID2D1SolidColorBrush> seekFillBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(accentCol.r, accentCol.g, accentCol.b, 0.95f * seekAlpha), seekFillBrush.put());
            winrt::com_ptr<ID2D1SolidColorBrush> knobBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f * seekAlpha), knobBrush.put());
            winrt::com_ptr<ID2D1SolidColorBrush> timeBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.86f, 0.90f, 0.97f, 0.80f * seekAlpha), timeBrush.put());

            double durSec = (hasSession && session.hasTimeline) ? session.timelineDurationSec : 0.0;
            double dispPos = (!isOutgoing && m_dragTarget == DragTarget::Seek) ? m_scrubPosSec : livePosSec;
            float ratio = (durSec > 0.001) ? static_cast<float>(std::clamp(dispPos / durSec, 0.0, 1.0)) : 0.0f;

            std::wstring elapsedStr = (hasSession && session.hasTimeline) ? formatTimestamp(dispPos) : L"0:00";
            std::wstring totalStr = (hasSession && session.hasTimeline && durSec > 0.0)
                ? formatTimestamp(durSec) : L"--:--";

            if (m_timeLeftFormat) {
                dc->DrawTextW(elapsedStr.c_str(), static_cast<UINT32>(elapsedStr.size()),
                              m_timeLeftFormat.get(), l.seekElapsedRect, timeBrush.get());
            }
            if (m_smallFormat) {
                dc->DrawTextW(totalStr.c_str(), static_cast<UINT32>(totalStr.size()),
                              m_smallFormat.get(), l.seekDurationRect, timeBrush.get());
            }

            dc->FillRoundedRectangle(D2D1::RoundedRect(l.seekTrack, 2.5f, 2.5f), seekTrackBrush.get());
            float trackW = std::max(1.0f, l.seekTrack.right - l.seekTrack.left);
            float fillEndX = l.seekTrack.left + trackW * ratio;
            if (ratio > 0.002f) {
                D2D1_RECT_F fillRect = D2D1::RectF(l.seekTrack.left, l.seekTrack.top, fillEndX, l.seekTrack.bottom);
                dc->FillRoundedRectangle(D2D1::RoundedRect(fillRect, 2.5f, 2.5f), seekFillBrush.get());
            }

            if (hasSession && session.hasTimeline && durSec > 0.0) {
                float knobY = (l.seekTrack.top + l.seekTrack.bottom) * 0.5f;
                float knobR = (!isOutgoing && m_dragTarget == DragTarget::Seek) ? 6.0f : 4.8f;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillEndX, knobY), knobR, knobR), knobBrush.get());
            }
        }
    }

    dc->SetTransform(prevTransform);
}

void ControlsModule::render(
    ID2D1DeviceContext* dc,
    IDWriteFactory* dwrite,
    const D2D1_RECT_F& contentRect,
    float opacity
) {
    if (!dc) return;
    m_lastContentRect = contentRect;
    m_wantsResize = false;
    ensureTextFormats(dwrite);

    SharedState snap;
    MediaSessionInfo activeSession{};
    bool hasSession = false;
    bool hasMultiMedia = false;
    double livePosSec = 0.0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snap = m_state;
        if (!snap.sessions.empty()) {
            int idx = std::clamp(snap.selectedSessionIdx, 0, static_cast<int>(snap.sessions.size()) - 1);
            snap.selectedSessionIdx = idx;
            activeSession = snap.sessions[idx];
            hasSession = true;
            hasMultiMedia = (snap.sessions.size() >= 2);
            livePosSec = currentTimelinePosLocked(activeSession);
        }
    }

    if (hasSession) {
        if (activeSession.sourceAppId != m_cachedArtAppId || activeSession.artGeneration != m_cachedArtGen) {
            m_cachedArtAppId = activeSession.sourceAppId;
            m_cachedArtGen = activeSession.artGeneration;
            m_artBitmap = nullptr;
            if (activeSession.artW > 0 && activeSession.artH > 0 && !activeSession.artBgra.empty()) {
                D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
                );
                dc->CreateBitmap(
                    D2D1::SizeU(activeSession.artW, activeSession.artH),
                    activeSession.artBgra.data(),
                    activeSession.artW * 4,
                    &props,
                    m_artBitmap.put()
                );
            }
        }
    } else if (m_artBitmap) {
        m_artBitmap = nullptr;
        m_cachedArtAppId.clear();
        m_cachedArtGen = 0;
    }

    int appCount = static_cast<int>(snap.audioApps.size());
    if (m_audioScrollOffset > std::max(0, appCount - kMaxVisibleAudioApps)) {
        m_audioScrollOffset = std::max(0, appCount - kMaxVisibleAudioApps);
    }

    Layout l = computeLayout(contentRect, hasMultiMedia, appCount);

    winrt::com_ptr<ID2D1SolidColorBrush> cardBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.075f * opacity), cardBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> pillBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f * opacity), pillBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> trackBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * opacity), trackBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> fillBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.90f * opacity), fillBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> textBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.94f * opacity), textBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> subBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.68f * opacity), subBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> mutedBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.48f * opacity), mutedBrush.put());

    D2D1_COLOR_F accentCol = (hasSession && activeSession.hasAlbumTint && m_albumTintEnabled)
        ? activeSession.albumTint
        : kDefaultTint;
    winrt::com_ptr<ID2D1SolidColorBrush> accentBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(accentCol.r, accentCol.g, accentCol.b, 0.88f * opacity), accentBrush.put());

    float swapT = std::clamp(m_swapSpring.value, 0.0f, 1.0f);
    int totalSessions = static_cast<int>(snap.sessions.size());
    if (m_hasOutgoing && swapT < 0.995f) {
        D2D1_RECT_F swapClip = D2D1::RectF(
            l.mediaCard.left - 8.0f,
            contentRect.top - 6.0f,
            l.mediaCard.right + 8.0f,
            contentRect.bottom + 8.0f
        );
        dc->PushAxisAlignedClip(swapClip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        float dir = (m_swapDirection >= 0) ? 1.0f : -1.0f;
        float easeOut = 1.0f - std::pow(1.0f - swapT, 2.4f);

        float inScale = 0.93f + 0.07f * easeOut;
        float inOffsetY = 22.0f * dir * (1.0f - easeOut);
        float inAlpha = std::clamp(0.35f + 0.65f * easeOut, 0.0f, 1.0f);

        float outScale = 1.0f - 0.08f * easeOut;
        float outOffsetY = -24.0f * dir * easeOut;
        float outAlpha = std::clamp(1.0f - swapT * 1.35f, 0.0f, 1.0f);

        if (dir >= 0.0f) {
            drawSingleMediaCard(
                dc, l, contentRect, activeSession, m_artBitmap.get(),
                opacity * inAlpha, inScale, inOffsetY,
                hasMultiMedia, snap.selectedSessionIdx, totalSessions,
                livePosSec, false
            );
            drawSingleMediaCard(
                dc, l, contentRect, m_outgoingSession, m_outgoingArtBitmap.get(),
                opacity * outAlpha, outScale, outOffsetY,
                m_outgoingTotal >= 2, m_outgoingIdx, m_outgoingTotal,
                m_outgoingLivePosSec, true
            );
        } else {
            drawSingleMediaCard(
                dc, l, contentRect, m_outgoingSession, m_outgoingArtBitmap.get(),
                opacity * outAlpha, outScale, outOffsetY,
                m_outgoingTotal >= 2, m_outgoingIdx, m_outgoingTotal,
                m_outgoingLivePosSec, true
            );
            drawSingleMediaCard(
                dc, l, contentRect, activeSession, m_artBitmap.get(),
                opacity * inAlpha, inScale, inOffsetY,
                hasMultiMedia, snap.selectedSessionIdx, totalSessions,
                livePosSec, false
            );
        }

        dc->PopAxisAlignedClip();
    } else {
        drawSingleMediaCard(
            dc, l, contentRect, activeSession, m_artBitmap.get(),
            opacity, 1.0f, 0.0f,
            hasMultiMedia, snap.selectedSessionIdx, totalSessions,
            livePosSec, false
        );
    }

    // Volume slider card + dropdown chevron
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.volCard, 10.0f, 10.0f), cardBg.get());
    if (m_centerFormat) {
        const wchar_t* spk = snap.muted ? L"\U0001F507" : L"\U0001F50A";
        dc->DrawTextW(spk, static_cast<UINT32>(std::wcslen(spk)), m_centerFormat.get(), l.volMuteHit, textBrush.get());
    }
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.volTrack, 4.0f, 4.0f), trackBg.get());
    float volRatio = snap.muted ? 0.0f : std::clamp(snap.volume, 0.0f, 1.0f);
    if (volRatio > 0.005f) {
        float volW = std::max(8.0f, (l.volTrack.right - l.volTrack.left) * volRatio);
        D2D1_RECT_F vf = D2D1::RectF(l.volTrack.left, l.volTrack.top, l.volTrack.left + volW, l.volTrack.bottom);
        dc->FillRoundedRectangle(D2D1::RoundedRect(vf, 4.0f, 4.0f), fillBrush.get());
    }
    if (m_smallFormat) {
        wchar_t vbuf[16]{};
        std::swprintf(vbuf, 16, L"%d%%", static_cast<int>(std::round(snap.volume * 100.0f)));
        dc->DrawTextW(vbuf, static_cast<UINT32>(std::wcslen(vbuf)), m_smallFormat.get(), l.volPctRect, subBrush.get());
    }
    if (m_centerFormat) {
        dc->FillRoundedRectangle(D2D1::RoundedRect(l.volChevronBtn, 6.0f, 6.0f), pillBg.get());
        const wchar_t* chev = m_volumeExpanded ? L"\u25B4" : L"\u25BE";
        dc->DrawTextW(chev, 1, m_centerFormat.get(), l.volChevronBtn, textBrush.get());
    }

    // Per-app volume mixer dropdown
    if (m_volumeExpanded && l.volDropdownCard.bottom <= contentRect.bottom + 8.0f) {
        dc->FillRoundedRectangle(D2D1::RoundedRect(l.volDropdownCard, 10.0f, 10.0f), cardBg.get());
        if (snap.audioApps.empty()) {
            if (m_centerFormat) {
                const wchar_t* emptyMsg = L"No active app audio";
                dc->DrawTextW(emptyMsg, static_cast<UINT32>(std::wcslen(emptyMsg)),
                              m_centerFormat.get(), l.volDropdownCard, mutedBrush.get());
            }
        } else {
            for (int i = 0; i < static_cast<int>(l.appRows.size()); ++i) {
                int dataIdx = i + m_audioScrollOffset;
                if (dataIdx >= appCount) break;
                const auto& app = snap.audioApps[dataIdx];
                const auto& rl = l.appRows[i];

                if (m_timeLeftFormat) {
                    dc->DrawTextW(app.displayName.c_str(), static_cast<UINT32>(app.displayName.size()),
                                  m_timeLeftFormat.get(), rl.labelHit,
                                  app.muted ? mutedBrush.get() : textBrush.get());
                }

                dc->FillRoundedRectangle(D2D1::RoundedRect(rl.trackRect, 4.0f, 4.0f), trackBg.get());
                float aRatio = app.muted ? 0.0f : std::clamp(app.volume, 0.0f, 1.0f);
                if (aRatio > 0.005f) {
                    float aW = std::max(7.0f, (rl.trackRect.right - rl.trackRect.left) * aRatio);
                    D2D1_RECT_F af = D2D1::RectF(rl.trackRect.left, rl.trackRect.top,
                                                 rl.trackRect.left + aW, rl.trackRect.bottom);
                    dc->FillRoundedRectangle(D2D1::RoundedRect(af, 4.0f, 4.0f),
                                             app.muted ? mutedBrush.get() : accentBrush.get());
                }

                if (m_smallFormat) {
                    wchar_t abuf[16]{};
                    if (app.muted) {
                        std::swprintf(abuf, 16, L"Mute");
                    } else {
                        std::swprintf(abuf, 16, L"%d%%", static_cast<int>(std::round(app.volume * 100.0f)));
                    }
                    dc->DrawTextW(abuf, static_cast<UINT32>(std::wcslen(abuf)),
                                  m_smallFormat.get(), rl.pctRect, subBrush.get());
                }
            }
        }
    }

    // Brightness slider card
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.brightCard, 10.0f, 10.0f), cardBg.get());
    if (m_centerFormat) {
        D2D1_RECT_F sunHit = D2D1::RectF(l.brightCard.left + 4.0f, l.brightCard.top + 2.0f,
                                         l.brightCard.left + 34.0f, l.brightCard.bottom - 2.0f);
        dc->DrawTextW(L"\u2600", 1, m_centerFormat.get(), sunHit, textBrush.get());
    }
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.brightTrack, 4.0f, 4.0f), trackBg.get());
    float bRatio = std::clamp(snap.brightness / 100.0f, 0.0f, 1.0f);
    if (bRatio > 0.005f) {
        float bW = std::max(8.0f, (l.brightTrack.right - l.brightTrack.left) * bRatio);
        D2D1_RECT_F bf = D2D1::RectF(l.brightTrack.left, l.brightTrack.top, l.brightTrack.left + bW, l.brightTrack.bottom);
        dc->FillRoundedRectangle(D2D1::RoundedRect(bf, 4.0f, 4.0f), fillBrush.get());
    }
    if (m_smallFormat) {
        wchar_t bbuf[16]{};
        if (snap.brightnessAvailable) {
            std::swprintf(bbuf, 16, L"%d%%", snap.brightness);
        } else {
            std::swprintf(bbuf, 16, L"N/A");
        }
        D2D1_RECT_F bTxtRect = D2D1::RectF(l.brightTrack.right + 4.0f, l.brightCard.top, l.brightCard.right - 8.0f, l.brightCard.bottom);
        dc->DrawTextW(bbuf, static_cast<UINT32>(std::wcslen(bbuf)), m_smallFormat.get(), bTxtRect, subBrush.get());
    }

    // Bluetooth toggle pill
    winrt::com_ptr<ID2D1SolidColorBrush> btBg;
    dc->CreateSolidColorBrush(
        snap.bluetoothOn
            ? D2D1::ColorF(0.23f, 0.51f, 0.96f, 0.85f * opacity)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f * opacity),
        btBg.put()
    );
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.btBtn, 10.0f, 10.0f), btBg.get());
    if (m_centerFormat) {
        std::wstring btLabel;
        if (!snap.bluetoothAvailable) {
            btLabel = L"BT N/A";
        } else if (snap.bluetoothBusy) {
            btLabel = L"BT \u2026";
        } else if (snap.bluetoothOn) {
            btLabel = snap.bluetoothDeviceName.empty() ? L"BT On" : snap.bluetoothDeviceName;
        } else {
            btLabel = L"BT Off";
        }
        dc->DrawTextW(btLabel.c_str(), static_cast<UINT32>(btLabel.size()),
                      m_centerFormat.get(), l.btBtn, textBrush.get());
    }

    // Weather pill
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.weatherCard, 10.0f, 10.0f), cardBg.get());
    if (m_centerFormat) {
        wchar_t wbuf[96]{};
        if (snap.weatherLoaded) {
            std::wstring desc = shortWeatherDesc(snap.weatherCode);
            std::swprintf(wbuf, 96, L"%d\u00B0C \u00B7 %s",
                          static_cast<int>(std::round(snap.weatherTempC)), desc.c_str());
        } else if (snap.weatherBusy) {
            std::swprintf(wbuf, 96, L"Weather\u2026");
        } else {
            std::swprintf(wbuf, 96, L"%s", snap.weatherCity.c_str());
        }
        dc->DrawTextW(wbuf, static_cast<UINT32>(std::wcslen(wbuf)),
                      m_centerFormat.get(), l.weatherCard, textBrush.get());
    }
}

void ControlsModule::applyVolumeFromX(float x) {
    bool hasMulti = m_mediaSessionCount.load() >= 2;
    int appCount = m_audioAppCount.load();
    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);
    float span = std::max(1.0f, l.volTrack.right - l.volTrack.left);
    float scalar = std::clamp((x - l.volTrack.left) / span, 0.0f, 1.0f);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.volume = scalar;
        m_state.muted = false;
    }
    {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskVolumeWrite = true;
        m_pendingVolume = scalar;
        m_pendingMuteToggle = false;
    }
    m_taskCv.notify_one();
}

void ControlsModule::applyAppVolumeFromX(int rowIndex, float x) {
    bool hasMulti = m_mediaSessionCount.load() >= 2;
    int appCount = m_audioAppCount.load();
    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);
    if (rowIndex < 0 || rowIndex >= static_cast<int>(l.appRows.size())) return;

    const auto& rl = l.appRows[rowIndex];
    float span = std::max(1.0f, rl.trackRect.right - rl.trackRect.left);
    float scalar = std::clamp((x - rl.trackRect.left) / span, 0.0f, 1.0f);

    std::wstring appKey;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        int dataIdx = rowIndex + m_audioScrollOffset;
        if (dataIdx < 0 || dataIdx >= static_cast<int>(m_state.audioApps.size())) return;
        m_state.audioApps[dataIdx].volume = scalar;
        m_state.audioApps[dataIdx].muted = false;
        appKey = m_state.audioApps[dataIdx].key;
    }
    queueAppVolumeWrite(appKey, scalar, false);
}

void ControlsModule::applyBrightnessFromX(float x) {
    bool hasMulti = m_mediaSessionCount.load() >= 2;
    int appCount = m_audioAppCount.load();
    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);
    float span = std::max(1.0f, l.brightTrack.right - l.brightTrack.left);
    int pct = static_cast<int>(std::round(std::clamp((x - l.brightTrack.left) / span, 0.0f, 1.0f) * 100.0f));
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.brightness = pct;
        m_state.brightnessAvailable = true;
    }
    queueBrightnessWrite(pct);
}

double ControlsModule::currentTimelinePosLocked(const MediaSessionInfo& s) const {
    if (!s.hasTimeline || s.timelineDurationSec <= 0.0) {
        return 0.0;
    }
    double pos = s.timelineBasePosSec;
    if (s.isPlaying) {
        double dt = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - s.timelineAnchor
        ).count();
        if (dt > 0.0) {
            pos += dt;
        }
    }
    return std::clamp(pos, 0.0, s.timelineDurationSec);
}

void ControlsModule::applySeekFromX(float x, bool allowThrottledSend) {
    bool hasMulti = m_mediaSessionCount.load() >= 2;
    int appCount = m_audioAppCount.load();
    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);
    float span = std::max(1.0f, l.seekTrack.right - l.seekTrack.left);
    float ratio = std::clamp((x - l.seekTrack.left) / span, 0.0f, 1.0f);

    std::wstring targetAppId;
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state.sessions.empty()) return;
        int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
        auto& s = m_state.sessions[idx];
        if (!s.hasTimeline || s.timelineDurationSec <= 0.0) return;
        m_scrubPosSec = s.timelineDurationSec * static_cast<double>(ratio);
        s.timelineBasePosSec = m_scrubPosSec;
        s.timelineAnchor = now;
        m_seekHoldUntil = now + std::chrono::milliseconds(1200);
        targetAppId = s.sourceAppId;
    }

    if (allowThrottledSend &&
        std::chrono::duration<double>(now - m_lastSeekSend).count() >= 0.14) {
        m_lastSeekSend = now;
        queueSeek(m_scrubPosSec, targetAppId);
    }
}

void ControlsModule::cycleSelectedSession(int delta) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        int n = static_cast<int>(m_state.sessions.size());
        if (n < 2) return;

        int oldIdx = std::clamp(m_state.selectedSessionIdx, 0, n - 1);
        m_outgoingSession = m_state.sessions[oldIdx];
        m_outgoingIdx = oldIdx;
        m_outgoingTotal = n;
        m_outgoingLivePosSec = currentTimelinePosLocked(m_outgoingSession);
        m_outgoingArtBitmap = m_artBitmap;
        m_hasOutgoing = true;
        m_swapDirection = (delta >= 0) ? 1 : -1;
        m_swapSpring.snap(0.0f);
        m_swapSpring.target = 1.0f;

        m_state.selectedSessionIdx = (oldIdx + delta % n + n) % n;
        m_state.selectedSourceAppId = m_state.sessions[m_state.selectedSessionIdx].sourceAppId;
        m_state.initialSessionPicked = true;
        m_seekHoldUntil = std::chrono::steady_clock::time_point{};
        m_dirtyMediaTint = true;
        m_dirtyUi = true;
    }
    processPendingUpdates();
}

bool ControlsModule::onMouseDown(float x, float y, bool rightButton) {
    bool hasMulti = false;
    int appCount = 0;
    std::wstring activeAppId;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        hasMulti = (m_state.sessions.size() >= 2);
        appCount = static_cast<int>(m_state.audioApps.size());
        if (!m_state.sessions.empty()) {
            int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
            activeAppId = m_state.sessions[idx].sourceAppId;
        }
    }

    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);

    if (rightButton) {
        if (ptInRect(x, y, l.volCard)) {
            std::lock_guard<std::mutex> lock(m_taskMutex);
            m_taskVolumeWrite = true;
            m_pendingMuteToggle = true;
            m_taskCv.notify_one();
            return true;
        }
        return false;
    }

    if (ptInRect(x, y, l.prevBtn)) {
        queueMediaAction(MediaAction::Prev, activeAppId);
        return true;
    }
    if (ptInRect(x, y, l.playBtn)) {
        queueMediaAction(MediaAction::PlayPause, activeAppId);
        return true;
    }
    if (ptInRect(x, y, l.nextBtn)) {
        queueMediaAction(MediaAction::Next, activeAppId);
        return true;
    }
    if (m_mediaExpanded && ptInRect(x, y, l.seekHitRect)) {
        bool canSeek = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_state.sessions.empty()) {
                int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
                canSeek = m_state.sessions[idx].hasTimeline && m_state.sessions[idx].timelineDurationSec > 0.0;
            }
        }
        if (canSeek) {
            m_dragTarget = DragTarget::Seek;
            applySeekFromX(x, false);
        }
        return true;
    }
    if (ptInRect(x, y, l.mediaCard)) {
        m_mediaExpanded = !m_mediaExpanded;
        m_wantsResize = true;
        return true;
    }

    if (ptInRect(x, y, l.volChevronBtn)) {
        m_volumeExpanded = !m_volumeExpanded;
        m_wantsResize = true;
        if (m_volumeExpanded) {
            queueAudioAppsRefresh();
        }
        return true;
    }
    if (ptInRect(x, y, l.volMuteHit)) {
        std::lock_guard<std::mutex> lock(m_taskMutex);
        m_taskVolumeWrite = true;
        m_pendingMuteToggle = true;
        m_taskCv.notify_one();
        return true;
    }
    if (ptInRect(x, y, l.volCard)) {
        m_dragTarget = DragTarget::Volume;
        applyVolumeFromX(x);
        return true;
    }

    if (m_volumeExpanded && !l.appRows.empty()) {
        for (int i = 0; i < static_cast<int>(l.appRows.size()); ++i) {
            const auto& rl = l.appRows[i];
            if (ptInRect(x, y, rl.labelHit)) {
                std::wstring key;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    int dataIdx = i + m_audioScrollOffset;
                    if (dataIdx < static_cast<int>(m_state.audioApps.size())) {
                        m_state.audioApps[dataIdx].muted = !m_state.audioApps[dataIdx].muted;
                        key = m_state.audioApps[dataIdx].key;
                    }
                }
                if (!key.empty()) {
                    queueAppVolumeWrite(key, 0.0f, true);
                }
                return true;
            }
            if (ptInRect(x, y, rl.rowRect)) {
                m_dragTarget = DragTarget::AppVolume;
                m_dragAppRow = i;
                applyAppVolumeFromX(i, x);
                return true;
            }
        }
    }

    if (ptInRect(x, y, l.brightCard)) {
        m_dragTarget = DragTarget::Brightness;
        applyBrightnessFromX(x);
        return true;
    }
    if (ptInRect(x, y, l.btBtn)) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state.bluetoothBusy = true;
        }
        queueBluetoothToggle();
        return true;
    }
    if (ptInRect(x, y, l.weatherCard)) {
        m_lastWeatherFetch = std::chrono::steady_clock::now();
        queueRefresh(true, false);
        return true;
    }
    return false;
}

bool ControlsModule::onMouseMove(float x, float /*y*/) {
    if (m_dragTarget == DragTarget::Volume) {
        applyVolumeFromX(x);
        return true;
    }
    if (m_dragTarget == DragTarget::AppVolume && m_dragAppRow >= 0) {
        applyAppVolumeFromX(m_dragAppRow, x);
        return true;
    }
    if (m_dragTarget == DragTarget::Brightness) {
        applyBrightnessFromX(x);
        return true;
    }
    if (m_dragTarget == DragTarget::Seek) {
        applySeekFromX(x, true);
        return true;
    }
    return false;
}

bool ControlsModule::onMouseUp(float x, float /*y*/, bool /*rightButton*/) {
    if (m_dragTarget == DragTarget::Seek) {
        applySeekFromX(x, false);
        m_dragTarget = DragTarget::None;
        m_lastSeekSend = std::chrono::steady_clock::now();
        std::wstring appId;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_state.sessions.empty()) {
                int idx = std::clamp(m_state.selectedSessionIdx, 0, static_cast<int>(m_state.sessions.size()) - 1);
                appId = m_state.sessions[idx].sourceAppId;
            }
        }
        queueSeek(m_scrubPosSec, appId);
        return true;
    }
    if (m_dragTarget != DragTarget::None) {
        m_dragTarget = DragTarget::None;
        m_dragAppRow = -1;
        m_dragAppKey.clear();
        return true;
    }
    return false;
}

bool ControlsModule::onMouseWheel(float x, float y, int delta) {
    bool hasMulti = (m_mediaSessionCount.load() >= 2);
    int appCount = m_audioAppCount.load();
    Layout l = computeLayout(m_lastContentRect, hasMulti, appCount);
    int steps = delta / 120;
    if (steps == 0) steps = (delta > 0) ? 1 : -1;

    if (hasMulti && ptInRect(x, y, l.mediaCard)) {
        cycleSelectedSession(steps > 0 ? -1 : 1);
        return true;
    }

    if (ptInRect(x, y, l.volCard)) {
        float nextVol = 0.5f;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            nextVol = std::clamp(m_state.volume + steps * 0.04f, 0.0f, 1.0f);
            m_state.volume = nextVol;
            m_state.muted = false;
        }
        {
            std::lock_guard<std::mutex> lock(m_taskMutex);
            m_taskVolumeWrite = true;
            m_pendingVolume = nextVol;
            m_pendingMuteToggle = false;
        }
        m_taskCv.notify_one();
        return true;
    }

    if (m_volumeExpanded && !l.appRows.empty()) {
        for (int i = 0; i < static_cast<int>(l.appRows.size()); ++i) {
            const auto& rl = l.appRows[i];
            if (ptInRect(x, y, rl.rowRect)) {
                if (appCount > kMaxVisibleAudioApps && ptInRect(x, y, rl.labelHit)) {
                    int maxOffset = appCount - kMaxVisibleAudioApps;
                    m_audioScrollOffset = std::clamp(m_audioScrollOffset + (steps > 0 ? -1 : 1), 0, maxOffset);
                    return true;
                }
                std::wstring key;
                float nextAppVol = 1.0f;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    int dataIdx = i + m_audioScrollOffset;
                    if (dataIdx >= 0 && dataIdx < static_cast<int>(m_state.audioApps.size())) {
                        auto& a = m_state.audioApps[dataIdx];
                        nextAppVol = std::clamp(a.volume + steps * 0.05f, 0.0f, 1.0f);
                        a.volume = nextAppVol;
                        a.muted = false;
                        key = a.key;
                    }
                }
                if (!key.empty()) {
                    queueAppVolumeWrite(key, nextAppVol, false);
                }
                return true;
            }
        }
    }

    if (ptInRect(x, y, l.brightCard)) {
        int nextBright = 80;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            nextBright = std::clamp(m_state.brightness + steps * 5, 0, 100);
            m_state.brightness = nextBright;
            m_state.brightnessAvailable = true;
        }
        queueBrightnessWrite(nextBright);
        return true;
    }

    return false;
}
