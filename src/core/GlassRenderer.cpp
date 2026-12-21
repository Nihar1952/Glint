#include "GlassRenderer.h"
#include "SettingsStore.h"
#include <d2d1effects.h>
#include <dwmapi.h>
#include <windows.graphics.effects.interop.h>
#include <windows.graphics.interop.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>

namespace {
constexpr DWORD kDwmwaUseHostBackdropBrush = 17;
constexpr float kPi = 3.1415926535f;
constexpr float kCircleKappa = 0.55228475f;

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

// Continuous C1 teardrop-to-pill path.
// neck = 1.0: concave liquid meniscus fused to y = 0 (top bezel).
// neck = 0.0: crisp floating rounded rectangle.
winrt::com_ptr<ID2D1PathGeometry> buildTeardropPath(
    ID2D1Factory* factory,
    const D2D1_RECT_F& rect,
    float cornerRadius,
    float neck,
    float scale,
    float inset = 0.0f
) {
    winrt::com_ptr<ID2D1PathGeometry> path;
    if (!factory || FAILED(factory->CreatePathGeometry(path.put()))) {
        return nullptr;
    }

    float n = std::clamp(neck, 0.0f, 1.0f);
    float L = rect.left + inset;
    float R = rect.right - inset;
    float T = std::max(0.0f, rect.top) + inset * (1.0f - n);
    float B = rect.bottom - inset;

    float W = std::max(2.0f, R - L);
    float H = std::max(2.0f, B - T);
    R = L + W;
    B = T + H;

    float r = std::min(cornerRadius, std::min(W, H) * 0.5f);
    float flare = 26.0f * std::min(1.0f, H / 40.0f);

    float topY0 = T;
    float topInset0 = r;
    float c2Inset0 = r * (1.0f - kCircleKappa);
    float yJoin0 = T + r;
    float c1Y0 = T + r * (1.0f - kCircleKappa);

    float topY1 = inset * 0.5f;
    float topInset1 = -flare;
    float c2Inset1 = -flare * 0.42f;
    float yJoin1 = std::min(B - r, std::max(T + r, 28.0f));
    float c1Y1 = topY1 + (yJoin1 - topY1) * 0.28f;

    float topY = lerpf(topY0, topY1, n);
    float topInset = lerpf(topInset0, topInset1, n);
    float c2Inset = lerpf(c2Inset0, c2Inset1, n);
    float yJoin = lerpf(yJoin0, yJoin1, n);
    float c1Y = lerpf(c1Y0, c1Y1, n);

    auto pt = [scale](float x, float y) -> D2D1_POINT_2F {
        return D2D1::Point2F(x * scale, y * scale);
    };

    winrt::com_ptr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(sink.put()))) {
        return nullptr;
    }

    sink->BeginFigure(pt(L + topInset, topY), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(pt(R - topInset, topY));

    sink->AddBezier(D2D1::BezierSegment(
        pt(R - c2Inset, topY),
        pt(R, c1Y),
        pt(R, yJoin)
    ));

    sink->AddLine(pt(R, B - r));
    sink->AddArc(D2D1::ArcSegment(
        pt(R - r, B),
        D2D1::SizeF(r * scale, r * scale),
        0.0f,
        D2D1_SWEEP_DIRECTION_CLOCKWISE,
        D2D1_ARC_SIZE_SMALL
    ));

    sink->AddLine(pt(L + r, B));
    sink->AddArc(D2D1::ArcSegment(
        pt(L, B - r),
        D2D1::SizeF(r * scale, r * scale),
        0.0f,
        D2D1_SWEEP_DIRECTION_CLOCKWISE,
        D2D1_ARC_SIZE_SMALL
    ));

    sink->AddLine(pt(L, yJoin));
    sink->AddBezier(D2D1::BezierSegment(
        pt(L, c1Y),
        pt(L + c2Inset, topY),
        pt(L + topInset, topY)
    ));

    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    return path;
}

