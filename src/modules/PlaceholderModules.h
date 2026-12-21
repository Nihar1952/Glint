#pragma once
#include <unknwn.h>
#include <winrt/base.h>
#include <string>
#include "IModule.h"

class PlaceholderModule final : public IModule {
public:
    PlaceholderModule(
        std::wstring id,
        std::wstring title,
        std::wstring subtitle,
        D2D1_SIZE_F size,
        D2D1_COLOR_F tint
    )
        : m_id(std::move(id)),
          m_title(std::move(title)),
          m_subtitle(std::move(subtitle)),
          m_size(size),
          m_tint(tint) {}

    const wchar_t* id() const override { return m_id.c_str(); }
    const wchar_t* title() const override { return m_title.c_str(); }
    D2D1_SIZE_F preferredSize() const override { return m_size; }
    D2D1_COLOR_F accentTint() const override { return m_tint; }

    void render(
        ID2D1DeviceContext* dc,
        IDWriteFactory* dwrite,
        const D2D1_RECT_F& rect,
        float opacity
    ) override {
        if (!m_textFmt) {
            dwrite->CreateTextFormat(
                L"Segoe UI", nullptr,
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                13.5f, L"en-us", m_textFmt.put()
            );
            if (m_textFmt) {
                m_textFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                m_textFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }

        winrt::com_ptr<ID2D1SolidColorBrush> cardBrush;
        dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f * opacity), cardBrush.put());
        winrt::com_ptr<ID2D1SolidColorBrush> textBrush;
        dc->CreateSolidColorBrush(D2D1::ColorF(0.92f, 0.94f, 0.98f, 0.88f * opacity), textBrush.put());

        D2D1_ROUNDED_RECT inner = D2D1::RoundedRect(rect, 14.0f, 14.0f);
        dc->FillRoundedRectangle(inner, cardBrush.get());

        if (m_textFmt && textBrush) {
            dc->DrawTextW(
                m_subtitle.c_str(),
                static_cast<UINT32>(m_subtitle.size()),
                m_textFmt.get(),
                rect,
                textBrush.get()
            );
        }
    }

private:
    std::wstring m_id;
    std::wstring m_title;
    std::wstring m_subtitle;
    D2D1_SIZE_F m_size;
    D2D1_COLOR_F m_tint;
    winrt::com_ptr<IDWriteTextFormat> m_textFmt;
};