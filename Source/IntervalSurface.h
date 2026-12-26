/*
  ==============================================================================

    IntervalSurface.h
    MeLoom - インターバル・サーフェス（光膜リボン）の型と幾何ヘルパー

    隣り合う世代の2本の声部線とコード辺で囲まれる四角形（リボン）を表すデータ型と、
    その形状判定に使う純粋な幾何計算を持つ。描画（Graphics）には依存しない。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include "VoiceLeadingSolver.h"
#include <array>
#include <cmath>
#include <utility>

namespace IntervalSurface
{
    /** 2本の声部スレッド（primaryThreads 内のインデックス）で作るリボン候補 */
    struct Candidate
    {
        size_t idxA;
        size_t idxB;
        int distFrom;             // 始点コード辺の五度圏距離
        int distTo;               // 終点コード辺の五度圏距離
        bool isTritoneEvent;      // どちらかの辺がトライトーン（距離6）
        bool hasIntervalChange;   // distFrom != distTo
    };

    /** リボンの4頂点（始点コード辺 fromA-fromB、終点コード辺 toA-toB） */
    struct Quad
    {
        juce::Point<float> fromA;
        juce::Point<float> fromB;
        juce::Point<float> toA;
        juce::Point<float> toB;
    };

    /** リボン1枚の描画スタイル */
    struct Style
    {
        juce::Colour colFrom;       // 始点側の音程色
        juce::Colour colTo;         // 終点側の音程色
        float fromZ = 0.0f;
        float toZ = 0.0f;
        float aerialResistance = 0.0f;
        float opacityFrom = 0.0f;   // 始点側の最終不透明度（世代減衰・コードのアルファ込み）
        float opacityTo = 0.0f;     // 終点側の最終不透明度
        bool isLatestTransition = false;
    };

    /** 1つの世代遷移（fromChord -> toChord）全体で共通の描画条件 */
    struct TransitionContext
    {
        int fromIdx = 0;              // 始点コードの世代インデックス
        float fromZ = 0.0f;
        float toZ = 0.0f;
        float genDamp = 1.0f;         // 世代減衰（最新は 1.0、古い・世代スキップほど小さい）
        float fromAlpha = 1.0f;       // 始点コードのアルファ
        float toAlpha = 1.0f;         // 終点コードのアルファ（最新遷移は 1.0）
        bool isLatestTransition = false;
    };

    /**
     * トライトーンのペアの2音が、別々の世代で解決するときのリボン情報
     * 例: B+F -> C -> C+E のとき、B は1世代先の C へ、F は2世代先の E へ（世代スキップ）解決する
     */
    struct SplitResolution
    {
        int fromIdx = 0;                      // 始点コードの世代インデックス
        std::pair<int, int> fromPair;         // 始点のトライトーンペア（五度圏インデックス）
        VoiceLeadingConnection threadA;       // ペアの片方（fromPair.first）の接続
        VoiceLeadingConnection threadB;       // ペアのもう片方（fromPair.second）の接続
    };

    /** 1つのパス（四角形または三角形）をオーロラグラデーションで塗るためのパラメータ */
    struct AuroraFill
    {
        juce::Point<float> axisStart;   // グラデーション軸の始点
        juce::Point<float> axisEnd;     // グラデーション軸の終点
        float tStart = 0.0f;            // 軸始点でのリボン上の位置（0〜1）
        float tEnd = 1.0f;              // 軸終点でのリボン上の位置（0〜1）
        float alphaStart = 0.0f;
        float alphaEnd = 0.0f;
        juce::Point<float> sheenCenter; // 光沢の中心
        float sheenRadius = 0.0f;
        float tMid = 0.5f;              // 光沢の色を決める位置（0〜1）
    };

    /** リボンの縁になる声部線を識別するキー：{ fromGenerationIndex, toGenerationIndex, fromCircleIndex, toCircleIndex } */
    using ThreadKey = std::array<int, 4>;

    /** リボンに接する声部線へ、わずかに混ぜるリボン側の色（線の意味を保ったまま馴染ませるため） */
    struct LineTint
    {
        juce::Colour colFrom;   // リボン始点側の音程色（線の始点側に混ぜる）
        juce::Colour colTo;     // リボン終点側の音程色（線の終点側に混ぜる）
        float visibility = 0.0f; // リボンの見えやすさ（複数のリボンに接する線では、最も見えるものを採用）
    };

    //==========================================================================
    // 幾何ヘルパー

    /** 五度圏上の最短符号付きステップ差（-5〜+6） */
    inline int signedCircleDelta (int cFrom, int cTo) noexcept
    {
        int d = (cTo - cFrom + 12) % 12;
        if (d > 6)
            d -= 12;
        return d;
    }

    /** 2線分 (a1-a2) と (b1-b2) が端点を除く内部で交差する場合に、交点とパラメータ（ta, tb）を返す */
    inline bool findSegmentIntersection (juce::Point<float> a1, juce::Point<float> a2,
                                         juce::Point<float> b1, juce::Point<float> b2,
                                         juce::Point<float>& outPoint,
                                         float& outTa,
                                         float& outTb) noexcept
    {
        auto cross2D = [] (juce::Point<float> u, juce::Point<float> v) noexcept -> float
        {
            return u.x * v.y - u.y * v.x;
        };

        const juce::Point<float> r = a2 - a1;
        const juce::Point<float> s = b2 - b1;
        const float rxs = cross2D (r, s);
        if (std::abs (rxs) < 1.0e-4f)
            return false;

        const juce::Point<float> qp = b1 - a1;
        const float ta = cross2D (qp, s) / rxs;
        const float tb = cross2D (qp, r) / rxs;
        constexpr float eps = 0.015f;
        if (ta > eps && ta < (1.0f - eps) && tb > eps && tb < (1.0f - eps))
        {
            outTa = ta;
            outTb = tb;
            outPoint = a1 + r * ta;
            return true;
        }
        return false;
    }

    inline bool segmentsProperlyIntersect (juce::Point<float> a1, juce::Point<float> a2,
                                           juce::Point<float> b1, juce::Point<float> b2) noexcept
    {
        juce::Point<float> dummyPt;
        float dummyTa = 0.0f, dummyTb = 0.0f;
        return findSegmentIntersection (a1, a2, b1, b2, dummyPt, dummyTa, dummyTb);
    }

    /** 点 pt から直線 (lineA - lineB) への垂線の足（角度スキューのない正確なグラデーション軸用） */
    inline juce::Point<float> projectPointToLine (juce::Point<float> pt,
                                                  juce::Point<float> lineA,
                                                  juce::Point<float> lineB) noexcept
    {
        const juce::Point<float> ab = lineB - lineA;
        const float lenSq = ab.x * ab.x + ab.y * ab.y;
        if (lenSq < 1.0e-4f)
            return lineA;

        const float proj = ((pt.x - lineA.x) * ab.x + (pt.y - lineA.y) * ab.y) / lenSq;
        return lineA + ab * proj;
    }
}