// Exposes the live teardrop path to Windows.UI.Composition so the blur clips smoothly to it
class TeardropGeometrySource : public winrt::implements<
    TeardropGeometrySource,
    winrt::Windows::Graphics::IGeometrySource2D,
    ABI::Windows::Graphics::IGeometrySource2DInterop> {
public:
    TeardropGeometrySource(
        winrt::com_ptr<ID2D1Factory1> fallbackFactory,
        const D2D1_RECT_F& rect,
        float cornerRadius,
        float neck,
        float scale
    )
        : m_fallbackFactory(std::move(fallbackFactory)),
          m_rect(rect),
          m_cornerRadius(cornerRadius),
          m_neck(neck),
          m_scale(scale) {}

    HRESULT STDMETHODCALLTYPE GetGeometry(ID2D1Geometry** value) noexcept override {
        return TryGetGeometryUsingFactory(m_fallbackFactory.get(), value);
    }

    HRESULT STDMETHODCALLTYPE TryGetGeometryUsingFactory(
        ID2D1Factory* factory, ID2D1Geometry** value) noexcept override {
        if (!value) return E_INVALIDARG;
        *value = nullptr;
        ID2D1Factory* targetFactory = factory ? factory : m_fallbackFactory.get();
        auto geo = buildTeardropPath(targetFactory, m_rect, m_cornerRadius, m_neck, m_scale, 0.0f);
        if (!geo) return E_FAIL;
        *value = geo.detach();
        return S_OK;
    }

private:
    winrt::com_ptr<ID2D1Factory1> m_fallbackFactory;
    D2D1_RECT_F m_rect;
    float m_cornerRadius;
    float m_neck;
    float m_scale;
};

