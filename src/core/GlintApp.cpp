#include "GlintApp.h"
#include "modules/ClipboardModule.h"
#include "modules/ControlsModule.h"
#include "modules/PlaceholderModules.h"
#include "modules/SearchModule.h"
#include <dwmapi.h>
#include <ole2.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace {
bool ptInRectF(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

class GlintDropTarget : public winrt::implements<GlintDropTarget, IDropTarget> {
public:
    explicit GlintDropTarget(GlintApp* app) : m_app(app) {}

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL, DWORD* pdwEffect) noexcept override {
        if (m_app) m_app->onDragHover();
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* pdwEffect) noexcept override {
        if (m_app) m_app->onDragHover();
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() noexcept override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD, POINTL, DWORD* pdwEffect) noexcept override {
        bool handled = (m_app && pDataObj) ? m_app->onDropDataObject(pDataObj) : false;
        if (pdwEffect) *pdwEffect = handled ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

private:
    GlintApp* m_app = nullptr;
};
}

UINT GlintApp::wakeMessageId() {
    static UINT msg = RegisterWindowMessageW(L"Glint_WakeToggle_v1");
    return msg;
}

void GlintApp::registerModules() {
    auto controls = std::make_unique<ControlsModule>();
    controls->setAlbumTintEnabled(m_settings.albumTintEnabled);
    controls->setWeatherLocation(m_settings.weatherLat, m_settings.weatherLon, m_settings.weatherCity);
    controls->setMediaTintCallback([this](bool playing, D2D1_COLOR_F tint) {
        onMediaTintChanged(playing, tint);
    });
    m_controlsModule = controls.get();
    m_modules.push_back(std::move(controls));
    auto search = std::make_unique<SearchModule>();
    m_searchModule = search.get();
    m_modules.push_back(std::move(search));

    auto clipboard = std::make_unique<ClipboardModule>();
    m_clipboardModule = clipboard.get();
    m_modules.push_back(std::move(clipboard));
}

bool GlintApp::initialize(HINSTANCE hInst, bool startVisible) {
    m_hInst = hInst;
    m_oleInitialized = SUCCEEDED(OleInitialize(nullptr));
    m_settings.load();
    m_activeThemeIdx = m_themes.findIndexById(m_settings.themeId);
    registerModules();

    POINT origin{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(MONITORINFO) };
    GetMonitorInfoW(mon, &mi);

    WNDCLASSEXW wc{ sizeof(WNDCLASSEXW) };
    wc.lpfnWndProc = mainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW sc{ sizeof(WNDCLASSEXW) };
    sc.lpfnWndProc = stripWndProc;
    sc.hInstance = hInst;
    sc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    sc.lpszClassName = L"GlintTriggerStripClass";
    RegisterClassExW(&sc);

    int screenW = mi.rcMonitor.right - mi.rcMonitor.left;

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kMainWindowClass, L"Glint", WS_POPUP,
        mi.rcMonitor.left, mi.rcMonitor.top, 100, 100,
        nullptr, nullptr, hInst, this
    );
    if (!m_hwnd) return false;
    if (m_controlsModule) {
        m_controlsModule->setNotifyHwnd(m_hwnd, kMsgControlsUpdated);
    }
    if (m_searchModule) {
        m_searchModule->setNotifyHwnd(m_hwnd, kMsgSearchUpdated);
    }
    AddClipboardFormatListener(m_hwnd);
    m_dropTarget = winrt::make<GlintDropTarget>(this);
    RegisterDragDrop(m_hwnd, m_dropTarget.get());

    m_dpi = static_cast<float>(GetDpiForWindow(m_hwnd));
    m_dpiScale = m_dpi / 96.0f;

    int winW = static_cast<int>(std::round(m_canvasDipW * m_dpiScale));
    int winH = static_cast<int>(std::round(m_canvasDipH * m_dpiScale));
    int winX = mi.rcMonitor.left + (screenW - winW) / 2;
    int winY = mi.rcMonitor.top;
    SetWindowPos(m_hwnd, HWND_TOPMOST, winX, winY, winW, winH, SWP_NOACTIVATE);

    int stripW = static_cast<int>(std::round(340.0f * m_dpiScale));
    int stripH = std::max(2, static_cast<int>(std::round(2.0f * m_dpiScale)));
    int stripX = mi.rcMonitor.left + (screenW - stripW) / 2;
    m_stripHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        L"GlintTriggerStripClass", L"", WS_POPUP,
        stripX, mi.rcMonitor.top, stripW, stripH,
        nullptr, nullptr, hInst, this
    );
    if (m_stripHwnd) {
        SetLayeredWindowAttributes(m_stripHwnd, 0, 1, LWA_ALPHA);
        ShowWindow(m_stripHwnd, SW_SHOWNOACTIVATE);
    }

    if (!m_renderer.initialize(m_hwnd, static_cast<UINT>(winW), static_cast<UINT>(winH), m_dpi)) {
        return false;
    }

    // Instant global toggle hotkey while running: Alt + Space
    RegisterHotKey(m_hwnd, kHotkeyId, MOD_ALT | MOD_NOREPEAT, VK_SPACE);

    m_widthSpring.stiffness = 340.0f;  m_widthSpring.damping = 26.5f;  m_widthSpring.settleEps = 0.08f;
    m_heightSpring.stiffness = 360.0f; m_heightSpring.damping = 27.0f; m_heightSpring.settleEps = 0.08f;
    m_topSpring.stiffness = 320.0f;    m_topSpring.damping = 26.0f;    m_topSpring.settleEps = 0.08f;
    m_neckSpring.stiffness = 300.0f;   m_neckSpring.damping = 28.0f;   m_neckSpring.settleEps = 0.005f;
    m_chromeOpacitySpring.stiffness = 280.0f; m_chromeOpacitySpring.damping = 30.0f; m_chromeOpacitySpring.settleEps = 0.005f;
    m_leftArrowSpring.stiffness = 260.0f;     m_leftArrowSpring.damping = 26.0f;     m_leftArrowSpring.settleEps = 0.005f;
    m_rightArrowSpring.stiffness = 260.0f;    m_rightArrowSpring.damping = 26.0f;    m_rightArrowSpring.settleEps = 0.005f;
    m_slideSpring.stiffness = 380.0f;         m_slideSpring.damping = 34.0f;         m_slideSpring.settleEps = 0.25f;
    m_tintProgressSpring.stiffness = 180.0f;  m_tintProgressSpring.damping = 24.0f;  m_tintProgressSpring.settleEps = 0.005f;

    m_widthSpring.snap(84.0f);
    m_heightSpring.snap(2.0f);
    m_topSpring.snap(0.0f);
    m_neckSpring.snap(1.0f);
    m_chromeOpacitySpring.snap(0.0f);
    m_tintProgressSpring.snap(1.0f);

    m_prevTint = m_modules[m_activeIdx]->accentTint();
    m_targetTint = m_prevTint;

    m_lastFrameTime = std::chrono::steady_clock::now();
    m_lastHoverTime = m_lastFrameTime;

    if (startVisible) {
        showGlint(true);
    } else {
        m_renderer.setVisible(false);
    }
    return true;
}

