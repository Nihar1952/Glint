#pragma once
#include <unknwn.h>
#include <winrt/base.h>
#include "ITheme.h"

class FrostedGlassTheme final : public ITheme {
public:
    const wchar_t* id() const override { return L"frosted_glass"; }
    const wchar_t* displayName() const override { return L"Frosted Glass"; }
    bool usesBackdropBlur() const override { return true; }

    void renderSurface(const ThemeContext& ctx) const override {
        auto* dc = ctx.dc;
        const auto& p = ctx.pillRect;

        // Dark frosted glass base
        winrt::com_ptr<ID2D1SolidColorBrush> darkBase;
        dc->CreateSolidColorBrush(D2D1::ColorF(0.07f, 0.08f, 0.11f, 0.55f), darkBase.put());
        dc->FillGeometry(ctx.fillPath, darkBase.get());

        // Dynamic Oklab accent / album tint wash
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(ctx.tintColor.r, ctx.tintColor.g, ctx.tintColor.b, 0.30f) },
            { 1.0f, D2D1::ColorF(ctx.tintColor.r * 0.55f, ctx.tintColor.g * 0.55f, ctx.tintColor.b * 0.55f, 0.14f) }
        };
        winrt::com_ptr<ID2D1GradientStopCollection> stopCol;
        dc->CreateGradientStopCollection(stops, 2, stopCol.put());
        winrt::com_ptr<ID2D1LinearGradientBrush> tintBrush;
        dc->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(p.left, p.top), D2D1::Point2F(p.right, p.bottom)),
            stopCol.get(), tintBrush.put()
        );
        dc->FillGeometry(ctx.fillPath, tintBrush.get());

        // Top specular glass sheen
        D2D1_GRADIENT_STOP sheenStops[2] = {
            { 0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f) },
            { 0.38f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f) }
        };
        winrt::com_ptr<ID2D1GradientStopCollection> sheenCol;
        dc->CreateGradientStopCollection(sheenStops, 2, sheenCol.put());
        winrt::com_ptr<ID2D1LinearGradientBrush> sheenBrush;
        dc->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(p.left, 0.0f), D2D1::Point2F(p.left, p.bottom)),
            sheenCol.get(), sheenBrush.put()
        );
        dc->FillGeometry(ctx.fillPath, sheenBrush.get());

        // Crisp 1px frosted rim
        if (ctx.borderPath) {
            winrt::com_ptr<ID2D1SolidColorBrush> borderBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.25f), borderBrush.put());
            dc->DrawGeometry(ctx.borderPath, borderBrush.get(), 1.0f);
        }
    }
};