// Zero-dependency D2D Gaussian Blur wrapper over HostBackdropBrush for Samsung-style frosted glass
class GaussianBlurEffect : public winrt::implements<
    GaussianBlurEffect,
    winrt::Windows::Graphics::Effects::IGraphicsEffect,
    winrt::Windows::Graphics::Effects::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    explicit GaussianBlurEffect(float blurAmount) : m_blurAmount(blurAmount) {}

    winrt::hstring Name() const { return m_name; }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1GaussianBlur;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name,
        UINT* index,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (!name || !index || !mapping) return E_INVALIDARG;
        if (_wcsicmp(name, L"BlurAmount") == 0) {
            *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
            *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_INVALIDARG;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(
        UINT index,
        ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_INVALIDARG;
        *value = nullptr;
        try {
            winrt::Windows::Foundation::IInspectable prop{ nullptr };
            switch (index) {
            case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION:
                prop = winrt::Windows::Foundation::PropertyValue::CreateSingle(m_blurAmount);
                break;
            case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION:
                prop = winrt::Windows::Foundation::PropertyValue::CreateUInt32(
                    static_cast<uint32_t>(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED));
                break;
            case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE:
                prop = winrt::Windows::Foundation::PropertyValue::CreateUInt32(
                    static_cast<uint32_t>(D2D1_BORDER_MODE_HARD));
                break;
            default:
                return E_INVALIDARG;
            }
            *value = prop.as<ABI::Windows::Foundation::IPropertyValue>().detach();
            return S_OK;
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSource(
        UINT index,
        ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (!source || index != 0) return E_INVALIDARG;
        *source = m_source.as<ABI::Windows::Graphics::Effects::IGraphicsEffectSource>().detach();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

private:
    winrt::hstring m_name{ L"GlintBlur" };
    float m_blurAmount = 22.0f;
    winrt::Windows::UI::Composition::CompositionEffectSourceParameter m_source{ L"Source" };
};
} // namespace

bool GlassRenderer::initialize(HWND hwnd, UINT canvasWidthPx, UINT canvasHeightPx, float dpi) {
    m_dpi = dpi;
    m_dpiScale = dpi / 96.0f;

    // Enable HostBackdropBrush on Windows 11 Build 22000+
    BOOL enableHostBackdrop = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseHostBackdropBrush, &enableHostBackdrop, sizeof(enableHostBackdrop));

    DispatcherQueueOptions dqOpts{};
    dqOpts.dwSize = sizeof(DispatcherQueueOptions);
    dqOpts.threadType = DQTYPE_THREAD_CURRENT;
    dqOpts.apartmentType = DQTAT_COM_NONE;
    if (FAILED(CreateDispatcherQueueController(
            dqOpts,
            reinterpret_cast<ABI::Windows::System::IDispatcherQueueController**>(
                winrt::put_abi(m_dqController))))) {
        return false;
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            m_d3dDevice.put(), nullptr, nullptr))) {
        return false;
    }

    auto dxgiDevice = m_d3dDevice.as<IDXGIDevice>();
    winrt::com_ptr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(adapter.put());
    winrt::com_ptr<IDXGIFactory2> dxgiFactory;
    adapter->GetParent(IID_PPV_ARGS(dxgiFactory.put()));

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = canvasWidthPx;
    scDesc.Height = canvasHeightPx;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(dxgiFactory->CreateSwapChainForComposition(
            m_d3dDevice.get(), &scDesc, nullptr, m_swapChain.put()))) {
        return false;
    }

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2dFactory.put()))) {
        return false;
    }
    if (FAILED(m_d2dFactory->CreateDevice(dxgiDevice.get(), m_d2dDevice.put()))) {
        return false;
    }
    if (FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_d2dContext.put()))) {
        return false;
    }

    winrt::com_ptr<IDXGISurface> backBuffer;
    m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put()));

    D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        m_dpi, m_dpi
    );
    if (FAILED(m_d2dContext->CreateBitmapFromDxgiSurface(backBuffer.get(), &bmpProps, m_targetBitmap.put()))) {
        return false;
    }
    m_d2dContext->SetTarget(m_targetBitmap.get());
    m_d2dContext->SetDpi(m_dpi, m_dpi);

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(m_dwrite.put())))) {
        return false;
    }
    m_dwrite->CreateTextFormat(
        L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        14.0f, L"en-us", m_titleFormat.put()
    );
    m_titleFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_titleFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    m_dwrite->CreateTextFormat(
        L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        13.0f, L"en-us", m_labelFormat.put()
    );
    m_labelFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    m_labelFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    m_dwrite->CreateTextFormat(
        L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        11.5f, L"en-us", m_smallFormat.put()
    );
    m_smallFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_smallFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    m_dwrite->CreateTextFormat(
        L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        11.0f, L"en-us", m_noticeFormat.put()
    );
    m_noticeFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_noticeFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    m_compositor = winrt::Windows::UI::Composition::Compositor();
    auto desktopInterop = m_compositor.as<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();
    if (FAILED(desktopInterop->CreateDesktopWindowTarget(
            hwnd, TRUE,
            reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(
                winrt::put_abi(m_target))))) {
        return false;
    }

    m_rootVisual = m_compositor.CreateContainerVisual();
    m_rootVisual.RelativeSizeAdjustment({ 1.0f, 1.0f });
    m_target.Root(m_rootVisual);

    m_backdropVisual = m_compositor.CreateSpriteVisual();
    m_backdropVisual.RelativeSizeAdjustment({ 1.0f, 1.0f });
    try {
        auto blurEffect = winrt::make<GaussianBlurEffect>(22.0f);
        auto effectFactory = m_compositor.CreateEffectFactory(blurEffect);
        auto blurBrush = effectFactory.CreateBrush();
        blurBrush.SetSourceParameter(L"Source", m_compositor.CreateHostBackdropBrush());
        m_backdropVisual.Brush(blurBrush);
    } catch (...) {
        m_backdropVisual.Brush(m_compositor.CreateHostBackdropBrush());
    }
    m_backdropPathGeo = m_compositor.CreatePathGeometry();
    m_backdropVisual.Clip(m_compositor.CreateGeometricClip(m_backdropPathGeo));
    m_rootVisual.Children().InsertAtBottom(m_backdropVisual);

    auto compInterop = m_compositor.as<ABI::Windows::UI::Composition::ICompositorInterop>();
    winrt::Windows::UI::Composition::ICompositionSurface surface{ nullptr };
    if (FAILED(compInterop->CreateCompositionSurfaceForSwapChain(
            m_swapChain.get(),
            reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(
                winrt::put_abi(surface))))) {
        return false;
    }
    auto surfaceBrush = m_compositor.CreateSurfaceBrush(surface);
    surfaceBrush.Stretch(winrt::Windows::UI::Composition::CompositionStretch::None);
    surfaceBrush.HorizontalAlignmentRatio(0.0f);
    surfaceBrush.VerticalAlignmentRatio(0.0f);

    m_foregroundVisual = m_compositor.CreateSpriteVisual();
    m_foregroundVisual.RelativeSizeAdjustment({ 1.0f, 1.0f });
    m_foregroundVisual.Brush(surfaceBrush);
    m_rootVisual.Children().InsertAtTop(m_foregroundVisual);

    return true;
}