D2D1_SIZE_F GlintApp::activeTargetSize() const {
    if (m_settingsOpen) {
        return D2D1::SizeF(460.0f, 246.0f);
    }
    return m_modules[m_activeIdx]->preferredSize();
}

D2D1_RECT_F GlintApp::currentPillRect() const {
    float w = std::max(24.0f, m_widthSpring.value);
    float h = std::max(2.0f, m_heightSpring.value);
    float top = std::max(0.0f, m_topSpring.value);
    float left = (m_canvasDipW - w) * 0.5f;
    return D2D1::RectF(left, top, left + w, top + h);
}

void GlintApp::enterOpenStage() {
    m_phase = AnimPhase::Open;
    D2D1_SIZE_F sz = activeTargetSize();
    m_widthSpring.target = sz.width;
    m_heightSpring.target = sz.height;
    m_topSpring.target = 10.0f;
    m_neckSpring.target = 0.0f;
    m_chromeOpacitySpring.target = 1.0f;
    updateTickTimer();
}

void GlintApp::showGlint(bool activateWindow) {
    if (m_hoverWakePending && m_stripHwnd) {
        KillTimer(m_stripHwnd, kHoverWakeTimerId);
        m_hoverWakePending = false;
    }
    m_lastHoverTime = std::chrono::steady_clock::now();

    bool wasCompletelyHidden = !m_windowShown;
    if (wasCompletelyHidden) {
        m_windowShown = true;
        m_modules[m_activeIdx]->onWake();
        m_renderer.setVisible(true);
        ShowWindow(m_hwnd, activateWindow ? SW_SHOW : SW_SHOWNOACTIVATE);
        SetTimer(m_hwnd, kIdleTimerId, 100, nullptr);
    }
    if (activateWindow) {
        SetForegroundWindow(m_hwnd);
    }

    if (!m_settings.animationsEnabled) {
        m_phase = AnimPhase::Open;
        D2D1_SIZE_F sz = activeTargetSize();
        m_widthSpring.snap(sz.width);
        m_heightSpring.snap(sz.height);
        m_topSpring.snap(10.0f);
        m_neckSpring.snap(0.0f);
        m_chromeOpacitySpring.snap(1.0f);
        m_slideSpring.snap(0.0f);
        m_tintProgressSpring.snap(1.0f);
        m_animating = false;
        stepAndRender(0.0f);
        updateTickTimer();
        return;
    }

    if (wasCompletelyHidden) {
        m_phase = AnimPhase::EmergingDrop;
        m_widthSpring.snap(84.0f);
        m_heightSpring.snap(2.0f);
        m_topSpring.snap(0.0f);
        m_neckSpring.snap(1.0f);
        m_chromeOpacitySpring.snap(0.0f);

        m_widthSpring.target = 132.0f;
        m_heightSpring.target = 88.0f;
        m_topSpring.target = 0.0f;
        m_neckSpring.target = 1.0f;
        m_chromeOpacitySpring.target = 0.0f;
    } else if (m_phase == AnimPhase::RetractingDrop || m_phase == AnimPhase::SuckingIn) {
        enterOpenStage();
    }

    m_animating = true;
    m_lastFrameTime = std::chrono::steady_clock::now();
}

