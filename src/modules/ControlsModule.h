#pragma once
#include <unknwn.h>
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "IModule.h"
#include "core/Spring.h"

class ControlsModule final : public IModule {
public:
    using MediaTintCallback = std::function<void(bool musicPlaying, D2D1_COLOR_F accentTint)>;

    static constexpr D2D1_COLOR_F kDefaultTint = { 0.58f, 0.30f, 0.92f, 1.0f };
    static constexpr int kMaxVisibleAudioApps = 4;

    struct MediaSessionInfo {
        std::wstring sourceAppId;
        std::wstring appLabel;
        std::wstring title;
        std::wstring artist;
        bool isPlaying = false;
        bool hasTimeline = false;
        double timelineStartSec = 0.0;
        double timelineDurationSec = 0.0;
        double timelineBasePosSec = 0.0;
        std::chrono::steady_clock::time_point timelineAnchor{};
        D2D1_COLOR_F albumTint = kDefaultTint;
        bool hasAlbumTint = false;
        std::vector<uint8_t> artBgra;
        uint32_t artW = 0;
        uint32_t artH = 0;
        uint64_t artGeneration = 0;
    };

    struct AudioAppInfo {
        std::wstring key;
        std::wstring displayName;
        float volume = 1.0f;
        bool muted = false;
        bool active = false;
        std::vector<DWORD> pids;
    };

    ControlsModule();
    ~ControlsModule() override;

    const wchar_t* id() const override { return L"controls"; }
    const wchar_t* title() const override { return L"Controls"; }
    D2D1_SIZE_F preferredSize() const override;
    D2D1_COLOR_F accentTint() const override;
    bool wantsResize() const override { return m_wantsResize; }
    bool isMediaExpanded() const { return m_mediaExpanded; }

    void setNotifyHwnd(HWND hwnd, UINT msgId);
    void setMediaTintCallback(MediaTintCallback cb);
    void setAlbumTintEnabled(bool enabled);
    void setWeatherLocation(double lat, double lon, const std::wstring& city);

    // Must be called on the UI thread when notifyHwnd receives msgId
    bool processPendingUpdates();

    void onTick() override;
    void stepAnimation(float simDt) override;
    bool isAnimating() const override;
    void onWake() override;
    void onSleep() override;

    void render(
        ID2D1DeviceContext* dc,
        IDWriteFactory* dwrite,
        const D2D1_RECT_F& contentRect,
        float opacity
    ) override;

    bool onMouseDown(float x, float y, bool rightButton) override;
    bool onMouseMove(float x, float y) override;
    bool onMouseUp(float x, float y, bool rightButton) override;
    bool onMouseWheel(float x, float y, int delta) override;

private:
    enum class DragTarget { None, Volume, Brightness, Seek, AppVolume };
    enum class MediaAction { Prev, PlayPause, Next };

    struct AppRowLayout {
        D2D1_RECT_F rowRect{};
        D2D1_RECT_F labelHit{};
        D2D1_RECT_F trackRect{};
        D2D1_RECT_F pctRect{};
    };

    struct Layout {
        D2D1_RECT_F mediaCard{};
        D2D1_RECT_F artRect{};
        D2D1_RECT_F appBadgeRect{};
        D2D1_RECT_F stackBadgeRect{};
        D2D1_RECT_F titleRect{};
        D2D1_RECT_F artistRect{};
        D2D1_RECT_F prevBtn{};
        D2D1_RECT_F playBtn{};
        D2D1_RECT_F nextBtn{};
        D2D1_RECT_F seekRow{};
        D2D1_RECT_F seekElapsedRect{};
        D2D1_RECT_F seekDurationRect{};
        D2D1_RECT_F seekTrack{};
        D2D1_RECT_F seekHitRect{};

        D2D1_RECT_F volCard{};
        D2D1_RECT_F volMuteHit{};
        D2D1_RECT_F volTrack{};
        D2D1_RECT_F volPctRect{};
        D2D1_RECT_F volChevronBtn{};

        D2D1_RECT_F volDropdownCard{};
        std::vector<AppRowLayout> appRows;

        D2D1_RECT_F brightCard{};
        D2D1_RECT_F brightTrack{};

        D2D1_RECT_F btBtn{};
        D2D1_RECT_F weatherCard{};
    };

    struct SharedState {
        std::vector<MediaSessionInfo> sessions;
        int selectedSessionIdx = 0;
        std::wstring selectedSourceAppId;
        bool initialSessionPicked = false;

        float volume = 0.5f;
        bool muted = false;
        bool volumeAvailable = false;
        std::vector<AudioAppInfo> audioApps;

        int brightness = 80;
        bool brightnessAvailable = false;

        bool bluetoothOn = false;
        bool bluetoothAvailable = false;
        bool bluetoothBusy = false;
        std::wstring bluetoothDeviceName;

        bool weatherLoaded = false;
        bool weatherBusy = false;
        double weatherTempC = 0.0;
        int weatherCode = -1;
        std::wstring weatherCity = L"Chinchwad, Pune";
        double weatherLat = 18.6298;
        double weatherLon = 73.7997;
    };