void GlassRenderer::setVisible(bool visible) {
    if (m_rootVisual) {
        m_rootVisual.IsVisible(visible);
    }
}

D2D1_RECT_F GlassRenderer::settingsButtonRect(const D2D1_RECT_F& p) {
    return D2D1::RectF(p.right - 66.0f, p.top + 10.0f, p.right - 40.0f, p.top + 36.0f);
}

D2D1_RECT_F GlassRenderer::stopButtonRect(const D2D1_RECT_F& p) {
    return D2D1::RectF(p.right - 36.0f, p.top + 10.0f, p.right - 10.0f, p.top + 36.0f);
}

D2D1_RECT_F GlassRenderer::leftArrowRect(const D2D1_RECT_F& p) {
    float cy = (p.top + p.bottom) * 0.5f + 12.0f;
    return D2D1::RectF(p.left + 4.0f, cy - 26.0f, p.left + 32.0f, cy + 26.0f);
}

D2D1_RECT_F GlassRenderer::rightArrowRect(const D2D1_RECT_F& p) {
    float cy = (p.top + p.bottom) * 0.5f + 12.0f;
    return D2D1::RectF(p.right - 32.0f, cy - 26.0f, p.right - 4.0f, cy + 26.0f);
}

D2D1_RECT_F GlassRenderer::contentAreaRect(const D2D1_RECT_F& p) {
    return D2D1::RectF(p.left + 36.0f, p.top + 42.0f, p.right - 36.0f, p.bottom - 14.0f);
}

D2D1_RECT_F GlassRenderer::animToggleRect(const D2D1_RECT_F& p) {
    D2D1_RECT_F c = contentAreaRect(p);
    return D2D1::RectF(c.right - 56.0f, c.top + 12.0f, c.right - 12.0f, c.top + 36.0f);
}

D2D1_RECT_F GlassRenderer::speedPresetRect(const D2D1_RECT_F& p, int index) {
    D2D1_RECT_F c = contentAreaRect(p);
    constexpr float btnW = 46.0f;
    constexpr float gap = 6.0f;
    float totalW = 4.0f * btnW + 3.0f * gap;
    float startX = c.right - 12.0f - totalW;
    float x = startX + index * (btnW + gap);
    return D2D1::RectF(x, c.top + 61.0f, x + btnW, c.top + 87.0f);
}

D2D1_RECT_F GlassRenderer::themeSelectorRect(const D2D1_RECT_F& p) {
    D2D1_RECT_F c = contentAreaRect(p);
    return D2D1::RectF(c.right - 156.0f, c.top + 111.0f, c.right - 12.0f, c.top + 137.0f);
}

