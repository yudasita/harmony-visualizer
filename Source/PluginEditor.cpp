/*
  ==============================================================================

    This file contains the basic framework code for a JUCE plugin editor.

  ==============================================================================
*/

#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>

//==============================================================================
HarmonyVisualizerAudioProcessorEditor::HarmonyVisualizerAudioProcessorEditor (HarmonyVisualizerAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p)
{
    setSize (400, 400);

    // 新コード確定時の履歴キュー追加コールバック
    chordDetector.setNewChordCallback ([this] (const std::vector<int>& notes)
    {
        ChordEvent newChord = ChordEvent::fromMidiNotes (notes);
        chordHistory.pushChord (std::move (newChord));
    });

    // 後踏みペダリング（シンコペーション・ペダル）による残響音パージ時の最新コード更新コールバック
    chordDetector.setUpdateChordCallback ([this] (const std::vector<int>& notes)
    {
        chordHistory.updateLatestChord (ChordEvent::fromMidiNotes (notes));
    });

    auto configureSlider = [this] (juce::Slider& slider,
                                   double minVal,
                                   double maxVal,
                                   double stepVal,
                                   const juce::String& suffix)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setRange (minVal, maxVal, stepVal);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 60, 22);
        slider.setTextValueSuffix (suffix);
        slider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xff232a3b));
        slider.setColour (juce::Slider::trackColourId, juce::Colour (0xff38bdf8));
        slider.setColour (juce::Slider::thumbColourId, juce::Colour (0xfff1f5f9));
        slider.setColour (juce::Slider::textBoxTextColourId, juce::Colour (0xffe2e8f0));
        slider.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colour (0xff141824));
        slider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colour (0xff2e374d));
        settingsContent.addAndMakeVisible (slider);
    };

    configureSlider (historySizeSlider, 2.0, 16.0, 1.0, " chords");
    historySizeSlider.onValueChange = [this]()
    {
        const int newSize = static_cast<int> (std::round (historySizeSlider.getValue()));
        audioProcessor.setMaxHistorySize (newSize);
        chordHistory.setMaxHistorySize (static_cast<size_t> (newSize));
        lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
    };

    configureSlider (quantizeWindowSlider, 15.0, 200.0, 5.0, " ms");
    quantizeWindowSlider.onValueChange = [this]()
    {
        const double newMs = quantizeWindowSlider.getValue();
        audioProcessor.setQuantizeWindowMs (newMs);
        chordDetector.setQuantizeWindowMs (newMs);
        lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
    };

    configureSlider (arpeggioThresholdSlider, 100.0, 1200.0, 25.0, " ms");
    arpeggioThresholdSlider.onValueChange = [this]()
    {
        const double newMs = arpeggioThresholdSlider.getValue();
        audioProcessor.setArpeggioThresholdMs (newMs);
        chordDetector.setArpeggioThresholdMs (newMs);
        lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
    };

    auto configureToggle = [this] (juce::ToggleButton& toggle, auto setter)
    {
        toggle.setColour (juce::ToggleButton::textColourId, juce::Colour (0xffcbd5e1));
        toggle.setColour (juce::ToggleButton::tickColourId, juce::Colour (0xff38bdf8));
        toggle.setColour (juce::ToggleButton::tickDisabledColourId, juce::Colour (0xff475569));
        toggle.onClick = [this, &toggle, setter]()
        {
            (audioProcessor.*setter) (toggle.getToggleState());
            lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
            repaint();
        };
        settingsContent.addAndMakeVisible (toggle);
    };

    configureToggle (showIntervalSurfacesToggle, &HarmonyVisualizerAudioProcessor::setShowIntervalSurfaces);
    configureToggle (showVoiceLeadingToggle, &HarmonyVisualizerAudioProcessor::setShowVoiceLeading);
    configureToggle (showPastChordsToggle, &HarmonyVisualizerAudioProcessor::setShowPastChords);
    configureToggle (showGuidesToggle, &HarmonyVisualizerAudioProcessor::setShowGuides);
    configureToggle (showNoteNamesToggle, &HarmonyVisualizerAudioProcessor::setShowNoteNames);
    configureToggle (showGuideDotsToggle, &HarmonyVisualizerAudioProcessor::setShowGuideDots);

    settingsContent.onToggleDisplayLayers = [this]()
    {
        settingsContent.setExpanded (! settingsContent.isExpanded());
        updateSettingsModalLayout();
    };

    settingsViewport.setViewedComponent (&settingsContent, false);
    settingsViewport.setScrollBarsShown (true, false);
    settingsViewport.setScrollBarThickness (5);
    settingsViewport.getVerticalScrollBar().setColour (juce::ScrollBar::thumbColourId, juce::Colour (0xff475569));
    settingsViewport.getVerticalScrollBar().setColour (juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);
    settingsViewport.getVerticalScrollBar().setColour (juce::ScrollBar::backgroundColourId, juce::Colours::transparentBlack);
    addChildComponent (settingsViewport);

    resetSettingsButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff242c3d));
    resetSettingsButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff334155));
    resetSettingsButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffcbd5e1));
    resetSettingsButton.onClick = [this]()
    {
        audioProcessor.resetSettingsToDefaults();
        syncSettingsFromProcessor();
    };
    addChildComponent (resetSettingsButton);

    syncSettingsFromProcessor();

    startTimerHz (60);
    setResizable (true, false);
    setResizeLimits (300, 300, 1000, 1000);
}

HarmonyVisualizerAudioProcessorEditor::~HarmonyVisualizerAudioProcessorEditor()
{
    stopTimer();
    settingsViewport.setViewedComponent (nullptr, false);
}

//==============================================================================
void HarmonyVisualizerAudioProcessorEditor::timerCallback()
{
    const double currentTimeMs = juce::Time::getMillisecondCounterHiRes();

    if (audioProcessor.getSettingsRevision() != lastSyncedSettingsRevision)
    {
        syncSettingsFromProcessor();
    }

    // ロックフリーFIFOから未読イベントを取り出してコード境界判定エンジンへ渡す
    audioProcessor.popMidiEvents ([this, currentTimeMs] (const QueuedMidiEvent& event)
    {
        chordDetector.processMidiEvent (event, currentTimeMs);
    });

    chordDetector.update (currentTimeMs);

    // コード履歴キューのアニメーション更新
    chordHistory.updateAnimation (0.2f);

    // 設定ドロワーの表示・非表示アニメーション更新
    const float targetModalAlpha = isSettingsModalOpen ? 1.0f : 0.0f;
    if (std::abs (settingsModalAlpha - targetModalAlpha) > 0.004f)
    {
        settingsModalAlpha += (targetModalAlpha - settingsModalAlpha) * 0.26f;
        updateSettingsModalLayout();
    }
    else if (settingsModalAlpha != targetModalAlpha)
    {
        settingsModalAlpha = targetModalAlpha;
        updateSettingsModalLayout();
    }

    repaint();
}

void HarmonyVisualizerAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (backgroundColour); // 背景（スレートチャコール）

    // =========================================================================
    // ペインターズアルゴリズム（Zソート: 奥から手前へ順次描画）
    // 1. 背景ガイド（消失点クロスヘア・タイムトンネル奥行き基準）
    // 2. 過去コード履歴レイヤー（Z大 -> Z小 の逆順で奥から手前へ描画）
    // 3. ボイスリーディング遷移ライン（世代間の声部接続・多層ブルーム光の糸）
    // 4. 最前面（Z=0）のメイン五度圏リング・現在コード・音名ラベル
    // =========================================================================
    drawBackgroundGuides (g);
    drawPastChordLayers (g);
    drawVoiceLeadingConnections (g);
    drawForegroundChordLayer (g);

    // 右上の設定アイコン（歯車ボタン）と右端サイドドロワーの描画
    drawSettingsGearButton (g);
    if (settingsModalAlpha > 0.005f)
    {
        drawSettingsModalOverlay (g);
    }
}

void HarmonyVisualizerAudioProcessorEditor::paintOverChildren (juce::Graphics& g)
{
    juce::ignoreUnused (g);
}

void HarmonyVisualizerAudioProcessorEditor::drawBackgroundGuides (juce::Graphics& g)
{
    if (!audioProcessor.getShowGuides())
        return;

    // 中心クロスヘア（消失点目盛）＆ガイドドット
    g.setColour (guideGridColour);
    const float crossLength = circleRadius * 0.06f;
    g.drawLine (circleCenter.x - crossLength, circleCenter.y, circleCenter.x + crossLength, circleCenter.y, circleThickness * 0.8f);
    g.drawLine (circleCenter.x, circleCenter.y - crossLength, circleCenter.x, circleCenter.y + crossLength, circleThickness * 0.8f);

    const float centerDotRadius = circleThickness * 1.2f;
    g.fillEllipse (circleCenter.x - centerDotRadius, circleCenter.y - centerDotRadius, centerDotRadius * 2.0f, centerDotRadius * 2.0f);
}

void HarmonyVisualizerAudioProcessorEditor::drawPastChordLayers (juce::Graphics& g)
{
    if (!audioProcessor.getShowPastChords())
        return;

    const auto& chords = chordHistory.getChords();
    if (chords.size() <= 1)
        return;

    // Zソート: 最も奥（末尾）から手前（index 1）へ向かって描画する
    for (size_t idx = chords.size() - 1; idx >= 1; --idx)
    {
        const auto& pastChord = chords[idx];
        if (pastChord.isEmpty())
            continue;

        const float layerAlpha = pastChord.alpha * 0.58f;
        drawChordRingAndPolygon (g, pastChord, layerAlpha, false);
    }
}

void HarmonyVisualizerAudioProcessorEditor::drawVoiceLeadingConnections (juce::Graphics& g)
{
    const bool showRibbons = audioProcessor.getShowIntervalSurfaces();
    const bool showLines   = audioProcessor.getShowVoiceLeading();

    if (!showRibbons && !showLines)
    {
        surfaceLineTints.clear();
        return;
    }

    const auto& chords = chordHistory.getChords();
    if (chords.size() <= 1)
    {
        surfaceLineTints.clear();
        return;
    }

    // 離鍵時も最前面コードの明瞭さを維持し、奥との前後関係が逆転しないようにする（fgAlpha = 1.0f）
    constexpr float fgAlpha = 1.0f;

    // コード履歴全体のノート構成スナップショットを比較し、変化があった場合のみ複数世代ソルバーを再計算
    bool cacheNeedsUpdate = (voiceLeadingCache.chordNotesSnapshot.size() != chords.size());
    if (!cacheNeedsUpdate)
    {
        for (size_t i = 0; i < chords.size(); ++i)
        {
            if (voiceLeadingCache.chordNotesSnapshot[i] != chords[i].midiNotes)
            {
                cacheNeedsUpdate = true;
                break;
            }
        }
    }

    if (cacheNeedsUpdate)
    {
        voiceLeadingCache.chordNotesSnapshot.resize (chords.size());
        for (size_t i = 0; i < chords.size(); ++i)
            voiceLeadingCache.chordNotesSnapshot[i] = chords[i].midiNotes;

        voiceLeadingCache.connections = VoiceLeadingSolver::solveMultiGeneration (chords);
    }

    const auto& connections = voiceLeadingCache.connections;

    auto renderPass = [&] (bool drawBassPass)
    {
        for (const auto& conn : connections)
        {
            if (conn.isBassLine() != drawBassPass)
                continue;

            const int fromIdx = conn.fromGenerationIndex;
            const int toIdx   = conn.toGenerationIndex;
            if (fromIdx <= toIdx || fromIdx < 0 || toIdx < 0
                || static_cast<size_t> (fromIdx) >= chords.size()
                || static_cast<size_t> (toIdx)   >= chords.size())
            {
                continue;
            }

            const auto& fromChord = chords[static_cast<size_t> (fromIdx)];
            const auto& toChord   = chords[static_cast<size_t> (toIdx)];
            if (fromChord.isEmpty() || toChord.isEmpty())
                continue;

            const float fromZ = fromChord.zPosition;
            const float toZ   = (toIdx == 0) ? 0.0f : toChord.zPosition;

            // 最新コード（index 0）へ到達する接続は、隣接（1->0）でも世代スキップ（2->0, 3->0）でも最新解決として扱う
            const bool isLatestTransition = (toIdx == 0);

            // 世代スキップ（span >= 2）の線分は中間世代のリングを邪魔しないよう透明感を調整
            const float skipDamp = conn.isSkippedGeneration()
                ? ((conn.generationSpan == 2) ? 0.85f : 0.74f)
                : 1.0f;

            if (drawBassPass)
            {
                const float bassGenDamp = (isLatestTransition ? 1.0f : 0.82f) * skipDamp;
                const float fromAlpha = fromChord.alpha * 0.68f * bassGenDamp;
                const float toAlpha   = ((toIdx == 0) ? fgAlpha : (toChord.alpha * 0.78f)) * bassGenDamp;
                drawSingleVoiceLeadingThread (g, conn, fromZ, toZ, fromAlpha, toAlpha, isLatestTransition);
            }
            else
            {
                const float normalGenDamp = (isLatestTransition ? 1.0f : 0.48f) * skipDamp;
                const float tensionGenDamp = (isLatestTransition ? 1.0f : 0.82f) * skipDamp;
                const float damp = conn.isTritoneResolution() ? tensionGenDamp : normalGenDamp;
                const float fromAlpha = fromChord.alpha * 0.58f * damp;
                const float toAlpha   = ((toIdx == 0) ? fgAlpha : (toChord.alpha * 0.68f)) * damp;
                drawSingleVoiceLeadingThread (g, conn, fromZ, toZ, fromAlpha, toAlpha, isLatestTransition);
            }
        }
    };

    // 0. インターバル・サーフェス（光膜リボン）を最下層として描画
    if (showRibbons)
        drawIntervalSurfaces (g, connections);
    else
        surfaceLineTints.clear();

    if (!showLines)
        return;

    // 1. 一般声部（PivotNote / Stepwise / Converged / TritoneResolution、世代スキップを含む）を奥から順に描画
    renderPass (false);

    // 2. ベースライン（骨格）をその上に重ねて描画（奥に行っても他よりしっかり残る減衰率）
    renderPass (true);
}

