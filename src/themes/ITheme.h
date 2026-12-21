#pragma once
#include <d2d1_1.h>

struct ThemeContext {
    ID2D1DeviceContext* dc = nullptr;
    ID2D1Geometry* fillPath = nullptr;
    ID2D1Geometry* borderPath = nullptr;
    D2D1_RECT_F pillRect{};
    D2D1_COLOR_F tintColor{};
    bool musicPlaying = false;
};

class ITheme {
public:
    virtual ~ITheme() = default;

    virtual const wchar_t* id() const = 0;
    virtual const wchar_t* displayName() const = 0;
    virtual bool usesBackdropBlur() const = 0;
    virtual void renderSurface(const ThemeContext& ctx) const = 0;
};