void GlintApp::hideGlint() {
    if (m_phase == AnimPhase::Hidden) return;

    if (m_draggingModule) {
        m_draggingModule = false;
        if (GetCapture() == m_hwnd) ReleaseCapture();
    }
    m_settingsOpen = false;
    if (m_tickTimerActive) {
        KillTimer(m_hwnd, kTickTimerId);
        m_tickTimerActive = false;
    }
    m_leftArrowSpring.target = 0.0f;
    m_rightArrowSpring.target = 0.0f;
    m_chromeOpacitySpring.target = 0.0f;

    if (!m_settings.animationsEnabled) {
        m_phase = AnimPhase::Hidden;
        m_animating = false;
        m_windowShown = false;
        m_leftArrowSpring.snap(0.0f);
        m_rightArrowSpring.snap(0.0f);
        m_modules[m_activeIdx]->onSleep();
        m_renderer.setVisible(false);
        ShowWindow(m_hwnd, SW_HIDE);
        KillTimer(m_hwnd, kIdleTimerId);
        return;
    }

    if (m_phase == AnimPhase::RetractingDrop || m_phase == AnimPhase::SuckingIn) {
        return;
    }

    m_phase = AnimPhase::RetractingDrop;
    m_widthSpring.target = 104.0f;
    m_heightSpring.target = 48.0f;
    m_topSpring.target = 0.0f;
    m_neckSpring.target = 1.0f;

    m_animating = true;
    m_lastFrameTime = std::chrono::steady_clock::now();
}

void GlintApp::toggleGlint() {
    if (m_phase == AnimPhase::Open || m_phase == AnimPhase::EmergingDrop) {
        hideGlint();
    } else {
        showGlint(true);
    }
}

void GlintApp::toggleSettings() {
    if (m_draggingModule) {
        m_draggingModule = false;
        if (GetCapture() == m_hwnd) ReleaseCapture();
    }
    m_settingsOpen = !m_settingsOpen;
    updateTickTimer();
    m_hoverAnimToggle = false;
    m_hoverSpeedIdx = -1;
    m_hoverThemeBtn = false;
    m_lastHoverTime = std::chrono::steady_clock::now();

    D2D1_SIZE_F sz = activeTargetSize();
    if (!m_settings.animationsEnabled) {
        m_widthSpring.snap(sz.width);
        m_heightSpring.snap(sz.height);
        m_leftArrowSpring.snap(0.0f);
        m_rightArrowSpring.snap(0.0f);
        m_animating = false;
        stepAndRender(0.0f);
        updateTickTimer();
        return;
    }

    m_widthSpring.target = sz.width;
    m_heightSpring.target = sz.height;
    if (m_settingsOpen) {
        m_leftArrowSpring.target = 0.0f;
        m_rightArrowSpring.target = 0.0f;
    }
    m_animating = true;
    m_lastFrameTime = std::chrono::steady_clock::now();
}

void GlintApp::cycleTheme(int delta) {
    int n = m_themes.count();
    if (n <= 0) return;
    m_activeThemeIdx = (m_activeThemeIdx + delta % n + n) % n;
    if (const ITheme* t = m_themes.get(m_activeThemeIdx)) {
        m_settings.themeId = t->id();
        m_settings.save();
    }
    stepAndRender(0.0f);
}

