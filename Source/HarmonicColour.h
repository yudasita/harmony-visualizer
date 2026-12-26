/*
  ==============================================================================

    HarmonicColour.h
    MeLoom - インターバル・サーフェス用の和声カラー補間

    音程パレット（五度圏距離ごとの色）の2色間を、OKLCH 色空間で濁らせずに補間する。
    UI（Graphics / 座標）には依存しない純粋な色計算のみを持つ。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include <algorithm>
#include <cmath>

namespace HarmonicColour
{
    //==========================================================================
    // 調整用の定数

    // 音程パレットは OKLCH 色相上で ローズ(16°)→オレンジ→アンバー→ライム→エメラルド→スカイ(233°) と
    // 不協和→協和の順に一本の弧を成し、紫〜マゼンタ域（233°〜376°）は未使用。
    // この未使用域の中央で色相環を切り開き、弧の内側だけを通る補間を可能にする。
    constexpr float paletteGapCentre = 304.5f;

    // 色相の移動量（弧上の角度差）が hueTravelFree 以下なら弧に沿って色相を回し、
    // hueTravelFull（パレット弧の全長：ローズ〜スカイ）では OKLab 上の直接ブレンドへ完全に切り替える
    constexpr float hueTravelFree = 60.0f;
    constexpr float hueTravelFull = 217.0f;

    // 両端の色のコントラスト（OKLab 上の距離）がこの値以上なら「最大コントラスト」とみなす
    constexpr float contrastFull = 0.30f;

    // 中間（両端で 0、中央で最大の山形）の補正量
    constexpr float maxLightnessLift     = 0.07f; // 明るさ（OKLCH の L）の持ち上げ量（コントラスト比例）
    constexpr float baseChromaBoost      = 0.10f; // 彩度の基本の持ち上げ量
    constexpr float contrastChromaBoost  = 0.25f; // コントラスト最大時に加算する彩度の持ち上げ量

    // 暗い橙・黄は茶色に見えるため、中間色の色相がこの帯に入ったら明るさに下限をかける
    constexpr float brownBandFadeIn  = 35.0f;  // この色相から効き始め、brownBandFullLo で全開
    constexpr float brownBandFullLo  = 55.0f;
    constexpr float brownBandFullHi  = 95.0f;  // ここから減り始め、brownBandFadeOut でゼロ
    constexpr float brownBandFadeOut = 120.0f;
    constexpr float brownBandMinL    = 0.82f;

    //==========================================================================
    // OKLCH 変換（L: 明度, C: 彩度, H: 色相[度]）

    struct OkLch
    {
        float L;
        float C;
        float H;
    };

    inline OkLch toOkLch (juce::Colour c) noexcept
    {
        auto toLinear = [] (float v) noexcept
        {
            return (v <= 0.04045f) ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f);
        };
        const float r  = toLinear (c.getFloatRed());
        const float gr = toLinear (c.getFloatGreen());
        const float b  = toLinear (c.getFloatBlue());

        const float l = std::cbrt (0.4122214708f * r + 0.5363325363f * gr + 0.0514459929f * b);
        const float m = std::cbrt (0.2119034982f * r + 0.6806995451f * gr + 0.1073969566f * b);
        const float s = std::cbrt (0.0883024619f * r + 0.2817188376f * gr + 0.6299787005f * b);

        const float L  = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s;
        const float oa = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
        const float ob = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;

        float H = juce::radiansToDegrees (std::atan2 (ob, oa));
        if (H < 0.0f)
            H += 360.0f;
        return { L, std::sqrt (oa * oa + ob * ob), H };
    }

    inline juce::Colour fromOkLch (OkLch c) noexcept
    {
        const float hRad = juce::degreesToRadians (c.H);
        const float oa = c.C * std::cos (hRad);
        const float ob = c.C * std::sin (hRad);

        const float l_ = c.L + 0.3963377774f * oa + 0.2158037573f * ob;
        const float m_ = c.L - 0.1055613458f * oa - 0.0638541728f * ob;
        const float s_ = c.L - 0.0894841775f * oa - 1.2914855480f * ob;
        const float l = l_ * l_ * l_;
        const float m = m_ * m_ * m_;
        const float s = s_ * s_ * s_;

        auto toGamma = [] (float v) noexcept
        {
            v = juce::jlimit (0.0f, 1.0f, v); // sRGB 色域外は単純クリップ
            return (v <= 0.0031308f) ? v * 12.92f : 1.055f * std::pow (v, 1.0f / 2.4f) - 0.055f;
        };
        return juce::Colour::fromFloatRGBA (toGamma ( 4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s),
                                            toGamma (-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s),
                                            toGamma (-0.0041960863f * l - 0.7034186168f * m + 1.7076147010f * s),
                                            1.0f);
    }

    //==========================================================================
    namespace detail
    {
        inline float smoothStep (float edge0, float edge1, float x) noexcept
        {
            const float u = juce::jlimit (0.0f, 1.0f, (x - edge0) / (edge1 - edge0));
            return u * u * (3.0f - 2.0f * u);
        }

        // OKLCH の (C, H) を OKLab の a/b 成分へ
        struct AB
        {
            float a;
            float b;
        };

        inline AB toAB (float chroma, float hueRad) noexcept
        {
            return { chroma * std::cos (hueRad), chroma * std::sin (hueRad) };
        }

        // 茶色になりやすい色相帯（橙〜黄〜オリーブ）への該当度（0〜1）
        inline float brownBandWeight (float hueDeg) noexcept
        {
            return smoothStep (brownBandFadeIn, brownBandFullLo, hueDeg)
                   * (1.0f - smoothStep (brownBandFullHi, brownBandFadeOut, hueDeg));
        }
    }

    //==========================================================================
    /**
     * 音程パレットの2色間を補間する（t: 0〜1）
     * - 端点は元の色に一致（コード線の色と揃う）
     * - 色相の移動が小さければ、パレット弧に沿って色相を回す
     * - 色相の移動が大きいと、弧の途中（オリーブ・茶色）で濁るため OKLab 上の直接ブレンドへ寄せる
     * - 両端のコントラストが大きいほど、中間の明るさ・彩度を持ち上げる
     * - 中間色が茶色になりやすい色相帯に入ったら、明るさに下限をかける
     */
    inline juce::Colour interpolate (juce::Colour colA, juce::Colour colB, float t) noexcept
    {
        const float clampedT = juce::jlimit (0.0f, 1.0f, t);
        const float smoothT  = clampedT * clampedT * (3.0f - 2.0f * clampedT);
        const float midArc   = std::sin (juce::MathConstants<float>::pi * clampedT); // 両端 0、中央 1

        const OkLch a = toOkLch (colA);
        const OkLch b = toOkLch (colB);

        auto toArc = [] (float h) noexcept { return std::fmod (h - paletteGapCentre + 720.0f, 360.0f); };
        const float arcA = toArc (a.H);
        const float arcB = toArc (b.H);

        const float aRad = juce::degreesToRadians (a.H);
        const float bRad = juce::degreesToRadians (b.H);
        const detail::AB abA = detail::toAB (a.C, aRad);
        const detail::AB abB = detail::toAB (b.C, bRad);

        // 1) 両端のコントラスト（OKLab 上の距離）
        const float dL = b.L - a.L;
        const float dA = abB.a - abA.a;
        const float dB = abB.b - abA.b;
        const float contrast = juce::jlimit (0.0f, 1.0f, std::sqrt (dL * dL + dA * dA + dB * dB) / contrastFull);

        // 2) 弧に沿った補間と直接ブレンドの a/b 成分を、色相の移動量に応じて混ぜる
        const float hueTravel = std::abs (arcB - arcA);
        const float directWeight = juce::jlimit (0.0f, 1.0f, (hueTravel - hueTravelFree) / (hueTravelFull - hueTravelFree));

        const float arcChroma = a.C + (b.C - a.C) * smoothT;
        const float arcHueRad = juce::degreesToRadians (std::fmod (arcA + (arcB - arcA) * smoothT + paletteGapCentre, 360.0f));
        const detail::AB arcAB = detail::toAB (arcChroma, arcHueRad);
        const detail::AB directAB { abA.a + dA * smoothT, abA.b + dB * smoothT };

        const float mixA = arcAB.a + (directAB.a - arcAB.a) * directWeight;
        const float mixB = arcAB.b + (directAB.b - arcAB.b) * directWeight;

        float hue = juce::radiansToDegrees (std::atan2 (mixB, mixA));
        if (hue < 0.0f)
            hue += 360.0f;

        // 3) 明るさ・彩度の補正（中央ほど強く、端では 0）
        const float chromaScale = 1.0f + (baseChromaBoost + contrastChromaBoost * contrast) * midArc;
        const float lightness   = a.L + dL * smoothT + maxLightnessLift * contrast * midArc;

        // 4) 茶色になりやすい色相帯では、明るさに下限をかける
        const float brownWeight = detail::brownBandWeight (hue);
        const float liftedL = lightness + (std::max (lightness, brownBandMinL) - lightness) * brownWeight * midArc;

        return fromOkLch ({ liftedL, std::sqrt (mixA * mixA + mixB * mixB) * chromaScale, hue });
    }
}
