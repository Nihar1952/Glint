#pragma once
#include <d2d1_1.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace TintExtractor {

// Extracts a vibrant, balanced dominant tint from BGRA8 album-art pixels.
// Falls back to `fallback` when pixels are empty or purely grayscale.
inline D2D1_COLOR_F extractDominantTint(
    const uint8_t* bgraPixels,
    uint32_t width,
    uint32_t height,
    D2D1_COLOR_F fallback
) {
    if (!bgraPixels || width == 0 || height == 0) {
        return fallback;
    }

    constexpr int kHueBins = 18;
    struct Bin {
        float weightSum = 0.0f;
        float rSum = 0.0f;
        float gSum = 0.0f;
        float bSum = 0.0f;
    };
    std::array<Bin, kHueBins> bins{};

    const uint64_t totalPixels = static_cast<uint64_t>(width) * height;
    const uint32_t step = static_cast<uint32_t>(std::max<uint64_t>(1, totalPixels / 1400));

    float totalWeight = 0.0f;
    for (uint64_t idx = 0; idx < totalPixels; idx += step) {
        const size_t o = static_cast<size_t>(idx) * 4;
        const float b = bgraPixels[o + 0] / 255.0f;
        const float g = bgraPixels[o + 1] / 255.0f;
        const float r = bgraPixels[o + 2] / 255.0f;
        const float a = bgraPixels[o + 3] / 255.0f;
        if (a < 0.5f) continue;

        const float maxC = std::max({ r, g, b });
        const float minC = std::min({ r, g, b });
        const float delta = maxC - minC;
        const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;

        if (luma < 0.08f || luma > 0.92f) continue;
        const float sat = (maxC > 0.001f) ? (delta / maxC) : 0.0f;
        if (sat < 0.14f) continue;

        float hue = 0.0f;
        if (delta > 0.0001f) {
            if (maxC == r) {
                hue = std::fmod((g - b) / delta + 6.0f, 6.0f);
            } else if (maxC == g) {
                hue = (b - r) / delta + 2.0f;
            } else {
                hue = (r - g) / delta + 4.0f;
            }
            hue /= 6.0f;
        }

        int binIdx = std::clamp(static_cast<int>(hue * kHueBins), 0, kHueBins - 1);
        float w = (0.30f + 0.70f * sat) * (1.0f - std::fabs(luma - 0.5f) * 0.6f);
        bins[binIdx].weightSum += w;
        bins[binIdx].rSum += r * w;
        bins[binIdx].gSum += g * w;
        bins[binIdx].bSum += b * w;
        totalWeight += w;
    }

    if (totalWeight <= 0.01f) {
        return fallback;
    }

    int bestBin = 0;
    for (int i = 1; i < kHueBins; ++i) {
        if (bins[i].weightSum > bins[bestBin].weightSum) {
            bestBin = i;
        }
    }

    const Bin& win = bins[bestBin];
    if (win.weightSum <= 0.001f) {
        return fallback;
    }

    float r = win.rSum / win.weightSum;
    float g = win.gSum / win.weightSum;
    float b = win.bSum / win.weightSum;

    // Gentle vibrancy & luminance normalization so glass wash remains legible
    float avg = (r + g + b) / 3.0f;
    constexpr float kBoost = 1.18f;
    r = std::clamp(avg + (r - avg) * kBoost, 0.0f, 1.0f);
    g = std::clamp(avg + (g - avg) * kBoost, 0.0f, 1.0f);
    b = std::clamp(avg + (b - avg) * kBoost, 0.0f, 1.0f);

    float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    if (luma < 0.28f && luma > 0.001f) {
        float scale = std::min(1.65f, 0.34f / luma);
        r = std::clamp(r * scale, 0.0f, 1.0f);
        g = std::clamp(g * scale, 0.0f, 1.0f);
        b = std::clamp(b * scale, 0.0f, 1.0f);
    } else if (luma > 0.76f) {
        float scale = 0.72f / luma;
        r *= scale;
        g *= scale;
        b *= scale;
    }

    return D2D1::ColorF(r, g, b, 1.0f);
}

} // namespace TintExtractor