void GlintApp::switchModule(int delta) {
    if (m_modules.empty()) return;
    if (m_draggingModule) {
        m_draggingModule = false;
        if (GetCapture() == m_hwnd) ReleaseCapture();
    }
    m_settingsOpen = false;
    m_modules[m_activeIdx]->onSleep();

    int count = static_cast<int>(m_modules.size());
    m_activeIdx = (m_activeIdx + delta % count + count) % count;
    m_modules[m_activeIdx]->onWake();
    updateTickTimer();

    D2D1_SIZE_F sz = activeTargetSize();
    m_lastHoverTime = std::chrono::steady_clock::now();

    if (!m_settings.animationsEnabled) {
        m_widthSpring.snap(sz.width);
        m_heightSpring.snap(sz.height);
        m_slideSpring.snap(0.0f);
        m_animating = false;
        stepAndRender(0.0f);
        updateTickTimer();
        return;
    }

    m_widthSpring.target = sz.width;
    m_heightSpring.target = sz.height;
    m_slideSpring.snap(delta > 0 ? 44.0f : -44.0f);
    m_slideSpring.target = 0.0f;

    m_animating = true;
    m_lastFrameTime = std::chrono::steady_clock::now();
}

void GlintApp::syncActiveModuleSize() {
    if (m_phase != AnimPhase::Open || m_settingsOpen || m_modules.empty()) return;
    D2D1_SIZE_F sz = activeTargetSize();
    bool sizeChanged = std::fabs(sz.width - m_widthSpring.target) > 0.5f ||
                       std::fabs(sz.height - m_heightSpring.target) > 0.5f;
    if (!sizeChanged && !m_modules[m_activeIdx]->wantsResize()) return;

    if (!m_settings.animationsEnabled) {
        m_widthSpring.snap(sz.width);
        m_heightSpring.snap(sz.height);
        m_animating = false;
        stepAndRender(0.0f);
    } else {
        m_widthSpring.target = sz.width;
        m_heightSpring.target = sz.height;
        m_animating = true;
        m_lastFrameTime = std::chrono::steady_clock::now();
    }
}

void GlintApp::updateTickTimer() {
    bool controlsTick = !m_modules.empty() &&
                        m_modules[m_activeIdx].get() == m_controlsModule &&
                        m_controlsModule &&
                        m_controlsModule->isMediaExpanded() &&
                        m_musicPlaying;
    bool searchTick = !m_modules.empty() &&
                      m_modules[m_activeIdx].get() == m_searchModule;
    bool shouldTick = m_windowShown &&
                      m_phase == AnimPhase::Open &&
                      !m_settingsOpen &&
                      (controlsTick || searchTick);
    if (shouldTick) {
        if (!m_tickTimerActive) {
            SetTimer(m_hwnd, kTickTimerId, 530, nullptr);
            m_tickTimerActive = true;
        }
    } else if (m_tickTimerActive) {
        KillTimer(m_hwnd, kTickTimerId);
        m_tickTimerActive = false;
    }
}

void GlintApp::onMediaTintChanged(bool musicPlaying, const D2D1_COLOR_F& tint) {
    m_musicPlaying = musicPlaying;
    updateTickTimer();
    if (!m_settings.animationsEnabled) {
        m_prevTint = tint;
        m_targetTint = tint;
        m_tintProgressSpring.snap(1.0f);
    } else {
        m_prevTint = Oklab::lerp(m_prevTint, m_targetTint, m_tintProgressSpring.value);
        m_targetTint = tint;
        m_tintProgressSpring.snap(0.0f);
        m_tintProgressSpring.target = 1.0f;
        m_animating = true;
        m_lastFrameTime = std::chrono::steady_clock::now();
    }
    if (m_windowShown && !m_animating) {
        stepAndRender(0.0f);
    }
}