void GlassRenderer::render(const FrameState& state, IModule* activeModule, const ITheme* theme) {
    const auto& p = state.pillRect;
    float w = std::max(1.0f, p.right - p.left);
    float h = std::max(1.0f, p.bottom - p.top);

    bool useBlur = theme ? theme->usesBackdropBlur() : true;
    m_backdropVisual.IsVisible(useBlur);
    if (useBlur) {
        auto clipSource = winrt::make<TeardropGeometrySource>(
            m_d2dFactory, p, state.cornerRadius, state.neckFactor, m_dpiScale);
        m_backdropPathGeo.Path(winrt::Windows::UI::Composition::CompositionPath(clipSource));
    }

    auto fillPath = buildTeardropPath(m_d2dFactory.get(), p, state.cornerRadius, state.neckFactor, 1.0f, 0.0f);
    auto borderPath = buildTeardropPath(m_d2dFactory.get(), p, state.cornerRadius, state.neckFactor, 1.0f, 0.5f);

    m_d2dContext->BeginDraw();
    m_d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));

    if (fillPath && h > 2.5f && theme) {
        ThemeContext tctx{};
        tctx.dc = m_d2dContext.get();
        tctx.fillPath = fillPath.get();
        tctx.borderPath = borderPath.get();
        tctx.pillRect = p;
        tctx.tintColor = state.tintColor;
        tctx.musicPlaying = state.musicPlaying;
        theme->renderSurface(tctx);
    }

    float chromeAlpha = std::clamp(state.chromeOpacity, 0.0f, 1.0f);
    if (chromeAlpha > 0.02f && w > 190.0f && h > 56.0f) {
        const wchar_t* heading = state.settingsOpen
            ? L"Settings"
            : (activeModule ? activeModule->title() : L"Glint");
        D2D1_RECT_F titleRect = D2D1::RectF(p.left + 72.0f, p.top + 8.0f, p.right - 72.0f, p.top + 36.0f);
        winrt::com_ptr<ID2D1SolidColorBrush> titleBrush;
        m_d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(0.97f, 0.98f, 1.0f, 0.94f * chromeAlpha), titleBrush.put());
        m_d2dContext->DrawTextW(
            heading, static_cast<UINT32>(std::wcslen(heading)),
            m_titleFormat.get(), titleRect, titleBrush.get()
        );

        drawGearIcon(settingsButtonRect(p), state.hoverSettings || state.settingsOpen, chromeAlpha);
        drawStopIcon(stopButtonRect(p), state.hoverStop, chromeAlpha);

        if (!state.settingsOpen) {
            if (state.leftArrowAlpha * chromeAlpha > 0.01f) {
                drawChevron(leftArrowRect(p), true, state.leftArrowAlpha * chromeAlpha, state.hoverLeftArrow);
            }
            if (state.rightArrowAlpha * chromeAlpha > 0.01f) {
                drawChevron(rightArrowRect(p), false, state.rightArrowAlpha * chromeAlpha, state.hoverRightArrow);
            }
        }

        float bodyAlpha = std::clamp(state.contentOpacity * chromeAlpha, 0.0f, 1.0f);
        if (bodyAlpha > 0.02f && h > 72.0f) {
            D2D1_RECT_F contentRect = contentAreaRect(p);
            m_d2dContext->PushAxisAlignedClip(
                D2D1::RectF(p.left + 8.0f, p.top + 38.0f, p.right - 8.0f, p.bottom - 8.0f),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
            );

            if (state.settingsOpen) {
                drawSettingsView(state, bodyAlpha);
            } else if (activeModule) {
                D2D1_RECT_F shifted = D2D1::RectF(
                    contentRect.left + state.contentSlideX,
                    contentRect.top,
                    contentRect.right + state.contentSlideX,
                    contentRect.bottom
                );
                activeModule->render(m_d2dContext.get(), m_dwrite.get(), shifted, bodyAlpha);
            }

            m_d2dContext->PopAxisAlignedClip();
        }
    }

    m_d2dContext->EndDraw();
    m_swapChain->Present(0, 0);
}