//==============================================================================
// インターバル・サーフェス（光膜リボン）
// 世代遷移ごとに「主要声部スレッド抽出 → リボン候補生成 → 1枚ずつ形状別に描画」の順で処理する
//==============================================================================
namespace
{
    // グラデーションの中間ストップ数（色相が大きく動く遷移でも段差が見えないよう細かく取る）
    constexpr int kSurfaceInnerStops = 8;

    // 最新遷移のみに重ねるラジアル光沢の強さ・白への混色
    constexpr float kSheenAlphaScale = 0.32f;
    constexpr float kSheenWhiteMix   = 0.34f;

    // リボンの縁になる声部線へ混ぜるリボン色の割合。
    // 声部自身の色（動いた距離の意味）を主としたまま、リボンとの一体感だけを足す程度に抑える
    constexpr float kLineRibbonTintMix = 0.25f;

    // 世代遷移ごとのグループ化キー（奥の世代から手前の世代へ描画する Painter's Algorithm 順）
    struct TransitionKey
    {
        int fromIdx;
        int toIdx;
        bool operator< (const TransitionKey& o) const noexcept
        {
            if (fromIdx != o.fromIdx)
                return fromIdx > o.fromIdx;
            return toIdx > o.toIdx;
        }
    };

    int connectionPriority (const VoiceLeadingConnection& c) noexcept
    {
        switch (c.type)
        {
            case VoiceLeadingConnection::Type::TritoneResolution: return 5;
            case VoiceLeadingConnection::Type::Stepwise:          return 4;
            case VoiceLeadingConnection::Type::PivotNote:         return 3;
            case VoiceLeadingConnection::Type::BassLine:          return 2;
            case VoiceLeadingConnection::Type::Converged:         return 1;
        }
        return 0;
    }

    // 指定したコード上に実際に描画されるポリゴン辺またはトライトーン軸が存在するかを判定
    bool hasDrawnChordEdge (const ChordEvent& chord, int cA, int cB) noexcept
    {
        if (cA == cB || cA < 0 || cB < 0 || cA >= 12 || cB >= 12)
            return false;

        const auto& idx = chord.circleIndices;
        if (idx.size() < 2)
            return false;

        if (idx.size() == 2)
            return (idx[0] == cA && idx[1] == cB) || (idx[0] == cB && idx[1] == cA);

        // 五度圏順ポリゴンの外周辺（隣接ペア）
        for (size_t k = 0; k < idx.size(); ++k)
        {
            const int u = idx[k];
            const int v = idx[(k + 1) % idx.size()];
            if ((u == cA && v == cB) || (u == cB && v == cA))
                return true;
        }

        // 4和音以上で内角対角線として明示描画されるトライトーン軸
        for (const auto& tp : chord.tritonePairs)
        {
            if ((tp.first == cA && tp.second == cB) || (tp.first == cB && tp.second == cA))
                return true;
        }

        return false;
    }

    // 世代遷移の濃さ（最新は 1.0、古いほど・世代をスキップするほど薄くする）
    float generationDamping (int fromIdx, int toIdx) noexcept
    {
        const bool isLatestTransition = (toIdx == 0);
        const float skipDamp = ((fromIdx - toIdx) >= 2) ? 0.72f : 1.0f;
        const float ageDamp = isLatestTransition
            ? 1.0f
            : std::max (0.0f, 0.58f - 0.15f * static_cast<float> (toIdx));
        return ageDamp * skipDamp;
    }

    // 同一の五度圏頂点からの重複分岐・収束（オクターブ重複やベース跳躍の二重化）を整理し、
    // 各五度圏頂点につき最も和声的優先度の高い1対1の主要声部スレッドを、五度圏インデックス順で返す
    std::vector<VoiceLeadingConnection> selectPrimaryThreads (std::vector<VoiceLeadingConnection>& rawGroup)
    {
        std::sort (rawGroup.begin(), rawGroup.end(),
                   [] (const VoiceLeadingConnection& a, const VoiceLeadingConnection& b)
                   {
                       const int pa = connectionPriority (a);
                       const int pb = connectionPriority (b);
                       if (pa != pb)
                           return pa > pb;
                       return std::abs (a.toMidiNote - a.fromMidiNote) < std::abs (b.toMidiNote - b.fromMidiNote);
                   });

        std::vector<VoiceLeadingConnection> primaryThreads;
        primaryThreads.reserve (rawGroup.size());
        juce::uint16 usedFromMask = 0;
        juce::uint16 usedToMask   = 0;

        for (const auto& conn : rawGroup)
        {
            if (conn.fromCircleIndex < 0 || conn.fromCircleIndex >= 12
                || conn.toCircleIndex < 0 || conn.toCircleIndex >= 12)
            {
                continue;
            }

            const juce::uint16 fromBit = static_cast<juce::uint16> (1u << conn.fromCircleIndex);
            const juce::uint16 toBit   = static_cast<juce::uint16> (1u << conn.toCircleIndex);

            if ((usedFromMask & fromBit) != 0 || (usedToMask & toBit) != 0)
                continue;

            usedFromMask |= fromBit;
            usedToMask   |= toBit;
            primaryThreads.push_back (conn);
        }

        std::sort (primaryThreads.begin(), primaryThreads.end(),
                   [] (const VoiceLeadingConnection& a, const VoiceLeadingConnection& b)
                   {
                       return a.fromCircleIndex < b.fromCircleIndex;
                   });

        return primaryThreads;
    }

    // 2本の主要声部スレッドの全ペアから、実際にコード辺として描画され、かつ綺麗な凸面になるリボン候補を作る
    std::vector<IntervalSurface::Candidate> collectSurfaceCandidates (
        const std::vector<VoiceLeadingConnection>& primaryThreads,
        const ChordEvent& fromChord,
        const ChordEvent& toChord,
        float fromZ,
        float toZ,
        const PerspectiveProjection& projection)
    {
        std::vector<IntervalSurface::Candidate> surfaces;

        for (size_t a = 0; a < primaryThreads.size(); ++a)
        {
            for (size_t b = a + 1; b < primaryThreads.size(); ++b)
            {
                const auto& cA = primaryThreads[a];
                const auto& cB = primaryThreads[b];

                const int fromA = cA.fromCircleIndex;
                const int fromB = cB.fromCircleIndex;
                const int toA   = cA.toCircleIndex;
                const int toB   = cB.toCircleIndex;

                // 始点・終点ともに、実際にコードポリゴン（またはトライトーン軸）として描画される辺のみを対象とする
                if (! hasDrawnChordEdge (fromChord, fromA, fromB)
                    || ! hasDrawnChordEdge (toChord, toA, toB))
                {
                    continue;
                }

                const int distFrom = ChordEvent::circleDistance (fromA, fromB);
                const int distTo   = ChordEvent::circleDistance (toA, toB);
                if (distFrom <= 0 || distTo <= 0)
                    continue;

                const bool isTritoneEvent = (distFrom == 6 || distTo == 6);

                // 非トライトーン辺は、五度圏上の向きが反転する折れ重なりや自己交差リボンを除外し、クリーンな凸面のみを残す
                if (! isTritoneEvent)
                {
                    const int dFrom = IntervalSurface::signedCircleDelta (fromA, fromB);
                    const int dTo   = IntervalSurface::signedCircleDelta (toA, toB);
                    if (dFrom * dTo <= 0)
                        continue;

                    const juce::Point<float> pFromA = projection.projectCircleIndex (fromA, fromZ, 1.0f);
                    const juce::Point<float> pFromB = projection.projectCircleIndex (fromB, fromZ, 1.0f);
                    const juce::Point<float> pToA   = projection.projectCircleIndex (toA,   toZ,   1.0f);
                    const juce::Point<float> pToB   = projection.projectCircleIndex (toB,   toZ,   1.0f);

                    if (IntervalSurface::segmentsProperlyIntersect (pFromA, pToA, pFromB, pToB)
                        || IntervalSurface::segmentsProperlyIntersect (pFromA, pFromB, pToA, pToB))
                    {
                        continue;
                    }
                }

                surfaces.push_back ({ a, b, distFrom, distTo, isTritoneEvent, (distFrom != distTo) });
            }
        }

        return surfaces;
    }

    // 3和音以上の閉じたポリゴンで全外周辺の非トライトーン面が同時に残った場合、
    // 残りの面と完全に重なる最大スパンの折り返し辺1つを除外して二重塗りの濁りを防ぐ
    void dropRedundantWrapSurface (std::vector<IntervalSurface::Candidate>& surfaces, const ChordEvent& fromChord)
    {
        if (fromChord.circleIndices.size() < 3 || surfaces.size() < fromChord.circleIndices.size())
            return;

        int dropIdx = -1;
        int maxSpanScore = -1;
        for (size_t i = 0; i < surfaces.size(); ++i)
        {
            if (surfaces[i].isTritoneEvent)
                continue;

            const int spanScore = (surfaces[i].distFrom + surfaces[i].distTo) * 2
                                  + (surfaces[i].hasIntervalChange ? 0 : 1);
            if (spanScore > maxSpanScore)
            {
                maxSpanScore = spanScore;
                dropIdx = static_cast<int> (i);
            }
        }

        if (dropIdx >= 0)
            surfaces.erase (surfaces.begin() + dropIdx);
    }

    // 音程が変化・解決する面を主役とし、平行移動面（distFrom == distTo）は繊細なガラス膜に抑える
    float peakSurfaceOpacity (const IntervalSurface::Candidate& surf, bool isLatestTransition) noexcept
    {
        if (surf.isTritoneEvent)
            return isLatestTransition ? 0.30f : 0.16f;
        if (surf.hasIntervalChange)
            return isLatestTransition ? 0.23f : 0.12f;
        return isLatestTransition ? 0.12f : 0.06f;
    }

    // 世代遷移の共通条件（世代減衰・コードのアルファ）を反映した、リボン1枚分のスタイルを作る
    IntervalSurface::Style makeSurfaceStyle (const IntervalSurface::TransitionContext& ctx,
                                             juce::Colour colFrom,
                                             juce::Colour colTo,
                                             float aerialResistance,
                                             float peakOpacity) noexcept
    {
        IntervalSurface::Style style;
        style.colFrom = colFrom;
        style.colTo   = colTo;
        style.fromZ = ctx.fromZ;
        style.toZ   = ctx.toZ;
        style.aerialResistance = aerialResistance;
        style.opacityFrom = peakOpacity * 0.72f * ctx.genDamp * ctx.fromAlpha;
        style.opacityTo   = peakOpacity * 1.00f * ctx.genDamp * ctx.toAlpha;
        style.isLatestTransition = ctx.isLatestTransition;
        return style;
    }

