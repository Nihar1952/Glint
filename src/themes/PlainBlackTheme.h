#pragma once
#include <unknwn.h>
#include <winrt/base.h>
#include "ITheme.h"

class PlainBlackTheme final : public ITheme {
public:
    const wchar_t* id() const override { return L"plain_black"; }
    const wchar_t* displayName() const override { return L"Plain Black"; }
    bool usesBackdropBlur() const override { return false; }

    void renderSurface(const ThemeContext& ctx) const override {
        auto* dc = ctx.dc;
        const auto& p = ctx.pillRect;

        // Pure OLED-style matte black body
        winrt::com_ptr<ID2D1SolidColorBrush> blackBase;
        dc->CreateSolidColorBrush(D2D1::ColorF(0.025f, 0.025f, 0.032f, 0.985f), blackBase.put());
        dc->FillGeometry(ctx.fillPath, blackBase.get());

        // Album-cover ambient glow ONLY while music is playing
        if (ctx.musicPlaying) {
            D2D1_GRADIENT_STOP stops[2] = {
                { 0.0f, D2D1::ColorF(ctx.tintColor.r, ctx.tintColor.g, ctx.tintColor.b, 0.34f) },
                { 1.0f, D2D1::ColorF(ctx.tintColor.r * 0.25f, ctx.tintColor.g * 0.25f, ctx.tintColor.b * 0.25f, 0.04f) }
            };
            winrt::com_ptr<ID2D1GradientStopCollection> stopCol;
            dc->CreateGradientStopCollection(stops, 2, stopCol.put());
            winrt::com_ptr<ID2D1LinearGradientBrush> glowBrush;
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(p.left, p.top), D2D1::Point2F(p.right, p.bottom)),
                stopCol.get(), glowBrush.put()
            );
            dc->FillGeometry(ctx.fillPath, glowBrush.get());
        }

        // Subtle border: neutral dark when idle, softly album-tinted when music plays
        if (ctx.borderPath) {
            D2D1_COLOR_F rim = ctx.musicPlaying
                ? D2D1::ColorF(ctx.tintColor.r, ctx.tintColor.g, ctx.tintColor.b, 0.42f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f);
            winrt::com_ptr<ID2D1SolidColorBrush> borderBrush;
            dc->CreateSolidColorBrush(rim, borderBrush.put());
            dc->DrawGeometry(ctx.borderPath, borderBrush.get(), 1.0f);
        }
    }
};