void GlassRenderer::drawSettingsView(const FrameState& state, float alpha) {
    const auto& p = state.pillRect;
    D2D1_RECT_F c = contentAreaRect(p);

    winrt::com_ptr<ID2D1SolidColorBrush> rowBg;
    m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.07f * alpha), rowBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> labelBrush;
    m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.92f * alpha), labelBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> dimLabelBrush;
    m_d2dContext->CreateSolidColorBrush(
        D2D1::ColorF(0.96f, 0.97f, 1.0f, (state.animationsEnabled ? 0.92f : 0.38f) * alpha),
        dimLabelBrush.put()
    );
    winrt::com_ptr<ID2D1SolidColorBrush> mutedBrush;
    m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.80f, 0.84f, 0.92f, 0.58f * alpha), mutedBrush.put());

    // Row 1: Animations On/Off toggle
    D2D1_RECT_F row1 = D2D1::RectF(c.left, c.top + 2.0f, c.right, c.top + 46.0f);
    m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(row1, 12.0f, 12.0f), rowBg.get());
    D2D1_RECT_F lbl1 = D2D1::RectF(row1.left + 14.0f, row1.top, row1.right - 72.0f, row1.bottom);
    const wchar_t* animTxt = L"Animations";
    m_d2dContext->DrawTextW(animTxt, static_cast<UINT32>(std::wcslen(animTxt)),
                            m_labelFormat.get(), lbl1, labelBrush.get());

    D2D1_RECT_F tog = animToggleRect(p);
    winrt::com_ptr<ID2D1SolidColorBrush> trackBrush;
    if (state.animationsEnabled) {
        m_d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(0.23f, 0.51f, 0.96f, (state.hoverAnimToggle ? 1.0f : 0.88f) * alpha),
            trackBrush.put()
        );
    } else {
        m_d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, (state.hoverAnimToggle ? 0.28f : 0.18f) * alpha),
            trackBrush.put()
        );
    }
    m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(tog, 12.0f, 12.0f), trackBrush.get());

    float knobX = state.animationsEnabled ? (tog.right - 12.0f) : (tog.left + 12.0f);
    float knobY = (tog.top + tog.bottom) * 0.5f;
    winrt::com_ptr<ID2D1SolidColorBrush> knobBrush;
    m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f * alpha), knobBrush.put());
    m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, knobY), 9.0f, 9.0f), knobBrush.get());

    // Row 2: Animation Speed presets
    D2D1_RECT_F row2 = D2D1::RectF(c.left, c.top + 52.0f, c.right, c.top + 96.0f);
    m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(row2, 12.0f, 12.0f), rowBg.get());
    D2D1_RECT_F lbl2 = D2D1::RectF(row2.left + 14.0f, row2.top, row2.left + 150.0f, row2.bottom);
    const wchar_t* speedTxt = L"Animation Speed";
    m_d2dContext->DrawTextW(speedTxt, static_cast<UINT32>(std::wcslen(speedTxt)),
                            m_labelFormat.get(), lbl2, dimLabelBrush.get());

    static constexpr const wchar_t* kSpeedLabels[4] = { L"0.6×", L"1.0×", L"1.5×", L"2.0×" };
    float speedOpacity = state.animationsEnabled ? alpha : (alpha * 0.35f);

    for (int i = 0; i < 4; ++i) {
        D2D1_RECT_F br = speedPresetRect(p, i);
        bool selected = std::fabs(state.animationSpeed - GlintSettings::kSpeedPresets[i]) < 0.05f;
        bool hovered = state.animationsEnabled && (state.hoverSpeedIdx == i);

        winrt::com_ptr<ID2D1SolidColorBrush> btnBg;
        if (selected) {
            m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.23f, 0.51f, 0.96f, 0.92f * speedOpacity), btnBg.put());
        } else {
            m_d2dContext->CreateSolidColorBrush(
                D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered ? 0.22f : 0.10f) * speedOpacity), btnBg.put());
        }
        m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(br, 8.0f, 8.0f), btnBg.get());

        winrt::com_ptr<ID2D1SolidColorBrush> txtBrush;
        m_d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, (selected ? 1.0f : 0.80f) * speedOpacity), txtBrush.put());
        m_d2dContext->DrawTextW(
            kSpeedLabels[i], static_cast<UINT32>(std::wcslen(kSpeedLabels[i])),
            m_smallFormat.get(), br, txtBrush.get()
        );
    }

    // Row 3: Design / Theme cycler
    D2D1_RECT_F row3 = D2D1::RectF(c.left, c.top + 102.0f, c.right, c.top + 146.0f);
    m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(row3, 12.0f, 12.0f), rowBg.get());
    D2D1_RECT_F lbl3 = D2D1::RectF(row3.left + 14.0f, row3.top, row3.left + 150.0f, row3.bottom);
    const wchar_t* designTxt = L"Design";
    m_d2dContext->DrawTextW(designTxt, static_cast<UINT32>(std::wcslen(designTxt)),
                            m_labelFormat.get(), lbl3, labelBrush.get());

    D2D1_RECT_F tbtn = themeSelectorRect(p);
    winrt::com_ptr<ID2D1SolidColorBrush> tbg;
    m_d2dContext->CreateSolidColorBrush(
        D2D1::ColorF(1.0f, 1.0f, 1.0f, (state.hoverThemeBtn ? 0.22f : 0.12f) * alpha), tbg.put());
    m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(tbtn, 9.0f, 9.0f), tbg.get());

    std::wstring themeLabel = std::wstring(L"‹  ") + (state.themeName ? state.themeName : L"Default") + L"  ›";
    winrt::com_ptr<ID2D1SolidColorBrush> ttxt;
    m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.94f * alpha), ttxt.put());
    m_d2dContext->DrawTextW(themeLabel.c_str(), static_cast<UINT32>(themeLabel.size()),
                            m_smallFormat.get(), tbtn, ttxt.get());

    // Footer
    D2D1_RECT_F footer = D2D1::RectF(c.left, c.top + 154.0f, c.right, c.bottom);
    const wchar_t* note = L"Saved to settings.ini  •  Click Design to cycle themes";
    m_d2dContext->DrawTextW(note, static_cast<UINT32>(std::wcslen(note)),
                            m_noticeFormat.get(), footer, mutedBrush.get());
}