void GlintApp::updateHoverAndCursor(bool fromTimer) {
    if (!m_windowShown) return;

    POINT pt{};
    GetCursorPos(&pt);
    POINT clientPt = pt;
    ScreenToClient(m_hwnd, &clientPt);
    float x = clientPt.x / m_dpiScale;
    float y = clientPt.y / m_dpiScale;

    D2D1_RECT_F pill = currentPillRect();
    D2D1_RECT_F hoverZone = D2D1::RectF(pill.left - 14.0f, 0.0f, pill.right + 14.0f, pill.bottom + 14.0f);
    bool inside = ptInRectF(x, y, hoverZone);

    auto now = std::chrono::steady_clock::now();
    bool isOpeningOrOpen = (m_phase == AnimPhase::Open || m_phase == AnimPhase::EmergingDrop);

    if (inside || m_draggingModule || (m_clipboardModule && m_clipboardModule->isDragOrSelectActive())) {
        m_lastHoverTime = now;
        if (!isOpeningOrOpen) {
            showGlint(false);
        }
    } else if (isOpeningOrOpen && fromTimer) {
        double awaySec = std::chrono::duration<double>(now - m_lastHoverTime).count();
        if (awaySec >= m_settings.autoHideSeconds) {
            hideGlint();
            return;
        }
    }

    bool prevS = m_hoverSettings, prevX = m_hoverStop;
    bool prevL = m_hoverLeftArrow, prevR = m_hoverRightArrow;
    bool prevTog = m_hoverAnimToggle, prevTh = m_hoverThemeBtn;
    int prevSpd = m_hoverSpeedIdx;

    if (m_phase == AnimPhase::Open && ptInRectF(x, y, pill)) {
        m_hoverSettings = ptInRectF(x, y, GlassRenderer::settingsButtonRect(pill));
        m_hoverStop = ptInRectF(x, y, GlassRenderer::stopButtonRect(pill));

        if (m_settingsOpen) {
            m_hoverLeftArrow = m_hoverRightArrow = false;
            m_leftArrowSpring.target = 0.0f;
            m_rightArrowSpring.target = 0.0f;
            m_hoverAnimToggle = ptInRectF(x, y, GlassRenderer::animToggleRect(pill));
            m_hoverThemeBtn = ptInRectF(x, y, GlassRenderer::themeSelectorRect(pill));
            m_hoverSpeedIdx = -1;
            if (m_settings.animationsEnabled) {
                for (int i = 0; i < 4; ++i) {
                    if (ptInRectF(x, y, GlassRenderer::speedPresetRect(pill, i))) {
                        m_hoverSpeedIdx = i;
                        break;
                    }
                }
            }
        } else {
            m_hoverAnimToggle = false;
            m_hoverThemeBtn = false;
            m_hoverSpeedIdx = -1;
            m_hoverLeftArrow = ptInRectF(x, y, GlassRenderer::leftArrowRect(pill));
            m_hoverRightArrow = ptInRectF(x, y, GlassRenderer::rightArrowRect(pill));

            float distLeft = x - pill.left;
            float distRight = pill.right - x;
            m_leftArrowSpring.target = m_hoverLeftArrow ? 1.0f : (distLeft < 78.0f ? 0.55f : 0.0f);
            m_rightArrowSpring.target = m_hoverRightArrow ? 1.0f : (distRight < 78.0f ? 0.55f : 0.0f);
        }
    } else {
        m_hoverSettings = m_hoverStop = m_hoverLeftArrow = m_hoverRightArrow = false;
        m_hoverAnimToggle = false;
        m_hoverThemeBtn = false;
        m_hoverSpeedIdx = -1;
        m_leftArrowSpring.target = 0.0f;
        m_rightArrowSpring.target = 0.0f;
    }

    bool changed = (prevS != m_hoverSettings || prevX != m_hoverStop ||
                    prevL != m_hoverLeftArrow || prevR != m_hoverRightArrow ||
                    prevTog != m_hoverAnimToggle || prevSpd != m_hoverSpeedIdx ||
                    prevTh != m_hoverThemeBtn);

    if (!m_settings.animationsEnabled) {
        bool arrowChanged = !m_leftArrowSpring.settled() || !m_rightArrowSpring.settled();
        m_leftArrowSpring.snap(m_leftArrowSpring.target);
        m_rightArrowSpring.snap(m_rightArrowSpring.target);
        if (changed || arrowChanged) {
            stepAndRender(0.0f);
        }
    } else if (changed || !m_leftArrowSpring.settled() || !m_rightArrowSpring.settled()) {
        m_animating = true;
    }
}

bool GlintApp::isAnimating() const {
    if (!m_settings.animationsEnabled) return false;
    if (m_phase == AnimPhase::EmergingDrop ||
        m_phase == AnimPhase::RetractingDrop ||
        m_phase == AnimPhase::SuckingIn) {
        return true;
    }
    if (!m_modules.empty() && m_modules[m_activeIdx] && m_modules[m_activeIdx]->isAnimating()) {
        return true;
    }
    return !m_widthSpring.settled() ||
           !m_heightSpring.settled() ||
           !m_topSpring.settled() ||
           !m_neckSpring.settled() ||
           !m_chromeOpacitySpring.settled() ||
           !m_leftArrowSpring.settled() ||
           !m_rightArrowSpring.settled() ||
           !m_slideSpring.settled() ||
           !m_tintProgressSpring.settled();
}

void GlintApp::updateClickRegion(const D2D1_RECT_F& pillDip, float neckFactor) {
    float flarePad = (neckFactor > 0.02f) ? (30.0f * neckFactor) : 2.0f;
    int l = std::max(0, static_cast<int>(std::floor((pillDip.left - flarePad) * m_dpiScale)));
    int t = (neckFactor > 0.02f) ? 0 : std::max(0, static_cast<int>(std::floor(pillDip.top * m_dpiScale)) - 2);
    int r = static_cast<int>(std::ceil((pillDip.right + flarePad) * m_dpiScale));
    int b = static_cast<int>(std::ceil(pillDip.bottom * m_dpiScale)) + 2;
    HRGN rgn = CreateRectRgn(l, t, std::max(l + 1, r), std::max(t + 1, b));
    SetWindowRgn(m_hwnd, rgn, FALSE);
}

