#pragma once
#include <algorithm>
#include <cmath>
#include <d2d1.h>

struct Spring {
    float value = 0.0f;
    float velocity = 0.0f;
    float target = 0.0f;
    float stiffness = 340.0f;
    float damping = 29.0f;
    float settleEps = 0.08f; // Use 0.005f for 0..1 normalized springs

    void snap(float v) {
        value = v;
        target = v;
        velocity = 0.0f;
    }

    // Sub-stepped integration keeps physics stable even at 2.0x animation speed
    void step(float dt) {
        if (dt <= 0.0f) return;
        dt = std::clamp(dt, 0.0005f, 0.06f);
        constexpr float kMaxSubStep = 0.004f;
        int steps = std::max(1, static_cast<int>(std::ceil(dt / kMaxSubStep)));
        float h = dt / static_cast<float>(steps);

        for (int i = 0; i < steps; ++i) {
            float force = -stiffness * (value - target) - damping * velocity;
            velocity += force * h;
            value += velocity * h;
        }

        if (settled()) {
            value = target;
            velocity = 0.0f;
        }
    }

    bool settled() const {
        return std::fabs(target - value) < settleEps && std::fabs(velocity) < settleEps;
    }
};

// Perceptually uniform Oklab interpolation so album tints never wash through gray
namespace Oklab {
struct Lab { float L, a, b; };

inline float srgbToLinear(float c) {
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float linearToSrgb(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.0031308f) ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

inline Lab fromColor(const D2D1_COLOR_F& col) {
    float r = srgbToLinear(col.r);
    float g = srgbToLinear(col.g);
    float b = srgbToLinear(col.b);

    float l = std::cbrtf(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    float m = std::cbrtf(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    float s = std::cbrtf(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);

    return {
        0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
        1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
        0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s
    };
}

inline D2D1_COLOR_F toColor(const Lab& lab, float alpha = 1.0f) {
    float l_ = lab.L + 0.3963377774f * lab.a + 0.2158037573f * lab.b;
    float m_ = lab.L - 0.1055613458f * lab.a - 0.0638541728f * lab.b;
    float s_ = lab.L - 0.0894841775f * lab.a - 1.2914855480f * lab.b;

    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;

    float r = +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    float g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    float b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;

    return D2D1::ColorF(linearToSrgb(r), linearToSrgb(g), linearToSrgb(b), alpha);
}

inline D2D1_COLOR_F lerp(const D2D1_COLOR_F& c1, const D2D1_COLOR_F& c2, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    Lab a = fromColor(c1);
    Lab b = fromColor(c2);
    Lab mixed{
        a.L + (b.L - a.L) * t,
        a.a + (b.a - a.a) * t,
        a.b + (b.b - a.b) * t
    };
    return toColor(mixed, c1.a + (c2.a - c1.a) * t);
}
} // namespace Oklab