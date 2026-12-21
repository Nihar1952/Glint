#pragma once
#include <d2d1_1.h>
#include <dwrite.h>

class IModule {
public:
    static constexpr D2D1_COLOR_F kUnifiedAccentTint = { 0.58f, 0.30f, 0.92f, 1.0f };

    virtual ~IModule() = default;

    virtual const wchar_t* id() const = 0;
    virtual const wchar_t* title() const = 0;
    virtual D2D1_SIZE_F preferredSize() const = 0;
    virtual D2D1_COLOR_F accentTint() const { return kUnifiedAccentTint; }

    virtual bool wantsResize() const { return false; }
    virtual void onTick() {}
    virtual void stepAnimation(float /*simDt*/) {}
    virtual bool isAnimating() const { return false; }

    // Sleep/Wake lifecycle keeps hidden or inactive modules at 0% CPU
    virtual void onWake() {}
    virtual void onSleep() {}

    virtual void render(
        ID2D1DeviceContext* dc,
        IDWriteFactory* dwrite,
        const D2D1_RECT_F& contentRect,
        float opacity
    ) = 0;

    virtual bool onMouseDown(float /*x*/, float /*y*/, bool /*rightButton*/) { return false; }
    virtual bool onMouseMove(float /*x*/, float /*y*/) { return false; }
    virtual bool onMouseUp(float /*x*/, float /*y*/, bool /*rightButton*/ = false) { return false; }
    virtual bool onMouseWheel(float /*x*/, float /*y*/, int /*delta*/) { return false; }
    virtual bool onChar(wchar_t /*ch*/) { return false; }
    virtual bool onKeyDown(WPARAM /*vk*/) { return false; }
};