    // 単音への収束リボン（始点のトライトーンペア -> 終点の1音）の不透明度。
    // 3度などへの完全な解決よりも解決感が弱いため、トライトーン面より抑える
    constexpr float kConvergenceOpacityScale = 0.70f;

    // 始点コードのトライトーンペアのどちらかが、終点の単音へ接続している場合の収束リボン
    struct ConvergenceRibbon
    {
        std::pair<int, int> fromPair;                     // 始点のトライトーンペア（五度圏インデックス）
        std::vector<VoiceLeadingConnection> threads;      // そのペアから単音へ接続している声部線
    };

    // 同じ始点コード・同じトライトーンペアが、別々の世代で解決するリボンに既に含まれているか
    bool isPairClaimedBySplit (const std::vector<SplitResolution::Resolution>& splits,
                               int fromIdx,
                               const std::pair<int, int>& pair) noexcept
    {
        for (const auto& split : splits)
        {
            if (split.fromIdx == fromIdx && split.fromPair == pair)
                return true;
        }
        return false;
    }

    std::vector<ConvergenceRibbon> collectConvergenceRibbons (
        const std::vector<VoiceLeadingConnection>& rawGroup,
        const ChordEvent& fromChord,
        const ChordEvent& toChord,
        int fromIdx,
        const std::vector<SplitResolution::Resolution>& splits)
    {
        std::vector<ConvergenceRibbon> ribbons;
        if (toChord.circleIndices.size() != 1)
            return ribbons;

        const int target = toChord.circleIndices.front();
        for (const auto& pair : fromChord.tritonePairs)
        {
            // もう一方の音が別の世代で解決する場合は、そちらのリボン（片方ずつの解決）に任せる
            if (isPairClaimedBySplit (splits, fromIdx, pair))
                continue;

            ConvergenceRibbon ribbon;
            ribbon.fromPair = pair;
            for (const auto& conn : rawGroup)
            {
                if (conn.toCircleIndex == target
                    && (conn.fromCircleIndex == pair.first || conn.fromCircleIndex == pair.second))
                {
                    ribbon.threads.push_back (conn);
                }
            }

            if (! ribbon.threads.empty())
                ribbons.push_back (std::move (ribbon));
        }

        return ribbons;
    }
}

void HarmonyVisualizerAudioProcessorEditor::drawIntervalSurfaces (
    juce::Graphics& g,
    const std::vector<VoiceLeadingConnection>& connections)
{
    // 前フレームの記録を破棄（リボンが無いフレームで古い色が残らないよう、早期 return より前に行う）
    surfaceLineTints.clear();

    const auto& chords = chordHistory.getChords();
    if (chords.size() <= 1 || connections.empty())
        return;

    std::map<TransitionKey, std::vector<VoiceLeadingConnection>> genGroups;
    for (const auto& conn : connections)
    {
        if (conn.generationSpan > 2)
            continue;

        genGroups[{ conn.fromGenerationIndex, conn.toGenerationIndex }].push_back (conn);
    }

    // トライトーンの2音が別々の世代で解決する場合（片方ずつの解決・世代をまたぐ解決）は、世代グループをまたいで別途リボンにする
    const auto splitResolutions = SplitResolution::collect (connections, chords);

    for (auto& entry : genGroups)
    {
        const int fromIdx = entry.first.fromIdx;
        const int toIdx   = entry.first.toIdx;

        if (fromIdx <= toIdx || fromIdx < 0 || toIdx < 0
            || static_cast<size_t> (fromIdx) >= chords.size()
            || static_cast<size_t> (toIdx)   >= chords.size())
        {
            continue;
        }

        const auto& fromChord = chords[static_cast<size_t> (fromIdx)];
        const auto& toChord   = chords[static_cast<size_t> (toIdx)];
        // 接続が1本だけでも、単音への収束リボン（トライトーンペア -> 単音）が成立し得るため 2 本未満でも通す
        if (fromChord.isEmpty() || toChord.isEmpty() || entry.second.empty())
            continue;

        drawTransitionSurfaces (g, fromChord, toChord, fromIdx, toIdx, entry.second, splitResolutions);
    }

    // 世代をまたぐリボンは、通常のリボンの上に重ねる
    drawSplitResolutionSurfaces (g, chords, splitResolutions);
}

void HarmonyVisualizerAudioProcessorEditor::drawTransitionSurfaces (
    juce::Graphics& g,
    const ChordEvent& fromChord,
    const ChordEvent& toChord,
    int fromIdx,
    int toIdx,
    std::vector<VoiceLeadingConnection>& rawGroup,
    const std::vector<SplitResolution::Resolution>& splitResolutions)
{
    const bool isLatestTransition = (toIdx == 0);
    const float genDamp = generationDamping (fromIdx, toIdx);
    if (genDamp <= 0.01f)
        return;

    IntervalSurface::TransitionContext ctx;
    ctx.fromIdx = fromIdx;
    ctx.fromZ = fromChord.zPosition;
    ctx.toZ   = isLatestTransition ? 0.0f : toChord.zPosition;
    ctx.genDamp = genDamp;
    ctx.fromAlpha = fromChord.alpha;
    ctx.toAlpha   = isLatestTransition ? 1.0f : toChord.alpha;
    ctx.isLatestTransition = isLatestTransition;

    drawPairSurfaces (g, ctx, fromChord, toChord, rawGroup);
    drawConvergenceSurfaces (g, ctx, fromChord, toChord, rawGroup, splitResolutions);
}

// 2本の主要声部スレッドで作るリボン（コード辺 -> コード辺）
void HarmonyVisualizerAudioProcessorEditor::drawPairSurfaces (
    juce::Graphics& g,
    const IntervalSurface::TransitionContext& ctx,
    const ChordEvent& fromChord,
    const ChordEvent& toChord,
    std::vector<VoiceLeadingConnection>& rawGroup)
{
    const auto primaryThreads = selectPrimaryThreads (rawGroup);
    if (primaryThreads.size() < 2)
        return;

    auto surfaces = collectSurfaceCandidates (primaryThreads, fromChord, toChord, ctx.fromZ, ctx.toZ, projection);
    if (surfaces.empty())
        return;

    dropRedundantWrapSurface (surfaces, fromChord);

    // トライトーン解決面が他の面の上に鮮やかに乗るよう最後に描画
    std::stable_sort (surfaces.begin(), surfaces.end(),
                      [] (const IntervalSurface::Candidate& lhs, const IntervalSurface::Candidate& rhs)
                      {
                          return static_cast<int> (lhs.isTritoneEvent) < static_cast<int> (rhs.isTritoneEvent);
                      });

    for (const auto& surf : surfaces)
    {
        const auto& connA = primaryThreads[surf.idxA];
        const auto& connB = primaryThreads[surf.idxB];

        const IntervalSurface::Style style = makeSurfaceStyle (ctx,
                                                               getIntervalColour (surf.distFrom, 1.0f),
                                                               getIntervalColour (surf.distTo,   1.0f),
                                                               surf.isTritoneEvent ? 0.55f : 0.22f,
                                                               peakSurfaceOpacity (surf, ctx.isLatestTransition));
        if (style.opacityFrom < 0.004f && style.opacityTo < 0.004f)
            continue;

        const IntervalSurface::Quad quad {
            projection.projectCircleIndex (connA.fromCircleIndex, ctx.fromZ, 1.0f),
            projection.projectCircleIndex (connB.fromCircleIndex, ctx.fromZ, 1.0f),
            projection.projectCircleIndex (connA.toCircleIndex,   ctx.toZ,   1.0f),
            projection.projectCircleIndex (connB.toCircleIndex,   ctx.toZ,   1.0f)
        };

        drawIntervalSurface (g, style, quad);

        recordSurfaceLineTint (connA, style);
        recordSurfaceLineTint (connB, style);
    }
}

// 始点のトライトーンペアが、終点の単音へ収束するリボン（三角形：トライトーン -> 1音）
// 例: B+F -> C、G7 -> C（B->C が接続している場合）。終点が1音なので、ペアのもう一方の音に接続がなくても描く
void HarmonyVisualizerAudioProcessorEditor::drawConvergenceSurfaces (
    juce::Graphics& g,
    const IntervalSurface::TransitionContext& ctx,
    const ChordEvent& fromChord,
    const ChordEvent& toChord,
    const std::vector<VoiceLeadingConnection>& rawGroup,
    const std::vector<SplitResolution::Resolution>& splitResolutions)
{
    const auto ribbons = collectConvergenceRibbons (rawGroup, fromChord, toChord, ctx.fromIdx, splitResolutions);
    if (ribbons.empty())
        return;

    // トライトーン面と同じ基準の濃さから、完全な解決（3度など）ではない分だけ抑える
    const IntervalSurface::Candidate tritoneRef { 0, 0, 6, 0, true, true };
    const float peakOpacity = peakSurfaceOpacity (tritoneRef, ctx.isLatestTransition) * kConvergenceOpacityScale;

    const IntervalSurface::Style style = makeSurfaceStyle (ctx,
                                                           getIntervalColour (6, 1.0f),  // 緊張（トライトーン）
                                                           getIntervalColour (0, 1.0f),  // 1音への収束（同音）
                                                           0.55f,
                                                           peakOpacity);
    if (style.opacityFrom < 0.004f && style.opacityTo < 0.004f)
        return;

    const juce::Point<float> convergencePoint = projection.projectCircleIndex (toChord.circleIndices.front(), ctx.toZ, 1.0f);

    for (const auto& ribbon : ribbons)
    {
        const IntervalSurface::Quad quad {
            projection.projectCircleIndex (ribbon.fromPair.first,  ctx.fromZ, 1.0f),
            projection.projectCircleIndex (ribbon.fromPair.second, ctx.fromZ, 1.0f),
            convergencePoint,
            convergencePoint
        };

        drawIntervalSurface (g, style, quad);

        for (const auto& thread : ribbon.threads)
            recordSurfaceLineTint (thread, style);
    }
}

// トライトーンの2音が別々の世代で解決するリボン（トライトーンペア -> 各音の解決先）
// 例: B+F -> C -> C+E では、B は1世代先の C へ、F は2世代先の E へ解決する。
// 先に解決した声部（B->C）が、その後も手前の世代まで続く（C->C）場合は、リボンの縁もその声部に沿って伸ばし、
// 手前の辺が最新コードの C-E で平らになる多角形（B・F・E・手前の C・奥の C の五角形）にする。
// 声部を手前の世代まで辿れない場合は、解決先の2点が異なる奥行きにある、ねじれた四角形のままにする
void HarmonyVisualizerAudioProcessorEditor::drawSplitResolutionSurfaces (
    juce::Graphics& g,
    const std::deque<ChordEvent>& chords,
    const std::vector<SplitResolution::Resolution>& splitResolutions)
{
    // 解決先のコードの Z 位置とアルファ（最新コードは Z = 0、アルファ = 1）
    auto zOf     = [&] (int idx) noexcept { return (idx == 0) ? 0.0f : chords[static_cast<size_t> (idx)].zPosition; };
    auto alphaOf = [&] (int idx) noexcept { return (idx == 0) ? 1.0f : chords[static_cast<size_t> (idx)].alpha; };

    for (const auto& split : splitResolutions)
    {
        const int earlyGen = split.early.toGenerationIndex;
        const int lateGen  = split.late.toGenerationIndex;
        const auto& fromChord = chords[static_cast<size_t> (split.fromIdx)];
        const bool followsEarlyVoice = (split.earlyChain.size() >= 2);

        const float dampEarly = generationDamping (split.fromIdx, earlyGen);
        const float dampLate  = generationDamping (split.fromIdx, lateGen);
        if (std::max (dampEarly, dampLate) <= 0.01f)
            continue;

        IntervalSurface::TransitionContext ctx;
        ctx.fromIdx = split.fromIdx;
        ctx.fromZ = fromChord.zPosition;
        ctx.fromAlpha = fromChord.alpha;
        ctx.isLatestTransition = (lateGen == 0);
        if (followsEarlyVoice)
        {
            // 手前の辺は、後から解決する声部の世代にそろう
            ctx.toZ       = zOf (lateGen);
            ctx.genDamp   = dampLate;
            ctx.toAlpha   = alphaOf (lateGen);
        }
        else
        {
            ctx.toZ       = 0.5f * (zOf (earlyGen) + zOf (lateGen));
            ctx.genDamp   = 0.5f * (dampEarly + dampLate);
            ctx.toAlpha   = 0.5f * (alphaOf (earlyGen) + alphaOf (lateGen));
        }

        // 先に解決した声部の、手前側の端点（辿れた場合は後から解決する声部と同じ世代、辿れない場合は解決先そのもの）
        const SplitResolution::Node earlyEnd = followsEarlyVoice
            ? split.earlyChain.back()
            : SplitResolution::Node { earlyGen, split.early.toCircleIndex };

        // 解決先の2音の間隔の色（C-E なら長3度）。同音ならスカイブルー
        const int resolvedDist = ChordEvent::circleDistance (earlyEnd.circle, split.late.toCircleIndex);
        const IntervalSurface::Candidate tritoneRef { 0, 0, 6, resolvedDist, true, true };
        const IntervalSurface::Style style = makeSurfaceStyle (ctx,
                                                               getIntervalColour (6, 1.0f),
                                                               getIntervalColour (resolvedDist, 1.0f),
                                                               0.55f,
                                                               peakSurfaceOpacity (tritoneRef, ctx.isLatestTransition));
        if (style.opacityFrom < 0.004f && style.opacityTo < 0.004f)
            continue;

        IntervalSurface::Quad quad {
            projection.projectCircleIndex (split.early.fromCircleIndex, ctx.fromZ,        1.0f),
            projection.projectCircleIndex (split.late.fromCircleIndex,  ctx.fromZ,        1.0f),
            projection.projectCircleIndex (earlyEnd.circle,             zOf (earlyEnd.gen), 1.0f),
            projection.projectCircleIndex (split.late.toCircleIndex,    zOf (lateGen),    1.0f)
        };

        // 経路の途中の点（末尾は手前の辺の端点なので含めない）を、先に解決した声部の縁の経由点にする
        if (followsEarlyVoice)
        {
            for (size_t i = 0; i + 1 < split.earlyChain.size(); ++i)
            {
                const auto& node = split.earlyChain[i];
                quad.waypointsA.push_back (projection.projectCircleIndex (node.circle, zOf (node.gen), 1.0f));
            }
        }

        drawIntervalSurface (g, style, quad);

        recordSurfaceLineTint (split.early, style);
        recordSurfaceLineTint (split.late, style);
    }
}

