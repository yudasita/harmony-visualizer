/*
  ==============================================================================

    SplitResolution.h
    MeLoom - トライトーンの2音が別々の世代で解決する組み合わせの検出

    例: B+F -> C -> C+E では、B は1世代先の C へ、F は2世代先の E へ解決する。
    先に解決した声部（B->C）は、その後も手前の世代まで続く（C->C）ことが多い。
    リボンの手前の辺が平らになるよう、先に解決した声部の経路を、後から解決する声部の世代まで辿る。

    描画（Graphics）には依存しない。ソルバーの出力（接続の一覧）とコード履歴から計算する。

  ==============================================================================
*/

#pragma once

#include "ChordEvent.h"
#include "VoiceLeadingSolver.h"
#include <deque>
#include <utility>
#include <vector>

namespace SplitResolution
{
    /** 声部が通る点（コード履歴の世代インデックスと、五度圏インデックス） */
    struct Node
    {
        int gen = 0;
        int circle = 0;
    };

    struct Resolution
    {
        int fromIdx = 0;                       // 始点コードの世代インデックス
        std::pair<int, int> fromPair;          // 始点のトライトーンペア（五度圏インデックス）
        VoiceLeadingConnection early;          // 先に解決する声部（解決先の世代が古い）
        VoiceLeadingConnection late;           // 後で解決する声部（解決先の世代が新しい）

        // early の解決先から、late の解決先と同じ世代まで、声部の接続を辿った経路
        // 先頭は early の解決先、末尾は late と同じ世代の点。辿れなかった場合は空
        std::vector<Node> earlyChain;
    };

    /** 声部 fromCircle から出る接続のうち、最も近い世代（世代差が小さい）へのものを選ぶ */
    inline const VoiceLeadingConnection* findNearestConnectionFrom (const std::vector<VoiceLeadingConnection>& connections,
                                                                    int fromIdx,
                                                                    int fromCircle) noexcept
    {
        const VoiceLeadingConnection* best = nullptr;
        for (const auto& conn : connections)
        {
            if (conn.fromGenerationIndex != fromIdx || conn.fromCircleIndex != fromCircle)
                continue;

            if (best == nullptr || conn.generationSpan < best->generationSpan)
                best = &conn;
        }
        return best;
    }

    /**
     * 点 (startGen, startCircle) から、targetGen の世代まで、声部の接続を1世代ずつ辿る
     * 世代を飛び越えたり、途中で接続が途切れたりした場合は、空の経路を返す
     */
    inline std::vector<Node> followVoice (const std::vector<VoiceLeadingConnection>& connections,
                                          int startGen,
                                          int startCircle,
                                          int targetGen)
    {
        std::vector<Node> chain;
        chain.push_back ({ startGen, startCircle });

        int gen = startGen;
        int circle = startCircle;
        constexpr int maxSteps = 8; // 履歴の長さの上限を超える無限ループの防止

        for (int step = 0; gen > targetGen && step < maxSteps; ++step)
        {
            const VoiceLeadingConnection* next = nullptr;
            for (const auto& conn : connections)
            {
                if (conn.fromGenerationIndex != gen || conn.fromCircleIndex != circle
                    || conn.toGenerationIndex < targetGen)
                {
                    continue;
                }

                if (next == nullptr || conn.generationSpan < next->generationSpan)
                    next = &conn;
            }

            if (next == nullptr)
                return {};

            gen = next->toGenerationIndex;
            circle = next->toCircleIndex;
            chain.push_back ({ gen, circle });
        }

        if (gen != targetGen)
            return {};

        return chain;
    }

    /**
     * トライトーンのペアの2音が、別々の世代へ解決する組み合わせを集める
     * （片方ずつの解決・世代をまたぐ解決。少なくとも一方がトライトーン解決であること）
     */
    inline std::vector<Resolution> collect (const std::vector<VoiceLeadingConnection>& connections,
                                            const std::deque<ChordEvent>& chords)
    {
        std::vector<Resolution> resolutions;

        for (size_t fromIdx = 1; fromIdx < chords.size(); ++fromIdx)
        {
            const auto& fromChord = chords[fromIdx];
            for (const auto& pair : fromChord.tritonePairs)
            {
                const auto* connA = findNearestConnectionFrom (connections, static_cast<int> (fromIdx), pair.first);
                const auto* connB = findNearestConnectionFrom (connections, static_cast<int> (fromIdx), pair.second);
                if (connA == nullptr || connB == nullptr)
                    continue;

                const bool resolvesInDifferentGenerations = (connA->toGenerationIndex != connB->toGenerationIndex);
                if (! resolvesInDifferentGenerations
                    || ! (connA->isTritoneResolution() || connB->isTritoneResolution()))
                {
                    continue;
                }

                // 解決先の世代が古い（インデックスが大きい）ほうが、先に解決した声部
                const bool aResolvesFirst = (connA->toGenerationIndex > connB->toGenerationIndex);
                const auto* early = aResolvesFirst ? connA : connB;
                const auto* late  = aResolvesFirst ? connB : connA;

                Resolution resolution;
                resolution.fromIdx  = static_cast<int> (fromIdx);
                resolution.fromPair = pair;
                resolution.early    = *early;
                resolution.late     = *late;
                resolution.earlyChain = followVoice (connections,
                                                     early->toGenerationIndex,
                                                     early->toCircleIndex,
                                                     late->toGenerationIndex);
                resolutions.push_back (std::move (resolution));
            }
        }

        return resolutions;
    }
}