    Layout computeLayout(const D2D1_RECT_F& content, bool hasMultiMedia, int audioAppCount) const;
    void drawSingleMediaCard(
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
    );
    void ensureTextFormats(IDWriteFactory* dwrite);
    void postUiUpdate();
    void startWorker();
    void stopWorker();
    void queueRefresh(bool refreshWeather, bool refreshAudioApps = false);
    void queueAudioAppsRefresh();
    void queueMediaAction(MediaAction action, const std::wstring& sourceAppId);
    void queueSeek(double targetRelSec, const std::wstring& sourceAppId);
    void queueAppVolumeWrite(const std::wstring& appKey, float scalar, bool toggleMute);
    void queueBrightnessWrite(int percent);
    void queueBluetoothToggle();
    void applyVolumeFromX(float x);
    void applyAppVolumeFromX(int rowIndex, float x);
    void applyBrightnessFromX(float x);
    void applySeekFromX(float x, bool allowThrottledSend);
    void cycleSelectedSession(int delta);
    double currentTimelinePosLocked(const MediaSessionInfo& s) const;

    // Worker-thread helpers
    void workerLoop();
    void pollMediaOnWorker();
    void pollAudioOnWorker();
    void pollAudioSessionsOnWorker();
    void setAudioVolumeOnWorker(float scalar, bool toggleMute);
    void setAppAudioVolumeOnWorker(const std::wstring& appKey, float scalar, bool toggleMute);
    void pollBrightnessOnWorker();
    void writeBrightnessOnWorker(int percent);
    void pollBluetoothOnWorker();
    void toggleBluetoothOnWorker();
    void fetchWeatherOnWorker();

    HWND m_notifyHwnd = nullptr;
    UINT m_notifyMsg = 0;
    MediaTintCallback m_mediaTintCb;
    bool m_albumTintEnabled = true;
    bool m_awake = false;

    D2D1_RECT_F m_lastContentRect{};
    DragTarget m_dragTarget = DragTarget::None;
    int m_dragAppRow = -1;
    std::wstring m_dragAppKey;
    int m_audioScrollOffset = 0;

    bool m_mediaExpanded = false;
    bool m_volumeExpanded = false;
    bool m_wantsResize = false;
    std::atomic<int> m_audioAppCount{ 0 };
    std::atomic<int> m_mediaSessionCount{ 0 };

    double m_scrubPosSec = 0.0;
    std::chrono::steady_clock::time_point m_seekHoldUntil{};
    std::chrono::steady_clock::time_point m_lastSeekSend{};

    Spring m_swapSpring;
    bool m_hasOutgoing = false;
    int m_swapDirection = 1;
    int m_outgoingIdx = 0;
    int m_outgoingTotal = 0;
    double m_outgoingLivePosSec = 0.0;
    MediaSessionInfo m_outgoingSession;
    winrt::com_ptr<ID2D1Bitmap1> m_outgoingArtBitmap;

    mutable std::mutex m_mutex;
    SharedState m_state;
    bool m_dirtyMediaTint = false;
    bool m_dirtyUi = false;
    bool m_lastNotifiedPlaying = false;
    D2D1_COLOR_F m_lastNotifiedTint = kDefaultTint;

    std::chrono::steady_clock::time_point m_lastWeatherFetch{};

    // Worker thread & task flags
    std::thread m_worker;
    std::mutex m_taskMutex;
    std::condition_variable m_taskCv;
    bool m_stopWorker = false;
    bool m_taskWakeRefresh = false;
    bool m_taskWeatherRefresh = false;
    bool m_taskAudioAppsRefresh = false;
    bool m_taskBtToggle = false;
    bool m_taskBrightnessWrite = false;
    int m_pendingBrightness = 80;
    bool m_taskVolumeWrite = false;
    float m_pendingVolume = 0.5f;
    bool m_pendingMuteToggle = false;
    bool m_taskAppVolumeWrite = false;
    std::wstring m_pendingAppKey;
    float m_pendingAppVolume = 1.0f;
    bool m_pendingAppMuteToggle = false;
    bool m_taskMediaAction = false;
    MediaAction m_pendingMediaAction = MediaAction::PlayPause;
    std::wstring m_pendingMediaAppId;
    bool m_taskSeek = false;
    double m_pendingSeekSec = 0.0;
    std::wstring m_pendingSeekAppId;

    // D2D / DWrite UI-thread cached resources
    winrt::com_ptr<IDWriteTextFormat> m_boldFormat;
    winrt::com_ptr<IDWriteTextFormat> m_subFormat;
    winrt::com_ptr<IDWriteTextFormat> m_smallFormat;
    winrt::com_ptr<IDWriteTextFormat> m_timeLeftFormat;
    winrt::com_ptr<IDWriteTextFormat> m_badgeFormat;
    winrt::com_ptr<IDWriteTextFormat> m_centerFormat;
    winrt::com_ptr<ID2D1Bitmap1> m_artBitmap;
    std::wstring m_cachedArtAppId;
    uint64_t m_cachedArtGen = 0;
};