void HarmonyVisualizerAudioProcessorEditor::recordSurfaceLineTint (
    const VoiceLeadingConnection& conn,
    const IntervalSurface::Style& style)
{
    const IntervalSurface::ThreadKey key { conn.fromGenerationIndex, conn.toGenerationIndex,
                                           conn.fromCircleIndex,     conn.toCircleIndex };
    const float visibility = style.opacityFrom + style.opacityTo;

    // 複数のリボンに接する線は、最も見えやすいリボンの色に合わせる
    const auto existing = surfaceLineTints.find (key);
    if (existing != surfaceLineTints.end() && existing->second.visibility >= visibility)
        return;

    surfaceLineTints[key] = { style.colFrom, style.colTo, visibility };
}

// 継ぎ目ゼロ（Zero-Seam）連続ベクター光膜描画
// 1) 反行トライトーン等で声部線が交差する場合は、厳密な交点 X で2つの凸三角形へ分割
// 2) コード辺同士が交差する特殊な回転ケースも、自己交差なしに2三角形へ分割
// 3) 非交差面は単一の連続4頂点パスとして一括描画（分割筋・葉脈ゼロ）
void HarmonyVisualizerAudioProcessorEditor::drawIntervalSurface (
    juce::Graphics& g,
    const IntervalSurface::Style& style,
    const IntervalSurface::Quad& quad)
{
    juce::Point<float> crossPt;
    float ta = 0.5f, tb = 0.5f;

    // 声部Aの縁が経由点を持つ場合、声部Bの線と交差し得るのは、その最初の線分
    const juce::Point<float> firstA = quad.waypointsA.empty() ? quad.toA : quad.waypointsA.front();

    if (IntervalSurface::findSegmentIntersection (quad.fromA, firstA, quad.fromB, quad.toB, crossPt, ta, tb))
        fillCrossedVoiceSurface (g, style, quad, crossPt, ta, tb);
    else if (IntervalSurface::findSegmentIntersection (quad.fromA, quad.fromB, quad.toA, quad.toB, crossPt, ta, tb))
        fillCrossedChordEdgeSurface (g, style, quad, crossPt);
    else
        fillConvexSurface (g, style, quad);
}

void HarmonyVisualizerAudioProcessorEditor::fillCrossedVoiceSurface (
    juce::Graphics& g,
    const IntervalSurface::Style& style,
    const IntervalSurface::Quad& quad,
    juce::Point<float> crossPt,
    float ta,
    float tb)
{
    const float tCross = juce::jlimit (0.15f, 0.85f, 0.5f * (ta + tb));
    const float alphaCross = (style.opacityFrom + (style.opacityTo - style.opacityFrom) * tCross) * 0.88f;

    // Lobe 1: 始点コード辺 (fromA - fromB) から交点 X へ収束する三角形
    juce::Path lobeFrom;
    lobeFrom.startNewSubPath (quad.fromA);
    lobeFrom.lineTo (quad.fromB);
    lobeFrom.lineTo (crossPt);
    lobeFrom.closeSubPath();

    const juce::Point<float> footFrom = IntervalSurface::projectPointToLine (crossPt, quad.fromA, quad.fromB);

    IntervalSurface::AuroraFill fillFrom;
    fillFrom.axisStart  = footFrom;
    fillFrom.axisEnd    = crossPt;
    fillFrom.tStart     = 0.0f;
    fillFrom.tEnd       = tCross;
    fillFrom.alphaStart = style.opacityFrom;
    fillFrom.alphaEnd   = alphaCross;
    fillFrom.sheenCenter = (quad.fromA + quad.fromB + crossPt) * (1.0f / 3.0f);
    fillFrom.sheenRadius = 0.52f * std::max (quad.fromA.getDistanceFrom (quad.fromB),
                                             footFrom.getDistanceFrom (crossPt));
    fillFrom.tMid       = 0.5f * tCross;
    fillSurfaceWithAurora (g, style, lobeFrom, fillFrom);

    // Lobe 2: 交点 X から終点コード辺 (toB - toA) へ開く図形（経由点がなければ三角形、あれば経由点を含む多角形）
    juce::Path lobeTo;
    lobeTo.startNewSubPath (crossPt);
    lobeTo.lineTo (quad.toB);
    lobeTo.lineTo (quad.toA);
    for (auto it = quad.waypointsA.rbegin(); it != quad.waypointsA.rend(); ++it)
        lobeTo.lineTo (*it);
    lobeTo.closeSubPath();

    juce::Point<float> lobeToVertexSum = crossPt + quad.toA + quad.toB;
    for (const auto& waypoint : quad.waypointsA)
        lobeToVertexSum += waypoint;
    const float lobeToVertexCount = 3.0f + static_cast<float> (quad.waypointsA.size());

    const juce::Point<float> footTo = IntervalSurface::projectPointToLine (crossPt, quad.toA, quad.toB);

    IntervalSurface::AuroraFill fillTo;
    fillTo.axisStart  = crossPt;
    fillTo.axisEnd    = footTo;
    fillTo.tStart     = tCross;
    fillTo.tEnd       = 1.0f;
    fillTo.alphaStart = alphaCross;
    fillTo.alphaEnd   = style.opacityTo;
    fillTo.sheenCenter = lobeToVertexSum * (1.0f / lobeToVertexCount);
    fillTo.sheenRadius = 0.52f * std::max (quad.toA.getDistanceFrom (quad.toB),
                                           footTo.getDistanceFrom (crossPt));
    fillTo.tMid       = 0.5f * (tCross + 1.0f);
    fillSurfaceWithAurora (g, style, lobeTo, fillTo);
}

void HarmonyVisualizerAudioProcessorEditor::fillCrossedChordEdgeSurface (
    juce::Graphics& g,
    const IntervalSurface::Style& style,
    const IntervalSurface::Quad& quad,
    juce::Point<float> crossPt)
{
    // 声部線A（fromA→toA）側と声部線B（fromB→toB）側の2三角形に分け、それぞれ声部線に沿って塗る
    auto fillVoiceTriangle = [&] (juce::Point<float> from,
                                  juce::Point<float> to,
                                  bool crossPointFirst)
    {
        juce::Path tri;
        if (crossPointFirst)
        {
            tri.startNewSubPath (crossPt);
            tri.lineTo (from);
            tri.lineTo (to);
        }
        else
        {
            tri.startNewSubPath (from);
            tri.lineTo (crossPt);
            tri.lineTo (to);
        }
        tri.closeSubPath();

        IntervalSurface::AuroraFill fill;
        fill.axisStart   = from;
        fill.axisEnd     = to;
        fill.tStart      = 0.0f;
        fill.tEnd        = 1.0f;
        fill.alphaStart  = style.opacityFrom;
        fill.alphaEnd    = style.opacityTo;
        fill.sheenCenter = (from + crossPt + to) * (1.0f / 3.0f);
        fill.sheenRadius = 0.45f * from.getDistanceFrom (to);
        fill.tMid        = 0.5f;
        fillSurfaceWithAurora (g, style, tri, fill);
    };

    fillVoiceTriangle (quad.fromA, quad.toA, false);
    fillVoiceTriangle (quad.fromB, quad.toB, true);
}

void HarmonyVisualizerAudioProcessorEditor::fillConvexSurface (
    juce::Graphics& g,
    const IntervalSurface::Style& style,
    const IntervalSurface::Quad& quad)
{
    // 非交差の凸図形：分割なしの単一パス＋両コード辺の平均法線軸グラデーションで滑らかに一括描画
    // （声部Aの縁が途中の世代を経由する場合は、その経由点を含む多角形）
    juce::Path quadPath;
    quadPath.startNewSubPath (quad.fromA);
    for (const auto& waypoint : quad.waypointsA)
        quadPath.lineTo (waypoint);
    quadPath.lineTo (quad.toA);
    quadPath.lineTo (quad.toB);
    quadPath.lineTo (quad.fromB);
    quadPath.closeSubPath();

    const juce::Point<float> midFrom  = (quad.fromA + quad.fromB) * 0.5f;
    const juce::Point<float> midTo    = (quad.toA + quad.toB) * 0.5f;
    const juce::Point<float> centroid = (midFrom + midTo) * 0.5f;
    const juce::Point<float> flowDir  = midTo - midFrom;

    // コード辺の法線（流れの向きに揃える）
    auto orientedEdgeNormal = [&] (juce::Point<float> e1, juce::Point<float> e2) noexcept -> juce::Point<float>
    {
        const juce::Point<float> edge = e2 - e1;
        const float len = edge.getDistanceFromOrigin();
        if (len < 1.0e-4f)
            return {};

        juce::Point<float> n (-edge.y / len, edge.x / len);
        if (n.x * flowDir.x + n.y * flowDir.y < 0.0f)
            n = -n;
        return n;
    };

    juce::Point<float> axisDir = orientedEdgeNormal (quad.fromA, quad.fromB)
                               + orientedEdgeNormal (quad.toA, quad.toB);
    const float axisLen = axisDir.getDistanceFromOrigin();
    if (axisLen > 1.0e-4f)
    {
        axisDir /= axisLen;
    }
    else
    {
        const float flowLen = flowDir.getDistanceFromOrigin();
        axisDir = (flowLen > 1.0e-4f) ? (flowDir / flowLen) : juce::Point<float> (0.0f, -1.0f);
    }

    const float sFrom = (midFrom.x - centroid.x) * axisDir.x + (midFrom.y - centroid.y) * axisDir.y;
    float sTo         = (midTo.x   - centroid.x) * axisDir.x + (midTo.y   - centroid.y) * axisDir.y;
    if (std::abs (sTo - sFrom) < 2.0f)
        sTo = sFrom + 2.0f;

    IntervalSurface::AuroraFill fill;
    fill.axisStart   = centroid + axisDir * sFrom;
    fill.axisEnd     = centroid + axisDir * sTo;
    fill.tStart      = 0.0f;
    fill.tEnd        = 1.0f;
    fill.alphaStart  = style.opacityFrom;
    fill.alphaEnd    = style.opacityTo;
    fill.sheenCenter = centroid;
    fill.sheenRadius = 0.52f * std::max (quad.fromA.getDistanceFrom (quad.toB),
                                         quad.fromB.getDistanceFrom (quad.toA));
    fill.tMid        = 0.5f;
    fillSurfaceWithAurora (g, style, quadPath, fill);
}