void GlintApp::stepAndRender(float dt) {
    float simDt = m_settings.animationsEnabled ? (dt * m_settings.animationSpeed) : 0.0f;
    if (!m_modules.empty() && m_modules[m_activeIdx]) {
        m_modules[m_activeIdx]->stepAnimation(simDt);
    }
    if (simDt > 0.0f) {
        m_widthSpring.step(simDt);
        m_heightSpring.step(simDt);
        m_topSpring.step(simDt);
        m_neckSpring.step(simDt);
        m_chromeOpacitySpring.step(simDt);
        m_leftArrowSpring.step(simDt);
        m_rightArrowSpring.step(simDt);
        m_slideSpring.step(simDt);
        m_tintProgressSpring.step(simDt);

        if (m_phase == AnimPhase::EmergingDrop && m_heightSpring.value >= 46.0f) {
            enterOpenStage();
        } else if (m_phase == AnimPhase::RetractingDrop &&
                   m_topSpring.value <= 2.5f &&
                   m_widthSpring.value <= 175.0f) {
            m_phase = AnimPhase::SuckingIn;
            m_widthSpring.target = 68.0f;
            m_heightSpring.target = 0.0f;
            m_topSpring.target = 0.0f;
            m_neckSpring.target = 1.0f;
        }
    }

    D2D1_RECT_F pill = currentPillRect();
    float neck = std::clamp(m_neckSpring.value, 0.0f, 1.0f);
    updateClickRegion(pill, neck);

    const ITheme* activeTheme = m_themes.get(m_activeThemeIdx);

    FrameState fs{};
    fs.pillRect = pill;
    fs.cornerRadius = 24.0f;
    fs.neckFactor = neck;
    fs.tintColor = Oklab::lerp(m_prevTint, m_targetTint, m_tintProgressSpring.value);
    fs.musicPlaying = m_musicPlaying;
    fs.leftArrowAlpha = std::clamp(m_leftArrowSpring.value, 0.0f, 1.0f);
    fs.rightArrowAlpha = std::clamp(m_rightArrowSpring.value, 0.0f, 1.0f);
    fs.hoverSettings = m_hoverSettings;
    fs.hoverStop = m_hoverStop;
    fs.hoverLeftArrow = m_hoverLeftArrow;
    fs.hoverRightArrow = m_hoverRightArrow;
    fs.contentSlideX = m_slideSpring.value;
    fs.contentOpacity = std::clamp(1.0f - std::fabs(m_slideSpring.value) / 52.0f, 0.0f, 1.0f);
    fs.chromeOpacity = std::clamp(m_chromeOpacitySpring.value, 0.0f, 1.0f);
    fs.settingsOpen = m_settingsOpen;
    fs.animationsEnabled = m_settings.animationsEnabled;
    fs.animationSpeed = m_settings.animationSpeed;
    fs.hoverAnimToggle = m_hoverAnimToggle;
    fs.hoverSpeedIdx = m_hoverSpeedIdx;
    fs.hoverThemeBtn = m_hoverThemeBtn;
    fs.themeName = activeTheme ? activeTheme->displayName() : L"Frosted Glass";

    m_renderer.render(fs, m_modules[m_activeIdx].get(), activeTheme);

    if (m_phase == AnimPhase::SuckingIn && m_heightSpring.value <= 3.0f) {
        m_phase = AnimPhase::Hidden;
        m_animating = false;
        m_windowShown = false;
        m_modules[m_activeIdx]->onSleep();
        m_renderer.setVisible(false);
        ShowWindow(m_hwnd, SW_HIDE);
        KillTimer(m_hwnd, kIdleTimerId);
        updateTickTimer();
    } else if (!isAnimating()) {
        m_animating = false;
    }
}

int GlintApp::run() {
    MSG msg{};
    while (true) {
        if (m_animating && m_windowShown) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - m_lastFrameTime).count();
            m_lastFrameTime = now;
            stepAndRender(dt);
            DwmFlush();
        } else {
            BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    UnregisterHotKey(m_hwnd, kHotkeyId);
    if (m_oleInitialized) {
        OleUninitialize();
        m_oleInitialized = false;
    }
    return static_cast<int>(msg.wParam);
}

void GlintApp::onDragHover() {
    m_lastHoverTime = std::chrono::steady_clock::now();
}

bool GlintApp::onDropDataObject(IDataObject* dataObj) {
    m_lastHoverTime = std::chrono::steady_clock::now();
    if (!m_clipboardModule || !dataObj) return false;
    if (m_phase != AnimPhase::Open || m_settingsOpen) return false;
    if (m_modules.empty() || m_modules[m_activeIdx].get() != m_clipboardModule) return false;

    if (m_clipboardModule->handleDataObjectDrop(dataObj)) {
        if (m_settings.animationsEnabled) m_animating = true;
        else stepAndRender(0.0f);
        return true;
    }
    return false;
}

