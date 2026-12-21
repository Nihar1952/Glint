#pragma once
#include <windows.h>
#include <objidl.h>
#include <winrt/base.h>
#include <chrono>
#include <memory>
#include <vector>

#include "GlassRenderer.h"
#include "SettingsStore.h"
#include "Spring.h"
#include "themes/ThemeRegistry.h"
#include "modules/IModule.h"

class ControlsModule;
class ClipboardModule;
class SearchModule;

class GlintApp {
public:
    bool initialize(HINSTANCE hInst, bool startVisible);
    int run();

    static constexpr const wchar_t* kMainWindowClass = L"GlintGlassWindowClass";
    static UINT wakeMessageId();

    void onDragHover();
    bool onDropDataObject(IDataObject* dataObj);

private:
    enum class AnimPhase {
        Hidden,
        EmergingDrop,
        Open,
        RetractingDrop,
        SuckingIn
    };

    static LRESULT CALLBACK mainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK stripWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    LRESULT handleMainMsg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleStripMsg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void registerModules();
    void showGlint(bool activateWindow);
    void hideGlint();
    void toggleGlint();
    void toggleSettings();
    void cycleTheme(int delta);
    void enterOpenStage();
    void switchModule(int delta);
    void syncActiveModuleSize();
    void updateTickTimer();
    void onMediaTintChanged(bool musicPlaying, const D2D1_COLOR_F& tint);
    void updateHoverAndCursor(bool fromTimer);
    void stepAndRender(float dt);
    void updateClickRegion(const D2D1_RECT_F& pillDip, float neckFactor);
    bool isAnimating() const;
    D2D1_SIZE_F activeTargetSize() const;
    D2D1_RECT_F currentPillRect() const;

    HINSTANCE m_hInst = nullptr;
    HWND m_hwnd = nullptr;
    HWND m_stripHwnd = nullptr;

    float m_dpi = 96.0f;
    float m_dpiScale = 1.0f;
    int m_canvasDipW = 620;
    int m_canvasDipH = 400;

    GlintSettings m_settings;
    ThemeRegistry m_themes;
    int m_activeThemeIdx = 0;
    bool m_musicPlaying = false; // Wired to live Windows SMTC in Phase 2

    GlassRenderer m_renderer;
    std::vector<std::unique_ptr<IModule>> m_modules;
    ControlsModule* m_controlsModule = nullptr;
    ClipboardModule* m_clipboardModule = nullptr;
    SearchModule* m_searchModule = nullptr;
    int m_activeIdx = 0;
    bool m_draggingModule = false;
    bool m_tickTimerActive = false;
    bool m_hoverWakePending = false;
    bool m_oleInitialized = false;
    winrt::com_ptr<IDropTarget> m_dropTarget;

    AnimPhase m_phase = AnimPhase::Hidden;
    bool m_windowShown = false;
    bool m_animating = false;
    bool m_settingsOpen = false;
    std::chrono::steady_clock::time_point m_lastHoverTime;
    std::chrono::steady_clock::time_point m_lastFrameTime;

    Spring m_widthSpring;
    Spring m_heightSpring;
    Spring m_topSpring;
    Spring m_neckSpring;
    Spring m_chromeOpacitySpring;
    Spring m_leftArrowSpring;
    Spring m_rightArrowSpring;
    Spring m_slideSpring;
    Spring m_tintProgressSpring;

    D2D1_COLOR_F m_prevTint = D2D1::ColorF(0.35f, 0.45f, 0.95f, 1.0f);
    D2D1_COLOR_F m_targetTint = D2D1::ColorF(0.35f, 0.45f, 0.95f, 1.0f);

    bool m_hoverSettings = false;
    bool m_hoverStop = false;
    bool m_hoverLeftArrow = false;
    bool m_hoverRightArrow = false;
    bool m_hoverAnimToggle = false;
    int m_hoverSpeedIdx = -1;
    bool m_hoverThemeBtn = false;

    static constexpr UINT_PTR kIdleTimerId = 1;
    static constexpr UINT_PTR kTickTimerId = 2;
    static constexpr UINT_PTR kHoverWakeTimerId = 3;
    static constexpr UINT kHoverWakeDelayMs = 100;
    static constexpr int kHotkeyId = 1001;
    static constexpr UINT kMsgControlsUpdated = WM_APP + 1;
    static constexpr UINT kMsgSearchUpdated = WM_APP + 2;
};