// リボン上の位置 tNorm（0=始点コード辺, 1=終点コード辺）での色：和声補間 → 空気遠近法
juce::Colour HarmonyVisualizerAudioProcessorEditor::getSurfaceColour (
    const IntervalSurface::Style& style,
    float tNorm,
    float alpha) const
{
    const float clamped = juce::jlimit (0.0f, 1.0f, tNorm);
    const float zAtT = style.fromZ + (style.toZ - style.fromZ) * clamped;
    const juce::Colour harmonic = HarmonicColour::interpolate (style.colFrom, style.colTo, clamped);
    return applyAerialPerspective (harmonic, zAtT, juce::jlimit (0.0f, 1.0f, alpha), style.aerialResistance);
}

void HarmonyVisualizerAudioProcessorEditor::fillSurfaceWithAurora (
    juce::Graphics& g,
    const IntervalSurface::Style& style,
    const juce::Path& shapePath,
    const IntervalSurface::AuroraFill& fill)
{
    juce::Point<float> axisEnd = fill.axisEnd;
    if (fill.axisStart.getDistanceFrom (axisEnd) < 1.5f)
        axisEnd.y += 1.5f;

    juce::ColourGradient grad (
        getSurfaceColour (style, fill.tStart, fill.alphaStart), fill.axisStart.x, fill.axisStart.y,
        getSurfaceColour (style, fill.tEnd,   fill.alphaEnd),   axisEnd.x,        axisEnd.y,
        false);

    for (int s = 1; s <= kSurfaceInnerStops; ++s)
    {
        const float frac = static_cast<float> (s) / static_cast<float> (kSurfaceInnerStops + 1);
        const float tVal = fill.tStart + (fill.tEnd - fill.tStart) * frac;
        const float aVal = fill.alphaStart + (fill.alphaEnd - fill.alphaStart) * frac;
        grad.addColour (static_cast<double> (frac), getSurfaceColour (style, tVal, aVal));
    }

    g.setGradientFill (grad);
    g.fillPath (shapePath);

    // 分割線を一切作らずに同一パスへ柔らかなラジアル光沢を重ね、ガラス／オーロラ膜の透明感を出す（最新遷移のみ）
    if (! style.isLatestTransition || fill.sheenRadius <= 4.0f)
        return;

    const float sheenAlpha = juce::jlimit (0.0f, 1.0f, kSheenAlphaScale * std::max (fill.alphaStart, fill.alphaEnd));
    if (sheenAlpha < 0.003f)
        return;

    const juce::Colour midCol = getSurfaceColour (style, fill.tMid, 1.0f)
                                    .interpolatedWith (juce::Colours::white, kSheenWhiteMix);
    const juce::Point<float> rimPt = fill.sheenCenter + juce::Point<float> (fill.sheenRadius, 0.0f);
    juce::ColourGradient radialSheen (
        midCol.withAlpha (sheenAlpha), fill.sheenCenter.x, fill.sheenCenter.y,
        midCol.withAlpha (0.0f),       rimPt.x,            rimPt.y,
        true);
    radialSheen.addColour (0.55, midCol.withAlpha (sheenAlpha * 0.38f));
    g.setGradientFill (radialSheen);
    g.fillPath (shapePath);
}

void HarmonyVisualizerAudioProcessorEditor::drawSingleVoiceLeadingThread (
    juce::Graphics& g,
    const VoiceLeadingConnection& conn,
    float fromZ,
    float toZ,
    float fromAlpha,
    float toAlpha,
    bool isLatestTransition)
{
    const juce::Point<float> pFrom = projection.projectCircleIndex (conn.fromCircleIndex, fromZ, 1.0f);
    const juce::Point<float> pTo   = projection.projectCircleIndex (conn.toCircleIndex,   toZ,   1.0f);

    const float midZ = (fromZ + toZ) * 0.5f;
    // ベースラインは奥に行っても細くなりすぎないよう最小スケールを高めに確保
    const float minScale = conn.isBassLine() ? 0.50f : 0.35f;
    const float baseThickness = projection.getProjectedSize (pitchLine_thickness, midZ, minScale);

    float thicknessMultiplier = 1.0f;
    float alphaBoost = 1.0f;
    float aerialResistance = 0.0f;
    juce::Colour rawStartColour = pointColour;
    juce::Colour rawEndColour   = pointColour;

    // 他の遷移と同じ色体系（同音保持ならシアン系、移動なら五度圏距離に応じた調和カラー）を算出
    auto resolveMovementColours = [&] (juce::Colour& outStart, juce::Colour& outEnd)
    {
        if (conn.circleDistance == 0)
        {
            outStart = juce::Colour (0xff7dd3fc);
            outEnd   = juce::Colour (0xff38bdf8);
        }
        else
        {
            const int dist = juce::jlimit (1, 6, conn.circleDistance);
            outStart = pitchLine_colours[static_cast<size_t> (dist)];
            outEnd   = outStart.brighter (0.2f);
        }
    };

    switch (conn.type)
    {
        case VoiceLeadingConnection::Type::BassLine:
        {
            // ルート音（ベースライン）の遷移色は他の遷移と同じ色体系に揃え、
            // 「線の厚み」と「空気遠近への減衰耐性」で進行の骨格を表現する（太すぎずスマートに引き締め）
            thicknessMultiplier = isLatestTransition ? 1.40f : 1.22f;
            alphaBoost = isLatestTransition ? 1.05f : 1.25f;
            aerialResistance = 0.38f;
            resolveMovementColours (rawStartColour, rawEndColour);
            break;
        }
        case VoiceLeadingConnection::Type::PivotNote:
        {
            // 共通音の保持は平行に伸びるクリーンなエレクトリックシアンの光軸
            thicknessMultiplier = isLatestTransition ? 0.92f : 0.72f;
            alphaBoost = 0.90f;
            aerialResistance = 0.10f;
            rawStartColour = juce::Colour (0xff7dd3fc);
            rawEndColour   = juce::Colour (0xff38bdf8);
            break;
        }
        case VoiceLeadingConnection::Type::TritoneResolution:
        {
            // トライトーン解決は緊張色（クリムゾンローズ）から解決色（ミント/シアン）へのグラデーション
            // 霧の奥でも解決の軌跡が微かに発光し続けるよう高い空気遠近耐性を持たせる
            thicknessMultiplier = isLatestTransition ? 1.35f : 1.15f;
            alphaBoost = 1.20f;
            aerialResistance = 0.62f;
            rawStartColour = pitchLine_colours[6]; // クリムゾンローズ（緊張）
            rawEndColour   = pitchLine_colours[1].interpolatedWith (pitchLine_colours[4], 0.45f); // シアン〜ミント（解決）
            break;
        }
        case VoiceLeadingConnection::Type::Stepwise:
        {
            // 半音・全音の近接移動は五度圏距離に応じた鮮やかな調和カラー
            thicknessMultiplier = isLatestTransition ? 0.95f : 0.75f;
            alphaBoost = 1.0f;
            aerialResistance = (conn.circleDistance >= 5) ? 0.30f : 0.0f;
            resolveMovementColours (rawStartColour, rawEndColour);
            break;
        }
        case VoiceLeadingConnection::Type::Converged:
        {
            // 合流ラインは少し繊細な線幅で解決先へ吸い込まれるように描画
            thicknessMultiplier = isLatestTransition ? 0.80f : 0.60f;
            alphaBoost = 0.80f;
            aerialResistance = 0.0f;
            const int dist = juce::jlimit (1, 6, conn.circleDistance > 0 ? conn.circleDistance : 2);
            rawStartColour = pitchLine_colours[static_cast<size_t> (dist)];
            rawEndColour   = pointColour.interpolatedWith (rawStartColour, 0.4f);
            break;
        }
    }

    // 世代スキップ接続（span >= 2）は中間層の視認性を損なわないよう、やや繊細で洗練された線幅にする
    if (conn.isSkippedGeneration())
    {
        thicknessMultiplier *= (conn.generationSpan == 2) ? 0.88f : 0.80f;
        aerialResistance = std::max (aerialResistance, 0.22f);
    }

    // リボンの縁になっている声部線は、リボンの始点側・終点側の色をわずかに混ぜて、リボンと馴染ませる
    // （声部自身の色が主のまま。リボンに接しない線は変化しない）
    const auto tint = surfaceLineTints.find ({ conn.fromGenerationIndex, conn.toGenerationIndex,
                                               conn.fromCircleIndex,     conn.toCircleIndex });
    if (tint != surfaceLineTints.end())
    {
        rawStartColour = rawStartColour.interpolatedWith (tint->second.colFrom, kLineRibbonTintMix);
        rawEndColour   = rawEndColour.interpolatedWith   (tint->second.colTo,   kLineRibbonTintMix);
    }

    const float finalFromAlpha = juce::jlimit (0.0f, 1.0f, fromAlpha * alphaBoost);
    const float finalToAlpha   = juce::jlimit (0.0f, 1.0f, toAlpha   * alphaBoost);
    const float strokeWidth    = std::max (0.75f, baseThickness * thicknessMultiplier);

    // 始点（奥 fromZ）と終点（手前 toZ）それぞれに深度に応じた空気遠近法（彩度低下＋背景スレートブレンド）を適用
    const juce::Colour startColour = applyAerialPerspective (rawStartColour, fromZ, 1.0f, aerialResistance);
    const juce::Colour endColour   = applyAerialPerspective (rawEndColour,   toZ,   1.0f, aerialResistance);

    const juce::Line<float> line (pFrom, pTo);

    // =========================================================================
    // 多層ブルーム（Multi-layer Bloom）＋ 被写界深度（Depth of Field）レンダリング
    // 奥ほどシャープな芯（Core）を溶かし、太く柔らかい拡散光（Halo）の比率を高めてレンズボケを表現する
    // =========================================================================
    const float fromBlur = getDepthOfFieldBlurFactor (fromZ);
    const float toBlur   = getDepthOfFieldBlurFactor (toZ);
    const float avgBlur  = 0.5f * (fromBlur + toBlur);

    auto drawGradientLayer = [&] (float width, float fromAlphaScale, float toAlphaScale)
    {
        juce::ColourGradient grad (
            startColour.withMultipliedAlpha (finalFromAlpha * fromAlphaScale), pFrom.x, pFrom.y,
            endColour.withMultipliedAlpha   (finalToAlpha   * toAlphaScale),   pTo.x,   pTo.y,
            false);
        g.setGradientFill (grad);
        g.drawLine (line, width);
    };

    // Layer 1: 最外層ロングテール裾野（大気中に広がる極めて淡い超広域オーラ）
    // 中心から外側へ向けて幅が指数的・幾何級数的に広がる比率を維持したまま、全体をスマートに縮小
    const float wideTailWidth = strokeWidth * (conn.isBassLine() ? 5.2f : 4.5f) * (1.0f + avgBlur * 0.70f);
    drawGradientLayer (wideTailWidth, 0.065f + fromBlur * 0.055f, 0.085f + toBlur * 0.050f);

    // Layer 2: 外層ソフトハロー（ロングテールの中間裾野を滑らかに繋ぐ柔らかい光彩）
    const float haloWidth = strokeWidth * (conn.isBassLine() ? 2.8f : 2.4f) * (1.0f + avgBlur * 0.55f);
    drawGradientLayer (haloWidth, 0.15f + fromBlur * 0.11f, 0.19f + toBlur * 0.09f);

    // Layer 3: 中間層ソフトガウスローブ（ボケの中核を担う充実した光帯）
    const float bloomWidth = strokeWidth * (conn.isBassLine() ? 1.55f : 1.35f) * (1.0f + avgBlur * 0.38f);
    drawGradientLayer (bloomWidth, 0.36f + fromBlur * 0.08f, 0.44f + toBlur * 0.07f);

    // Layer 4: メインのカラー光線ビーム（奥ではエッジの鋭さを落として周囲のボケに溶け込ませる）
    drawGradientLayer (strokeWidth * 0.75f * (1.0f + avgBlur * 0.15f),
                       0.85f * (1.0f - fromBlur * 0.45f),
                       0.95f * (1.0f - toBlur   * 0.45f));

    // Layer 5: 中心高エネルギーコア（手前はシャープなピントの芯、奥に行くほどボケて消失する）
    const float coreWidth = std::max (0.6f, strokeWidth * 0.30f);
    const float fromFog = getAerialFogFactor (fromZ, aerialResistance);
    const float toFog   = getAerialFogFactor (toZ,   aerialResistance);
    const float fromCoreSharpness = std::max (0.04f, 1.0f - fromBlur * 0.88f);
    const float toCoreSharpness   = std::max (0.04f, 1.0f - toBlur   * 0.88f);

    // 芯線の白飛びを抑え、元の色彩（調和カラー）の深みを主体に残す上品なハイライト
    const juce::Colour coreStart = applyAerialPerspective (
        rawStartColour.interpolatedWith (juce::Colours::white, 0.35f * (1.0f - fromFog * 0.6f)),
        fromZ, finalFromAlpha * 0.82f * fromCoreSharpness, aerialResistance);
    const juce::Colour coreEnd = applyAerialPerspective (
        rawEndColour.interpolatedWith (juce::Colours::white, 0.38f * (1.0f - toFog * 0.6f)),
        toZ, finalToAlpha * 0.90f * toCoreSharpness, aerialResistance);

    juce::ColourGradient coreGrad (
        coreStart, pFrom.x, pFrom.y,
        coreEnd,   pTo.x,   pTo.y,
        false);
    g.setGradientFill (coreGrad);
    g.drawLine (line, coreWidth);

    // Layer 6: 端点（音ノードとの接続部）の結合グロー
    if (isLatestTransition)
    {
        const float dotGlowRadius = strokeWidth * 1.35f;
        g.setColour (endColour.withMultipliedAlpha (finalToAlpha * 0.32f));
        g.fillEllipse (pTo.x - dotGlowRadius, pTo.y - dotGlowRadius, dotGlowRadius * 2.0f, dotGlowRadius * 2.0f);
    }
}