LRESULT CALLBACK GlintApp::mainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GlintApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<GlintApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<GlintApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handleMainMsg(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK GlintApp::stripWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GlintApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<GlintApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<GlintApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handleStripMsg(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT GlintApp::handleStripMsg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEMOVE:
        if (m_phase != AnimPhase::Open && m_phase != AnimPhase::EmergingDrop) {
            if (!m_hoverWakePending) {
                TRACKMOUSEEVENT tme{ sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                m_hoverWakePending = true;
                SetTimer(hwnd, kHoverWakeTimerId, kHoverWakeDelayMs, nullptr);
            }
        }
        return 0;

    case WM_MOUSELEAVE:
        if (m_hoverWakePending) {
            KillTimer(hwnd, kHoverWakeTimerId);
            m_hoverWakePending = false;
        }
        return 0;

    case WM_TIMER:
        if (wp == kHoverWakeTimerId) {
            KillTimer(hwnd, kHoverWakeTimerId);
            m_hoverWakePending = false;
            if (m_phase != AnimPhase::Open && m_phase != AnimPhase::EmergingDrop) {
                POINT pt{};
                RECT rc{};
                if (GetCursorPos(&pt) && GetWindowRect(hwnd, &rc) && PtInRect(&rc, pt)) {
                    showGlint(false);
                }
            }
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT GlintApp::handleMainMsg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == wakeMessageId()) {
        toggleGlint();
        return 0;
    }
    if (msg == kMsgControlsUpdated) {
        if (m_controlsModule) {
            bool changed = m_controlsModule->processPendingUpdates();
            syncActiveModuleSize();
            updateTickTimer();
            if (changed && m_windowShown && !m_animating) {
                stepAndRender(0.0f);
            }
        }
        return 0;
    }
    if (msg == kMsgSearchUpdated) {
        if (m_searchModule) {
            bool changed = m_searchModule->processPendingUpdates();
            if (changed && m_windowShown && !m_animating &&
                !m_modules.empty() && m_modules[m_activeIdx].get() == m_searchModule) {
                stepAndRender(0.0f);
            }
        }
        return 0;
    }
    switch (msg) {
    case WM_HOTKEY:
        if (wp == kHotkeyId) toggleGlint();
        return 0;

    case WM_TIMER:
        if (wp == kIdleTimerId) {
            updateHoverAndCursor(true);
        } else if (wp == kTickTimerId) {
            if (m_phase == AnimPhase::Open && !m_settingsOpen && m_modules[m_activeIdx]) {
                m_modules[m_activeIdx]->onTick();
                if (!m_animating && m_windowShown) {
                    stepAndRender(0.0f);
                }
            }
        }
        return 0;

    case WM_CLIPBOARDUPDATE:
        if (m_clipboardModule) {
            bool changed = m_clipboardModule->onClipboardUpdate();
            if (changed && m_windowShown && !m_animating &&
                !m_modules.empty() && m_modules[m_activeIdx].get() == m_clipboardModule) {
                stepAndRender(0.0f);
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        updateHoverAndCursor(false);
        if (m_phase == AnimPhase::Open && !m_settingsOpen && m_modules[m_activeIdx]) {
            float x = GET_X_LPARAM(lp) / m_dpiScale;
            float y = GET_Y_LPARAM(lp) / m_dpiScale;
            if (m_modules[m_activeIdx]->onMouseMove(x, y)) {
                if (m_draggingModule) {
                    m_lastHoverTime = std::chrono::steady_clock::now();
                }
                if (m_settings.animationsEnabled) m_animating = true;
                else stepAndRender(0.0f);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (m_draggingModule) {
            m_draggingModule = false;
            if (GetCapture() == m_hwnd) ReleaseCapture();
            if (m_phase == AnimPhase::Open && !m_settingsOpen && m_modules[m_activeIdx]) {
                float x = GET_X_LPARAM(lp) / m_dpiScale;
                float y = GET_Y_LPARAM(lp) / m_dpiScale;
                if (m_modules[m_activeIdx]->onMouseUp(x, y, false)) {
                    syncActiveModuleSize();
                    updateTickTimer();
                    if (m_settings.animationsEnabled) m_animating = true;
                    else stepAndRender(0.0f);
                }
            }
        }
        return 0;

    case WM_CAPTURECHANGED:
        m_draggingModule = false;
        return 0;

    case WM_MOUSEWHEEL: {
        short delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (delta != 0 && m_phase == AnimPhase::Open && !m_settingsOpen) {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(m_hwnd, &pt);
            float x = pt.x / m_dpiScale;
            float y = pt.y / m_dpiScale;
            if (m_modules[m_activeIdx] && m_modules[m_activeIdx]->onMouseWheel(x, y, delta)) {
                m_lastHoverTime = std::chrono::steady_clock::now();
                syncActiveModuleSize();
                updateTickTimer();
                if (m_settings.animationsEnabled) m_animating = true;
                else stepAndRender(0.0f);
            } else {
                switchModule(delta > 0 ? -1 : 1);
            }
        }
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (m_phase != AnimPhase::Open) return 0;

        float x = GET_X_LPARAM(lp) / m_dpiScale;
        float y = GET_Y_LPARAM(lp) / m_dpiScale;
        D2D1_RECT_F pill = currentPillRect();
        m_lastHoverTime = std::chrono::steady_clock::now();

        if (msg == WM_LBUTTONDOWN) {
            if (ptInRectF(x, y, GlassRenderer::stopButtonRect(pill))) {
                PostQuitMessage(0); // Complete shutdown (0 MB RAM for gaming)
                return 0;
            }
            if (ptInRectF(x, y, GlassRenderer::settingsButtonRect(pill))) {
                toggleSettings();
                return 0;
            }

            if (m_settingsOpen) {
                if (ptInRectF(x, y, GlassRenderer::animToggleRect(pill))) {
                    m_settings.animationsEnabled = !m_settings.animationsEnabled;
                    m_settings.save();
                    stepAndRender(0.0f);
                    return 0;
                }
                if (m_settings.animationsEnabled) {
                    for (int i = 0; i < 4; ++i) {
                        if (ptInRectF(x, y, GlassRenderer::speedPresetRect(pill, i))) {
                            m_settings.animationSpeed = GlintSettings::kSpeedPresets[i];
                            m_settings.save();
                            stepAndRender(0.0f);
                            return 0;
                        }
                    }
                }
                if (ptInRectF(x, y, GlassRenderer::themeSelectorRect(pill))) {
                    D2D1_RECT_F tr = GlassRenderer::themeSelectorRect(pill);
                    float mid = (tr.left + tr.right) * 0.5f;
                    cycleTheme(x < mid ? -1 : +1);
                    return 0;
                }
                return 0;
            }

            if (ptInRectF(x, y, GlassRenderer::leftArrowRect(pill))) {
                switchModule(-1);
                return 0;
            }
            if (ptInRectF(x, y, GlassRenderer::rightArrowRect(pill))) {
                switchModule(+1);
                return 0;
            }
        }

        if (!m_settingsOpen && m_modules[m_activeIdx]) {
            if (m_modules[m_activeIdx].get() == m_searchModule ||
                m_modules[m_activeIdx].get() == m_clipboardModule) {
                SetForegroundWindow(m_hwnd);
            }
            if (m_modules[m_activeIdx]->onMouseDown(x, y, msg == WM_RBUTTONDOWN)) {
                if (msg == WM_LBUTTONDOWN) {
                    m_draggingModule = true;
                    SetCapture(m_hwnd);
                }
                syncActiveModuleSize();
                updateTickTimer();
                if (m_settings.animationsEnabled) m_animating = true;
                else stepAndRender(0.0f);
            }
        }
        return 0;
    }

    case WM_CHAR:
        if (m_phase == AnimPhase::Open && !m_settingsOpen && m_modules[m_activeIdx]) {
            if (m_modules[m_activeIdx]->onChar(static_cast<wchar_t>(wp))) {
                m_lastHoverTime = std::chrono::steady_clock::now();
                if (m_settings.animationsEnabled) m_animating = true;
                else stepAndRender(0.0f);
                return 0;
            }
        }
        return 0;

    case WM_KEYDOWN:
        if (m_phase == AnimPhase::Open && !m_settingsOpen && m_modules[m_activeIdx]) {
            if (m_modules[m_activeIdx]->onKeyDown(wp)) {
                m_lastHoverTime = std::chrono::steady_clock::now();
                if (m_settings.animationsEnabled) m_animating = true;
                else stepAndRender(0.0f);
                return 0;
            }
        }
        if (wp == VK_ESCAPE) {
            if (m_settingsOpen) toggleSettings();
            else hideGlint();
        } else if (wp == VK_LEFT && m_phase == AnimPhase::Open && !m_settingsOpen) {
            switchModule(-1);
        } else if (wp == VK_RIGHT && m_phase == AnimPhase::Open && !m_settingsOpen) {
            switchModule(+1);
        }
        return 0;

    case WM_DESTROY:
        if (m_dropTarget) {
            RevokeDragDrop(m_hwnd);
            m_dropTarget = nullptr;
        }
        RemoveClipboardFormatListener(m_hwnd);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}