void GlassRenderer::drawGearIcon(const D2D1_RECT_F& r, bool hovered, float alpha) {
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;

    if (hovered) {
        winrt::com_ptr<ID2D1SolidColorBrush> bg;
        m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * alpha), bg.put());
        m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), bg.get());
    }

    winrt::com_ptr<ID2D1SolidColorBrush> stroke;
    m_d2dContext->CreateSolidColorBrush(
        D2D1::ColorF(0.95f, 0.96f, 1.0f, (hovered ? 0.95f : 0.45f) * alpha), stroke.put());

    m_d2dContext->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 4.0f, 4.0f), stroke.get(), 1.4f);
    for (int i = 0; i < 8; ++i) {
        float ang = i * (kPi * 0.25f);
        float c = std::cos(ang), s = std::sin(ang);
        m_d2dContext->DrawLine(
            D2D1::Point2F(cx + c * 5.0f, cy + s * 5.0f),
            D2D1::Point2F(cx + c * 7.2f, cy + s * 7.2f),
            stroke.get(), 1.5f
        );
    }
}

void GlassRenderer::drawStopIcon(const D2D1_RECT_F& r, bool hovered, float alpha) {
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;

    if (hovered) {
        winrt::com_ptr<ID2D1SolidColorBrush> bg;
        m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.94f, 0.27f, 0.27f, 0.35f * alpha), bg.put());
        m_d2dContext->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), bg.get());
    }

    winrt::com_ptr<ID2D1SolidColorBrush> stroke;
    m_d2dContext->CreateSolidColorBrush(
        hovered
            ? D2D1::ColorF(1.0f, 0.48f, 0.48f, alpha)
            : D2D1::ColorF(0.95f, 0.96f, 1.0f, 0.45f * alpha),
        stroke.put()
    );

    winrt::com_ptr<ID2D1PathGeometry> arc;
    m_d2dFactory->CreatePathGeometry(arc.put());
    winrt::com_ptr<ID2D1GeometrySink> sink;
    arc->Open(sink.put());
    float rad = 5.6f;
    float a0 = -kPi * 0.5f + 0.55f;
    float a1 = -kPi * 0.5f - 0.55f + 2.0f * kPi;
    sink->BeginFigure(D2D1::Point2F(cx + std::cos(a0) * rad, cy + std::sin(a0) * rad), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(cx + std::cos(a1) * rad, cy + std::sin(a1) * rad),
        D2D1::SizeF(rad, rad), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();

    m_d2dContext->DrawGeometry(arc.get(), stroke.get(), 1.6f);
    m_d2dContext->DrawLine(D2D1::Point2F(cx, cy - 7.5f), D2D1::Point2F(cx, cy - 1.5f), stroke.get(), 1.6f);
}

void GlassRenderer::drawChevron(const D2D1_RECT_F& r, bool left, float alpha, bool hovered) {
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float dx = left ? 4.5f : -4.5f;

    winrt::com_ptr<ID2D1SolidColorBrush> brush;
    m_d2dContext->CreateSolidColorBrush(
        D2D1::ColorF(1.0f, 1.0f, 1.0f, std::clamp(alpha * (hovered ? 1.0f : 0.78f), 0.0f, 1.0f)),
        brush.put()
    );

    D2D1_POINT_2F tip = D2D1::Point2F(cx - dx * 0.5f, cy);
    D2D1_POINT_2F top = D2D1::Point2F(cx + dx * 0.5f, cy - 7.0f);
    D2D1_POINT_2F bot = D2D1::Point2F(cx + dx * 0.5f, cy + 7.0f);
    m_d2dContext->DrawLine(top, tip, brush.get(), 2.0f);
    m_d2dContext->DrawLine(tip, bot, brush.get(), 2.0f);
}