void HarmonyVisualizerAudioProcessorEditor::drawForegroundChordLayer (juce::Graphics& g)
{
    const auto& chordState = chordDetector.getCurrentChordState();
    // 離鍵時も最前面コード全体のアルファは 1.0f を維持し、1つ奥の世代より薄くなる逆転現象を防ぐ
    constexpr float alphaMultiplier = 1.0f;

    if (cachedForegroundNotes != chordState.notes)
    {
        cachedForegroundNotes = chordState.notes;
        cachedForegroundChord = ChordEvent::fromMidiNotes (cachedForegroundNotes);
    }

    cachedForegroundChord.zPosition = 0.0f;
    cachedForegroundChord.alpha = alphaMultiplier;
    cachedForegroundChord.generation = 0;
    const auto& foregroundChord = cachedForegroundChord;

    // 最前面のリング・ガイドドット・インターバル多角形・構成音ポイントを描画
    drawChordRingAndPolygon (g, foregroundChord, alphaMultiplier, true);

    // 最前面（Z=0）の発音中ノート頂点オーラおよび外周12音名ラベルを描画
    const bool showNoteNames = audioProcessor.getShowNoteNames();
    const juce::Font regularFont (juce::FontOptions (labelCircle_fontsize, juce::Font::plain));
    const juce::Font boldFont    (juce::FontOptions (labelCircle_fontsize * 1.06f, juce::Font::bold));

    for (int i = 0; i < 12; ++i)
    {
        const bool isInChord  = foregroundChord.hasCircleIndex (i);
        const bool isSounding = chordDetector.isCircleIndexSounding (i);
        const bool isBass     = (i == foregroundChord.bassCircleIndex);

        if (isSounding)
        {
            const juce::Colour glowBase = isBass ? pointColour_root : juce::Colour (0xff38bdf8);

            // リング上の頂点ポイントに発音中の光彩オーラを付与（音名ラベル非表示時でも維持）
            const auto ringPt = projection.projectCircleIndex (i, 0.0f, 1.0f);
            const float ptHaloRadius = pitchPoint_radius * 2.6f;
            juce::ColourGradient ptGlow (
                glowBase.withAlpha (0.45f), ringPt.x, ringPt.y,
                glowBase.withAlpha (0.0f),  ringPt.x + ptHaloRadius, ringPt.y,
                true);
            ptGlow.addColour (0.45, glowBase.withAlpha (0.20f));
            g.setGradientFill (ptGlow);
            g.fillEllipse (ringPt.x - ptHaloRadius, ringPt.y - ptHaloRadius, ptHaloRadius * 2.0f, ptHaloRadius * 2.0f);
        }

        if (!showNoteNames)
            continue;

        const auto p = projection.projectCircleIndex (i, 0.0f, 1.1f);
        const juce::Rectangle<float> labelBounds (p.x - labelCircle_size * 0.5f,
                                                 p.y - labelCircle_size * 0.5f,
                                                 labelCircle_size,
                                                 labelCircle_size);

        if (isSounding)
        {
            // 現在押鍵中（またはペダル保持中）のアクティブ音：外周ネオングロー＋太字ハイライト
            const juce::Colour glowBase = isBass ? pointColour_root : juce::Colour (0xff38bdf8);

            const float glowRadius = labelCircle_size * 0.62f;
            juce::ColourGradient labelGlow (
                glowBase.withAlpha (0.36f), p.x, p.y,
                glowBase.withAlpha (0.0f),  p.x + glowRadius, p.y,
                true);
            labelGlow.addColour (0.45, glowBase.withAlpha (0.16f));
            g.setGradientFill (labelGlow);
            g.fillEllipse (p.x - glowRadius, p.y - glowRadius, glowRadius * 2.0f, glowRadius * 2.0f);

            g.setFont (boldFont);
            g.setColour (juce::Colours::white);
            g.drawText (circleNoteNames[i], labelBounds, juce::Justification::centred);
        }
        else
        {
            // 離鍵後の確定構成音はクリーンな通常ハイライト（発光なし）、非構成音は控えめなグレー
            g.setFont (regularFont);
            const juce::Colour textColour = isInChord ? pointColour.withAlpha (0.88f) : inactiveNoteColour;
            g.setColour (textColour);
            g.drawText (circleNoteNames[i], labelBounds, juce::Justification::centred);
        }
    }
}

void HarmonyVisualizerAudioProcessorEditor::drawChordRingAndPolygon (
    juce::Graphics& g,
    const ChordEvent& chord,
    float effectiveAlpha,
    bool isForeground)
{
    const float z = chord.zPosition;
    const float dofBlur = isForeground ? 0.0f : getDepthOfFieldBlurFactor (z);
    const float projectedRadius = projection.getProjectedRadius (z);
    const float projectedDiameter = projectedRadius * 2.0f;
    const float ringThickness = projection.getProjectedSize (circleThickness, z, 0.35f);

    // 1. 深度 Z における五度圏リング（空気遠近＋被写界深度により奥のリングほど柔らかくボケて霞む）
    if (audioProcessor.getShowGuides())
    {
        const float ringAlpha = isForeground ? 1.0f : juce::jlimit (0.10f, 0.65f, effectiveAlpha * 0.78f);
        if (!isForeground && dofBlur > 0.05f)
        {
            const juce::Colour ringBlurCol = applyAerialPerspective (
                circleColour.brighter (0.08f), z, ringAlpha * 0.38f * dofBlur, 0.15f);
            g.setColour (ringBlurCol);
            g.drawEllipse (circleCenter.x - projectedRadius,
                           circleCenter.y - projectedRadius,
                           projectedDiameter,
                           projectedDiameter,
                           ringThickness * (1.0f + dofBlur * 1.9f));
        }

        const float ringCoreAlpha = isForeground ? 1.0f : ringAlpha * (1.0f - dofBlur * 0.48f);
        const juce::Colour ringCol = isForeground
            ? circleColour
            : applyAerialPerspective (circleColour.brighter (0.08f), z, ringCoreAlpha, 0.15f);
        g.setColour (ringCol);
        g.drawEllipse (circleCenter.x - projectedRadius,
                       circleCenter.y - projectedRadius,
                       projectedDiameter,
                       projectedDiameter,
                       ringThickness);
    }

    // 2. 最前面のみ12音位置の控えめなガイドドットを描画
    if (isForeground && audioProcessor.getShowGuideDots())
    {
        const float guideDotRadius = pitchPoint_radius * 0.35f;
        const float guideDotDiameter = guideDotRadius * 2.0f;
        for (int i = 0; i < 12; ++i)
        {
            if (!chord.hasCircleIndex (i))
            {
                const auto p = projection.projectCircleIndex (i, 0.0f, 1.0f);
                g.setColour (inactiveDotColour);
                g.fillEllipse (p.x - guideDotRadius, p.y - guideDotRadius, guideDotDiameter, guideDotDiameter);
            }
        }
    }

    if (chord.circleIndices.empty())
        return;

    const float defaultLineThickness = projection.getProjectedSize (pitchLine_thickness, z, 0.3f);
    const float ptRadius = projection.getProjectedSize (pitchPoint_radius, z, 0.35f);

    // 3. 構成音間のインターバル線と頂点ポイントを透視投影座標＋空気遠近法で描画
    // 安定音程（dist=1..4）は奥へ行くほど霞んで背景に溶け込み、
    // トライトーン（dist=6）や短2度（dist=5）の緊張音程は空気遠近に耐性を持ち霧の奥でも微かに発光し続ける
    for (size_t i = 0; i < chord.circleIndices.size(); ++i)
    {
        const int idxA = chord.circleIndices[i];
        const juce::Point<float> startPoint = projection.projectCircleIndex (idxA, z, 1.0f);

        for (size_t j = i + 1; j < chord.circleIndices.size(); ++j)
        {
            const int idxB = chord.circleIndices[j];
            const int dist = ChordEvent::circleDistance (idxA, idxB);

            const juce::Point<float> endPoint = projection.projectCircleIndex (idxB, z, 1.0f);
            const juce::Line<float> intervalLine (startPoint, endPoint);

            const juce::Colour baseIntervalCol = getIntervalColour (dist, 1.0f);

            float lineAlpha = effectiveAlpha;
            // 最前面コードは発光ブルームを付加せず、線幅のみ適度に太くしてクリーンに際立たせる
            float lineThickness = isForeground ? (defaultLineThickness * 1.35f) : defaultLineThickness;
            float aerialResistance = 0.0f;

            if (!isForeground)
            {
                if (dist == 6) // トライトーン（最大緊張）: ペアごとに未解決なら空気遠近耐性(0.65)と発光を持続、解決済みなら落ち着かせる
                {
                    const bool pairResolved = chord.isTritonePairResolved (idxA, idxB);
                    if (!pairResolved)
                    {
                        lineAlpha = juce::jlimit (0.0f, 1.0f, effectiveAlpha * 1.65f);
                        lineThickness = projection.getProjectedSize (pitchLine_thickness * 1.5f, z, 0.45f);
                        aerialResistance = 0.65f;
                    }
                    else
                    {
                        // 既に解決したトライトーンペアは発光を消し、安定音程に近い落ち着いた輝度へ減衰
                        lineAlpha = effectiveAlpha * 0.72f;
                        lineThickness = projection.getProjectedSize (pitchLine_thickness * 1.1f, z, 0.35f);
                        aerialResistance = 0.15f;
                    }
                }
                else if (dist == 5) // 半音緊張（短2度/長7度）: 中程度の空気遠近耐性
                {
                    lineAlpha = juce::jlimit (0.0f, 1.0f, effectiveAlpha * 1.32f);
                    lineThickness = projection.getProjectedSize (pitchLine_thickness * 1.25f, z, 0.40f);
                    aerialResistance = 0.35f;
                }
                else // 安定音程（完全5度/4度、長短3度/6度など）: 空気遠近で奥の霧へ滑らかに減衰
                {
                    lineAlpha = effectiveAlpha * 0.62f;
                    aerialResistance = 0.0f;
                }

                // 被写界深度（DoF）ソフトガウスブラー層：ロングテール比率を維持して全体を細く引き締め
                const float outerBlurWidth = lineThickness * (2.2f + dofBlur * 2.0f);
                const float outerBlurAlpha = lineAlpha * ((dist == 6) ? 0.24f : 0.16f) * (0.35f + dofBlur * 0.65f);
                g.setColour (applyAerialPerspective (baseIntervalCol, z, outerBlurAlpha, aerialResistance));
                g.drawLine (intervalLine, outerBlurWidth);

                const float midBlurWidth = lineThickness * (1.3f + dofBlur * 0.9f);
                const float midBlurAlpha = lineAlpha * 0.42f * (0.4f + dofBlur * 0.6f);
                g.setColour (applyAerialPerspective (baseIntervalCol, z, midBlurAlpha, aerialResistance));
                g.drawLine (intervalLine, midBlurWidth);
            }

            // 中心の芯：手前（Z=0）は100%シャープ、奥に行くほど芯のアルファを落としてボケに溶かす
            const float coreLineAlpha = isForeground
                ? lineAlpha
                : lineAlpha * (1.0f - dofBlur * 0.62f);
            const juce::Colour finalLineCol = isForeground
                ? getIntervalColour (dist, coreLineAlpha)
                : applyAerialPerspective (baseIntervalCol, z, coreLineAlpha, aerialResistance);

            g.setColour (finalLineCol);
            g.drawLine (intervalLine, lineThickness);
        }

        const bool isRoot = (idxA == chord.bassCircleIndex);
        const juce::Colour rawPtColour = isRoot ? pointColour_root : pointColour;
        const float ptResistance = isRoot ? 0.35f : 0.0f;

        if (!isForeground && dofBlur > 0.05f)
        {
            // 奥の頂点ポイントの玉ボケ（Bokeh）ハロー
            const float bokehRadius = ptRadius * (1.35f + dofBlur * 1.15f);
            const juce::Colour bokehCol = applyAerialPerspective (
                rawPtColour, z, effectiveAlpha * 0.36f * dofBlur, ptResistance);
            g.setColour (bokehCol);
            g.fillEllipse (startPoint.x - bokehRadius, startPoint.y - bokehRadius, bokehRadius * 2.0f, bokehRadius * 2.0f);
        }

        const float ptCoreAlpha = isForeground ? effectiveAlpha : effectiveAlpha * (1.0f - dofBlur * 0.48f);
        const juce::Colour finalPtColour = isForeground
            ? rawPtColour.withMultipliedAlpha (ptCoreAlpha)
            : applyAerialPerspective (rawPtColour, z, ptCoreAlpha, ptResistance);

        // 最前面の頂点ノードも光彩を乗せず、太くなった線幅に合わせて少しだけ大きく描画
        const float drawPtRadius = isForeground ? (ptRadius * 1.20f) : ptRadius;
        g.setColour (finalPtColour);
        g.fillEllipse (startPoint.x - drawPtRadius, startPoint.y - drawPtRadius, drawPtRadius * 2.0f, drawPtRadius * 2.0f);
    }
}

