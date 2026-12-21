#pragma once
#include <unknwn.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <DispatcherQueue.h>
#include <windows.ui.composition.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

#include "themes/ITheme.h"
#include "modules/IModule.h"

struct FrameState {
    D2D1_RECT_F pillRect{};
    float cornerRadius = 24.0f;
    float neckFactor = 0.0f;    // 1.0 = bezel-fused teardrop, 0.0 = floating rounded pill
    D2D1_COLOR_F tintColor{};
    bool musicPlaying = false;  // Wired to live Windows SMTC in Phase 2
    float leftArrowAlpha = 0.0f;
    float rightArrowAlpha = 0.0f;
    bool hoverSettings = false;
    bool hoverStop = false;
    bool hoverLeftArrow = false;
    bool hoverRightArrow = false;
    float contentSlideX = 0.0f;
    float contentOpacity = 1.0f;
    float chromeOpacity = 1.0f;

    // Live Settings panel state
    bool settingsOpen = false;
    bool animationsEnabled = true;
    float animationSpeed = 1.0f;
    bool hoverAnimToggle = false;
    int hoverSpeedIdx = -1;
    bool hoverThemeBtn = false;
    const wchar_t* themeName = L"Frosted Glass";
};

class GlassRenderer {
public:
    bool initialize(HWND hwnd, UINT canvasWidthPx, UINT canvasHeightPx, float dpi);
    void render(const FrameState& state, IModule* activeModule, const ITheme* theme);
    void setVisible(bool visible);

    // Hit-test helpers in DIP coordinates
    static D2D1_RECT_F settingsButtonRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F stopButtonRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F leftArrowRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F rightArrowRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F contentAreaRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F animToggleRect(const D2D1_RECT_F& pill);
    static D2D1_RECT_F speedPresetRect(const D2D1_RECT_F& pill, int index);
    static D2D1_RECT_F themeSelectorRect(const D2D1_RECT_F& pill);

private:
    void drawGearIcon(const D2D1_RECT_F& r, bool hovered, float alpha);
    void drawStopIcon(const D2D1_RECT_F& r, bool hovered, float alpha);
    void drawChevron(const D2D1_RECT_F& r, bool left, float alpha, bool hovered);
    void drawSettingsView(const FrameState& state, float alpha);

    float m_dpi = 96.0f;
    float m_dpiScale = 1.0f;

    winrt::Windows::System::DispatcherQueueController m_dqController{ nullptr };
    winrt::Windows::UI::Composition::Compositor m_compositor{ nullptr };
    winrt::Windows::UI::Composition::Desktop::DesktopWindowTarget m_target{ nullptr };
    winrt::Windows::UI::Composition::ContainerVisual m_rootVisual{ nullptr };
    winrt::Windows::UI::Composition::SpriteVisual m_backdropVisual{ nullptr };
    winrt::Windows::UI::Composition::SpriteVisual m_foregroundVisual{ nullptr };
    winrt::Windows::UI::Composition::CompositionPathGeometry m_backdropPathGeo{ nullptr };

    winrt::com_ptr<ID3D11Device> m_d3dDevice;
    winrt::com_ptr<IDXGISwapChain1> m_swapChain;
    winrt::com_ptr<ID2D1Factory1> m_d2dFactory;
    winrt::com_ptr<ID2D1Device> m_d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext> m_d2dContext;
    winrt::com_ptr<ID2D1Bitmap1> m_targetBitmap;
    winrt::com_ptr<IDWriteFactory> m_dwrite;
    winrt::com_ptr<IDWriteTextFormat> m_titleFormat;
    winrt::com_ptr<IDWriteTextFormat> m_labelFormat;
    winrt::com_ptr<IDWriteTextFormat> m_smallFormat;
    winrt::com_ptr<IDWriteTextFormat> m_noticeFormat;
};