void HarmonyVisualizerAudioProcessorEditor::resized()
{
    drawingArea = getLocalBounds().toFloat().reduced (0.0f);
    
    // 五度圏の中央配置は常に維持（サイドドロワー表示時もメイン領域のシフトは行わない）
    circleCenter = drawingArea.getCentre();
    circleRadius = juce::jmin (drawingArea.getWidth(), drawingArea.getHeight()) * 0.4f;
    circleDiameter = 2.0f * circleRadius;
    circleThickness = 0.02f / 3.0f * circleRadius;

    // ウィンドウサイズに応じて3D透視投影の基準パラメータを更新
    projection.setViewport (circleCenter, circleRadius, 0.28f);
    
    labelCircle_size = 0.15f * circleRadius;
    labelCircle_fontsize = 0.1f * circleRadius;
    
    pitchLine_thickness = 0.01f * circleRadius;
    
    pitchPoint_radius = 0.02f * circleRadius;
    pitchPoint_diameter = 2.0f * pitchPoint_radius;

    // 右上の歯車アイコンボタン領域
    constexpr float gearBtnSize = 28.0f;
    constexpr float gearMargin = 10.0f;
    gearButtonBounds = juce::Rectangle<float> (static_cast<float> (getWidth()) - gearBtnSize - gearMargin,
                                               gearMargin,
                                               gearBtnSize,
                                               gearBtnSize);

    updateSettingsModalLayout();
}

void HarmonyVisualizerAudioProcessorEditor::syncSettingsFromProcessor()
{
    const int historySize = audioProcessor.getMaxHistorySize();
    const double quantizeMs = audioProcessor.getQuantizeWindowMs();
    const double arpeggioMs = audioProcessor.getArpeggioThresholdMs();

    chordHistory.setMaxHistorySize (static_cast<size_t> (historySize));
    chordDetector.setQuantizeWindowMs (quantizeMs);
    chordDetector.setArpeggioThresholdMs (arpeggioMs);

    historySizeSlider.setValue (static_cast<double> (historySize), juce::dontSendNotification);
    quantizeWindowSlider.setValue (quantizeMs, juce::dontSendNotification);
    arpeggioThresholdSlider.setValue (arpeggioMs, juce::dontSendNotification);

    showIntervalSurfacesToggle.setToggleState (audioProcessor.getShowIntervalSurfaces(), juce::dontSendNotification);
    showVoiceLeadingToggle.setToggleState (audioProcessor.getShowVoiceLeading(), juce::dontSendNotification);
    showPastChordsToggle.setToggleState (audioProcessor.getShowPastChords(), juce::dontSendNotification);
    showGuidesToggle.setToggleState (audioProcessor.getShowGuides(), juce::dontSendNotification);
    showNoteNamesToggle.setToggleState (audioProcessor.getShowNoteNames(), juce::dontSendNotification);
    showGuideDotsToggle.setToggleState (audioProcessor.getShowGuideDots(), juce::dontSendNotification);

    lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
}

namespace
{
    constexpr int kSettingsScrollBarGutter        = 6; // 5px スクロールバー + 1px 余白を常に確保し、スクロール有無による横幅ズレを防止
    constexpr int kSettingsLeftPad                = 14;
    constexpr int kSettingsRightPad               = 8; // kSettingsScrollBarGutter(6) + 8 = 14 でヘッダー/フッターと左右対称
    constexpr int kSettingsContentTopPad          = 6;
    constexpr int kSettingsSliderRowStep          = 44;
    constexpr int kSettingsLayersSectionGap       = 10;
    constexpr int kSettingsLayersHeaderH          = 24;
    constexpr int kSettingsLayersToggleGap        = 4;
    constexpr int kSettingsToggleH                = 20;
    constexpr int kSettingsToggleStep             = 23;
    constexpr int kSettingsContentBottomPad       = 8;

    constexpr int kSettingsLayersSectionTop       = kSettingsContentTopPad + kSettingsSliderRowStep * 3 + kSettingsLayersSectionGap; // 148
    constexpr int kSettingsLayersHeaderTop        = kSettingsLayersSectionTop + 2; // 150
    constexpr int kSettingsToggleTop              = kSettingsLayersHeaderTop + kSettingsLayersHeaderH + kSettingsLayersToggleGap; // 178
    constexpr int kSettingsCollapsedContentHeight = kSettingsLayersHeaderTop + kSettingsLayersHeaderH + kSettingsContentBottomPad; // 182
    constexpr int kSettingsExpandedContentHeight  = kSettingsToggleTop + kSettingsToggleStep * 5 + kSettingsToggleH + kSettingsContentBottomPad; // 321
}

juce::Rectangle<float> HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::getLayersHeaderBounds() const noexcept
{
    const float w = static_cast<float> (getWidth());
    return juce::Rectangle<float> (8.0f,
                                   static_cast<float> (kSettingsLayersHeaderTop),
                                   juce::jmax (0.0f, w - 10.0f),
                                   static_cast<float> (kSettingsLayersHeaderH));
}

void HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::setExpanded (bool shouldExpand)
{
    if (expanded == shouldExpand)
        return;

    expanded = shouldExpand;
    repaint();
}

void HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::paint (juce::Graphics& g)
{
    const float contentX = static_cast<float> (kSettingsLeftPad);
    const float contentW = static_cast<float> (getWidth() - kSettingsLeftPad - kSettingsRightPad);
    if (contentW <= 0.0f)
        return;

    const float baseTop = static_cast<float> (kSettingsContentTopPad);
    const float rowStep = static_cast<float> (kSettingsSliderRowStep);

    g.setFont (juce::FontOptions (11.0f));
    g.setColour (juce::Colour (0xffcbd5e1));
    g.drawText ("History Generations",
                juce::Rectangle<float> (contentX, baseTop, contentW, 16.0f),
                juce::Justification::centredLeft, false);

    g.drawText ("Quantize Window",
                juce::Rectangle<float> (contentX, baseTop + rowStep, contentW, 16.0f),
                juce::Justification::centredLeft, false);

    g.drawText ("Arpeggio Window",
                juce::Rectangle<float> (contentX, baseTop + rowStep * 2.0f, contentW, 16.0f),
                juce::Justification::centredLeft, false);

    // セクション区切り線 ＆ 折りたたみ可能な表示レイヤー設定見出し
    const float layersSectionTop = static_cast<float> (kSettingsLayersSectionTop);
    g.setColour (juce::Colour (0xff2a3245).withAlpha (0.8f));
    g.drawHorizontalLine (static_cast<int> (layersSectionTop),
                          12.0f,
                          static_cast<float> (getWidth()) - 6.0f);

    const juce::Rectangle<float> headerBounds = getLayersHeaderBounds();
    if (isLayersHeaderHovered)
    {
        g.setColour (juce::Colours::white.withAlpha (0.06f));
        g.fillRoundedRectangle (headerBounds, 4.0f);
    }

    g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
    g.setColour (isLayersHeaderHovered ? juce::Colour (0xffcbd5e1) : juce::Colour (0xff94a3b8));
    g.drawText ("DISPLAY LAYERS",
                juce::Rectangle<float> (contentX, headerBounds.getY(), contentW - 18.0f, headerBounds.getHeight()),
                juce::Justification::centredLeft, false);

    // 開閉状態を示すシェブロンアイコン（右向き: 折りたたみ / 下向き: 展開）
    const float cx = contentX + contentW - 7.0f;
    const float cy = headerBounds.getCentreY();
    juce::Path chevron;
    if (expanded)
    {
        chevron.startNewSubPath (cx - 3.5f, cy - 1.5f);
        chevron.lineTo (cx, cy + 2.2f);
        chevron.lineTo (cx + 3.5f, cy - 1.5f);
    }
    else
    {
        chevron.startNewSubPath (cx - 1.8f, cy - 3.5f);
        chevron.lineTo (cx + 2.0f, cy);
        chevron.lineTo (cx - 1.8f, cy + 3.5f);
    }
    g.strokePath (chevron, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::mouseMove (const juce::MouseEvent& event)
{
    const bool hovered = getLayersHeaderBounds().contains (event.position);
    if (hovered != isLayersHeaderHovered)
    {
        isLayersHeaderHovered = hovered;
        setMouseCursor (isLayersHeaderHovered ? juce::MouseCursor::PointingHandCursor
                                              : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::mouseExit (const juce::MouseEvent& event)
{
    juce::ignoreUnused (event);
    if (isLayersHeaderHovered)
    {
        isLayersHeaderHovered = false;
        setMouseCursor (juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void HarmonyVisualizerAudioProcessorEditor::SettingsContentComponent::mouseDown (const juce::MouseEvent& event)
{
    if (getLayersHeaderBounds().contains (event.position) && onToggleDisplayLayers)
        onToggleDisplayLayers();
}

void HarmonyVisualizerAudioProcessorEditor::setSettingsModalOpen (bool shouldOpen)
{
    if (isSettingsModalOpen == shouldOpen)
        return;

    isSettingsModalOpen = shouldOpen;
    if (isSettingsModalOpen)
        syncSettingsFromProcessor();

    updateSettingsModalLayout();
    repaint();
}

void HarmonyVisualizerAudioProcessorEditor::updateSettingsModalLayout()
{
    const float w = static_cast<float> (getWidth());
    const float h = static_cast<float> (getHeight());

    // 右端からスライドインするスリムなサイドドロワー（インスペクターパネル）
    const float drawerW = juce::jlimit (200.0f, 250.0f, w * 0.48f);
    const float slideOffsetX = (1.0f - settingsModalAlpha) * drawerW;

    modalCardBounds = juce::Rectangle<float> (w - drawerW + slideOffsetX,
                                              0.0f,
                                              drawerW,
                                              h);

    modalCloseButtonBounds = juce::Rectangle<float> (modalCardBounds.getRight() - 36.0f,
                                                     12.0f,
                                                     24.0f,
                                                     24.0f);

    const bool showControls = (settingsModalAlpha > 0.05f);
    settingsViewport.setVisible (showControls);
    resetSettingsButton.setVisible (showControls);

    settingsViewport.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);
    resetSettingsButton.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);

    if (showControls)
    {
        settingsViewport.setAlpha (settingsModalAlpha);
        resetSettingsButton.setAlpha (settingsModalAlpha);

        const int resetBtnH = 24;
        const int resetBtnY = static_cast<int> (std::round (modalCardBounds.getBottom() - 74.0f));
        const int btnX = static_cast<int> (std::round (modalCardBounds.getX() + 14.0f));
        const int btnW = static_cast<int> (std::round (modalCardBounds.getWidth() - 28.0f));
        resetSettingsButton.setBounds (btnX, resetBtnY, btnW, resetBtnH);

        const int vpX = static_cast<int> (std::round (modalCardBounds.getX()));
        const int vpY = static_cast<int> (std::round (modalCardBounds.getY() + 45.0f));
        const int vpW = static_cast<int> (std::round (modalCardBounds.getWidth()));
        const int vpH = juce::jmax (0, resetBtnY - 6 - vpY);
        settingsViewport.setBounds (vpX, vpY, vpW, vpH);

        const bool showLayerToggles = settingsContent.isExpanded();
        showIntervalSurfacesToggle.setVisible (showLayerToggles);
        showVoiceLeadingToggle.setVisible (showLayerToggles);
        showPastChordsToggle.setVisible (showLayerToggles);
        showGuidesToggle.setVisible (showLayerToggles);
        showNoteNamesToggle.setVisible (showLayerToggles);
        showGuideDotsToggle.setVisible (showLayerToggles);

        const int contentHeight = showLayerToggles ? kSettingsExpandedContentHeight : kSettingsCollapsedContentHeight;
        const int innerW = juce::jmax (1, vpW - kSettingsScrollBarGutter);

        if (settingsContent.getWidth() != innerW || settingsContent.getHeight() != contentHeight)
        {
            settingsContent.setSize (innerW, contentHeight);

            const int contentX = kSettingsLeftPad;
            const int contentW = juce::jmax (1, innerW - kSettingsLeftPad - kSettingsRightPad);

            historySizeSlider.setBounds (contentX, kSettingsContentTopPad + 16, contentW, 22);
            quantizeWindowSlider.setBounds (contentX, kSettingsContentTopPad + kSettingsSliderRowStep + 16, contentW, 22);
            arpeggioThresholdSlider.setBounds (contentX, kSettingsContentTopPad + kSettingsSliderRowStep * 2 + 16, contentW, 22);

            if (showLayerToggles)
            {
                showIntervalSurfacesToggle.setBounds (contentX, kSettingsToggleTop, contentW, kSettingsToggleH);
                showVoiceLeadingToggle.setBounds (contentX, kSettingsToggleTop + kSettingsToggleStep, contentW, kSettingsToggleH);
                showPastChordsToggle.setBounds (contentX, kSettingsToggleTop + kSettingsToggleStep * 2, contentW, kSettingsToggleH);
                showGuidesToggle.setBounds (contentX, kSettingsToggleTop + kSettingsToggleStep * 3, contentW, kSettingsToggleH);
                showNoteNamesToggle.setBounds (contentX, kSettingsToggleTop + kSettingsToggleStep * 4, contentW, kSettingsToggleH);
                showGuideDotsToggle.setBounds (contentX, kSettingsToggleTop + kSettingsToggleStep * 5, contentW, kSettingsToggleH);
            }
        }
    }
}

void HarmonyVisualizerAudioProcessorEditor::drawSettingsGearButton (juce::Graphics& g)
{
    // ドロワー展開時はヘッダー右上の閉じる（×）ボタンにスムーズにバトンタッチする
    const float visibilityAlpha = juce::jlimit (0.0f, 1.0f, 1.0f - settingsModalAlpha * 1.4f);
    if (visibilityAlpha <= 0.01f)
        return;

    const float bgAlpha = (isGearButtonHovered ? 0.18f : 0.08f) * visibilityAlpha;
    g.setColour (juce::Colours::white.withAlpha (bgAlpha));
    g.fillRoundedRectangle (gearButtonBounds, 6.0f);

    if (isGearButtonHovered)
    {
        g.setColour (juce::Colour (0xff38bdf8).withAlpha (0.35f * visibilityAlpha));
        g.drawRoundedRectangle (gearButtonBounds, 6.0f, 1.0f);
    }

    const juce::Point<float> c = gearButtonBounds.getCentre();
    const float outerR = gearButtonBounds.getWidth() * 0.30f;
    const float innerR = outerR * 0.72f;
    const float holeR  = outerR * 0.36f;
    constexpr int numTeeth = 8;

    juce::Path gearPath;
    const int totalSteps = numTeeth * 4;
    for (int i = 0; i < totalSteps; ++i)
    {
        const float angle = static_cast<float> (i) * juce::MathConstants<float>::twoPi / static_cast<float> (totalSteps);
        const bool isOuter = ((i % 4) == 0 || (i % 4) == 1);
        const float r = isOuter ? outerR : innerR;
        const float px = c.x + std::cos (angle) * r;
        const float py = c.y + std::sin (angle) * r;
        if (i == 0)
            gearPath.startNewSubPath (px, py);
        else
            gearPath.lineTo (px, py);
    }
    gearPath.closeSubPath();
    gearPath.addCentredArc (c.x, c.y, holeR, holeR, 0.0f, 0.0f, juce::MathConstants<float>::twoPi, true);
    gearPath.closeSubPath();
    gearPath.setUsingNonZeroWinding (false);

    const juce::Colour iconColour = (isGearButtonHovered
        ? juce::Colour (0xfff1f5f9)
        : inactiveNoteColour.brighter (0.25f)).withMultipliedAlpha (visibilityAlpha);
    g.setColour (iconColour);
    g.fillPath (gearPath);
}

void HarmonyVisualizerAudioProcessorEditor::drawSettingsModalOverlay (juce::Graphics& g)
{
    const float a = juce::jlimit (0.0f, 1.0f, settingsModalAlpha);

    // 1. ドロワー左外側のソフトドロップシャドウ（全画面暗転バックドロップは廃止し、ライブプレビュー性を維持）
    const float shadowWidth = 24.0f;
    juce::ColourGradient shadowGrad (
        juce::Colour (0xff07090e).withAlpha (0.0f),  modalCardBounds.getX() - shadowWidth, 0.0f,
        juce::Colour (0xff07090e).withAlpha (0.48f * a), modalCardBounds.getX(), 0.0f,
        false);
    g.setGradientFill (shadowGrad);
    g.fillRect (modalCardBounds.getX() - shadowWidth,
                modalCardBounds.getY(),
                shadowWidth,
                modalCardBounds.getHeight());

    // 2. 右端サイドドロワー本体（半透明 Dark Slate ガラス調サーフェス）
    g.setColour (juce::Colour (0xff161b28).withAlpha (0.86f * a));
    g.fillRect (modalCardBounds);

    // 左端の境界線（ボーダー）と微かなインナーハイライト
    g.setColour (juce::Colour (0xff334155).withAlpha (0.88f * a));
    g.drawLine (modalCardBounds.getX(), modalCardBounds.getY(),
                modalCardBounds.getX(), modalCardBounds.getBottom(), 1.2f);

    g.setColour (juce::Colour (0xff38bdf8).withAlpha (0.14f * a));
    g.drawLine (modalCardBounds.getX() + 1.0f, modalCardBounds.getY(),
                modalCardBounds.getX() + 1.0f, modalCardBounds.getBottom(), 1.0f);

    // 3. ヘッダータイトルと閉じるボタン（×）
    const float contentX = modalCardBounds.getX() + 14.0f;
    const float contentW = modalCardBounds.getWidth() - 28.0f;

    const juce::Rectangle<float> headerArea (contentX,
                                             modalCardBounds.getY() + 11.0f,
                                             contentW - 28.0f,
                                             26.0f);
    g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
    g.setColour (juce::Colour (0xfff1f5f9).withAlpha (a));
    g.drawText ("Settings", headerArea, juce::Justification::centredLeft, false);

    // ヘッダー区切り線
    const float headerLineY = modalCardBounds.getY() + 44.0f;
    g.setColour (juce::Colour (0xff2a3245).withAlpha (a));
    g.drawHorizontalLine (static_cast<int> (headerLineY),
                          modalCardBounds.getX() + 12.0f,
                          modalCardBounds.getRight() - 12.0f);

    // 閉じる（×）ボタン
    if (isCloseButtonHovered)
    {
        g.setColour (juce::Colours::white.withAlpha (0.14f * a));
        g.fillRoundedRectangle (modalCloseButtonBounds, 5.0f);
    }
    g.setColour ((isCloseButtonHovered ? juce::Colour (0xfff8fafc) : juce::Colour (0xff94a3b8)).withAlpha (a));
    const juce::Point<float> closeCenter = modalCloseButtonBounds.getCentre();
    const float crossHalf = 4.5f;
    g.drawLine (closeCenter.x - crossHalf, closeCenter.y - crossHalf,
                closeCenter.x + crossHalf, closeCenter.y + crossHalf, 1.6f);
    g.drawLine (closeCenter.x + crossHalf, closeCenter.y - crossHalf,
                closeCenter.x - crossHalf, closeCenter.y + crossHalf, 1.6f);

    // 4. フッター区切り線 ＆ About（バージョン・ビルド情報）表示
    // （各スライダー・トグル項目のラベルは settingsViewport 内の SettingsContentComponent::paint で描画）
    const float footerLineY = modalCardBounds.getBottom() - 44.0f;
    g.setColour (juce::Colour (0xff2a3245).withAlpha (a));
    g.drawHorizontalLine (static_cast<int> (footerLineY),
                          modalCardBounds.getX() + 12.0f,
                          modalCardBounds.getRight() - 12.0f);

    const juce::Rectangle<float> aboutBounds (contentX,
                                              modalCardBounds.getBottom() - 36.0f,
                                              contentW,
                                              28.0f);
    g.setFont (juce::FontOptions (10.5f, juce::Font::bold));
    g.setColour (juce::Colour (0xff94a3b8).withAlpha (a));
    const juce::String versionTitle = "MeLoom v" + juce::String (ProjectInfo::versionString);
    g.drawText (versionTitle, aboutBounds.withHeight (14.0f), juce::Justification::centredLeft, false);

    g.setFont (juce::FontOptions (9.5f));
    g.setColour (juce::Colour (0xff64748b).withAlpha (a));
#if JUCE_DEBUG || defined(_DEBUG) || defined(DEBUG)
    const juce::String buildInfo = "Debug Build (" + juce::String (__DATE__) + ")";
#else
    const juce::String buildInfo = "Release Build (" + juce::String (__DATE__) + ")";
#endif
    g.drawText (buildInfo, aboutBounds.withTrimmedTop (14.0f), juce::Justification::centredLeft, false);
}

void HarmonyVisualizerAudioProcessorEditor::mouseDown (const juce::MouseEvent& event)
{
    const juce::Point<float> pos = event.position;

    if (isSettingsModalOpen)
    {
        if (modalCloseButtonBounds.contains (pos) || gearButtonBounds.contains (pos) || !modalCardBounds.contains (pos))
        {
            setSettingsModalOpen (false);
            return;
        }
    }
    else if (gearButtonBounds.contains (pos))
    {
        setSettingsModalOpen (true);
        return;
    }
}

void HarmonyVisualizerAudioProcessorEditor::mouseMove (const juce::MouseEvent& event)
{
    const juce::Point<float> pos = event.position;
    const bool newGearHover = !isSettingsModalOpen && gearButtonBounds.contains (pos);
    const bool newCloseHover = isSettingsModalOpen && (modalCloseButtonBounds.contains (pos) || gearButtonBounds.contains (pos));

    if (newGearHover != isGearButtonHovered || newCloseHover != isCloseButtonHovered)
    {
        isGearButtonHovered = newGearHover;
        isCloseButtonHovered = newCloseHover;
        setMouseCursor ((isGearButtonHovered || isCloseButtonHovered)
                            ? juce::MouseCursor::PointingHandCursor
                            : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void HarmonyVisualizerAudioProcessorEditor::mouseExit (const juce::MouseEvent& event)
{
    juce::ignoreUnused (event);
    if (isGearButtonHovered || isCloseButtonHovered)
    {
        isGearButtonHovered = false;
        isCloseButtonHovered = false;
        setMouseCursor (juce::MouseCursor::NormalCursor);
        repaint();
    }
}
