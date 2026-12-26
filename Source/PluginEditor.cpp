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
        addChildComponent (slider);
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

    resetSettingsButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff242c3d));
    resetSettingsButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff334155));
    resetSettingsButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffcbd5e1));
    resetSettingsButton.onClick = [this]()
    {
        audioProcessor.resetSettingsToDefaults();
        syncSettingsFromProcessor();
    };
    addAndMakeVisible (resetSettingsButton);
    resetSettingsButton.setVisible (false);

    syncSettingsFromProcessor();

    startTimerHz (60);
    setResizable (true, false);
    setResizeLimits (300, 300, 1000, 1000);
}

HarmonyVisualizerAudioProcessorEditor::~HarmonyVisualizerAudioProcessorEditor()
{
    stopTimer();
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
    const auto& chords = chordHistory.getChords();
    if (chords.size() <= 1)
        return;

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
    drawIntervalSurfaces (g, connections);

    // 1. 一般声部（PivotNote / Stepwise / Converged / TritoneResolution、世代スキップを含む）を奥から順に描画
    renderPass (false);

    // 2. ベースライン（骨格）をその上に重ねて描画（奥に行っても他よりしっかり残る減衰率）
    renderPass (true);
}

void HarmonyVisualizerAudioProcessorEditor::drawIntervalSurfaces (
    juce::Graphics& g,
    const std::vector<VoiceLeadingConnection>& connections)
{
    const auto& chords = chordHistory.getChords();
    if (chords.size() <= 1 || connections.empty())
        return;

    // 指定したコード上に実際に描画されるポリゴン辺またはトライトーン軸が存在するかを判定
    auto hasDrawnChordEdge = [] (const ChordEvent& chord, int cA, int cB) noexcept -> bool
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
    };

    // 五度圏上の最短符号付きステップ差（-5〜+6）
    auto signedCircleDelta = [] (int cFrom, int cTo) noexcept -> int
    {
        int d = (cTo - cFrom + 12) % 12;
        if (d > 6)
            d -= 12;
        return d;
    };

    // 2線分 (a1-a2) と (b1-b2) が端点を除く内部で交差する場合に交点とパラメータを返す
    auto findSegmentIntersection = [] (juce::Point<float> a1, juce::Point<float> a2,
                                       juce::Point<float> b1, juce::Point<float> b2,
                                       juce::Point<float>& outPoint,
                                       float& outTa,
                                       float& outTb) noexcept -> bool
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
    };

    auto segmentsProperlyIntersect = [&] (juce::Point<float> a1, juce::Point<float> a2,
                                          juce::Point<float> b1, juce::Point<float> b2) noexcept -> bool
    {
        juce::Point<float> dummyPt;
        float dummyTa = 0.0f, dummyTb = 0.0f;
        return findSegmentIntersection (a1, a2, b1, b2, dummyPt, dummyTa, dummyTb);
    };

    // sRGB <-> OKLCH 変換（知覚的に均一な色空間。L: 明度, C: 彩度, H: 色相[度]）
    struct OkLch { float L, C, H; };

    auto toOkLch = [] (juce::Colour c) noexcept -> OkLch
    {
        auto toLinear = [] (float v) noexcept
        {
            return (v <= 0.04045f) ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f);
        };
        const float r = toLinear (c.getFloatRed());
        const float gr = toLinear (c.getFloatGreen());
        const float b = toLinear (c.getFloatBlue());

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
    };

    auto fromOkLch = [] (OkLch c) noexcept -> juce::Colour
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
    };

    // パレット弧に沿った OKLCH 補間
    // 音程パレットは OKLCH 色相上で ローズ(16°)→オレンジ→アンバー→ライム→エメラルド→スカイ(233°) と
    // 不協和→協和の順に一本の弧を成しており、紫〜マゼンタ域（233°〜376°）は未使用。
    // 色相をこの未使用域の中央で切り開いて直線補間することで、中間色が常にテーマ内の色（＝中間の緊張度）になる。
    auto interpolateHarmonicColour = [&] (juce::Colour colA, juce::Colour colB, float t) noexcept -> juce::Colour
    {
        const float clampedT = juce::jlimit (0.0f, 1.0f, t);
        const float smoothT = clampedT * clampedT * (3.0f - 2.0f * clampedT);

        constexpr float paletteGapCentre = 304.5f; // 未使用域（233°〜376°）の中央
        auto toArc = [] (float h) noexcept { return std::fmod (h - paletteGapCentre + 720.0f, 360.0f); };

        const OkLch a = toOkLch (colA);
        const OkLch b = toOkLch (colB);

        const float arcA = toArc (a.H);
        const float arcB = toArc (b.H);

        constexpr float maxLightnessLift    = 0.07f; // 中間の明るさ補正（OKLCH の L）の最大値
        constexpr float baseChromaBoost     = 0.10f; // 中間彩度の基本の持ち上げ量
        constexpr float contrastChromaBoost = 0.25f; // コントラスト最大時に加算する彩度の持ち上げ量

        // 色相の移動量が小さい遷移は弧に沿って色相を回す。
        // 移動量が大きい遷移（ローズ→スカイ等）で弧をたどるとオリーブや茶色など濁った中間色が出るため、
        // 大きいほど「色相を回さず OKLab 上で2色を直接ブレンド」（ピンク〜ラベンダーを経由する淡い移行）へ寄せる
        constexpr float hueTravelFree = 60.0f;
        constexpr float hueTravelFull = 217.0f; // ローズ〜スカイ
        const float excess = juce::jlimit (0.0f, 1.0f,
                                           (std::abs (arcB - arcA) - hueTravelFree) / (hueTravelFull - hueTravelFree));

        // 両端の色のコントラスト（OKLab 上の距離）。差が大きい遷移ほど中間が暗く濁りやすい（黄〜橙が茶色化）ため、
        // 中間の明るさ・彩度の補正量をこのコントラストに比例させる
        const float aRad = juce::degreesToRadians (a.H);
        const float bRad = juce::degreesToRadians (b.H);
        const float dA = b.C * std::cos (bRad) - a.C * std::cos (aRad);
        const float dB = b.C * std::sin (bRad) - a.C * std::sin (aRad);
        const float endpointContrast = std::sqrt ((b.L - a.L) * (b.L - a.L) + dA * dA + dB * dB);
        constexpr float contrastFull = 0.30f; // この距離以上を「コントラスト最大」とみなす
        const float contrast = juce::jlimit (0.0f, 1.0f, endpointContrast / contrastFull);

        // 中央ほど（両端は 0 の山形）補正を強める
        const float midArc = std::sin (juce::MathConstants<float>::pi * clampedT);

        const float L = a.L + (b.L - a.L) * smoothT
                        + maxLightnessLift * contrast * midArc;

        // 弧に沿った色相補間の a/b 成分
        const float arcC = a.C + (b.C - a.C) * smoothT;
        const float arcHRad = juce::degreesToRadians (std::fmod (arcA + (arcB - arcA) * smoothT + paletteGapCentre, 360.0f));
        const float arcAx = arcC * std::cos (arcHRad);
        const float arcBx = arcC * std::sin (arcHRad);

        // 直接ブレンドの a/b 成分
        const float directAx = (a.C * std::cos (aRad)) + dA * smoothT;
        const float directBx = (a.C * std::sin (aRad)) + dB * smoothT;

        const float mixA = arcAx + (directAx - arcAx) * excess;
        const float mixB = arcBx + (directBx - arcBx) * excess;

        // 中央ほど彩度を持ち上げる（基本量 + コントラストに応じた追加量。両端は 0 の山形）
        // 端の色（コード線との一致）は変えない
        const float chromaScale = 1.0f + (baseChromaBoost + contrastChromaBoost * contrast) * midArc;

        float H = juce::radiansToDegrees (std::atan2 (mixB, mixA));
        if (H < 0.0f)
            H += 360.0f;

        // 中間色の色相が「茶色になりやすい帯」（オレンジ〜黄〜オリーブ）に入ったとき、明るさに下限をかける
        // 暗い黄・橙は茶色に見えるが、明るい黄はきれいな黄に見える（赤→緑が赤・黄・緑と自然に並ぶ）
        // 両端は midArc = 0 なので、端の色（コード線との一致）は変わらない
        auto smoothStep = [] (float edge0, float edge1, float x) noexcept
        {
            const float u = juce::jlimit (0.0f, 1.0f, (x - edge0) / (edge1 - edge0));
            return u * u * (3.0f - 2.0f * u);
        };
        constexpr float brownBandFadeIn  = 35.0f;  // この色相から効き始め、55°で全開
        constexpr float brownBandFullLo  = 55.0f;
        constexpr float brownBandFullHi  = 95.0f;
        constexpr float brownBandFadeOut = 120.0f; // 95°から減り始め、この色相でゼロ
        constexpr float brownBandMinL    = 0.82f;  // 帯の中での中間色の明るさの下限（OKLCH の L）

        const float brownWeight = smoothStep (brownBandFadeIn, brownBandFullLo, H)
                                  * (1.0f - smoothStep (brownBandFullHi, brownBandFadeOut, H));
        const float liftedL = L + (std::max (L, brownBandMinL) - L) * brownWeight * midArc;

        return fromOkLch ({ liftedL, std::sqrt (mixA * mixA + mixB * mixB) * chromaScale, H });
    };

    // 世代遷移ごとのグループ化（奥の世代から手前の世代へ描画する Painter's Algorithm 順）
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

    std::map<TransitionKey, std::vector<VoiceLeadingConnection>> genGroups;
    for (const auto& conn : connections)
    {
        if (conn.generationSpan > 2)
            continue;

        genGroups[{ conn.fromGenerationIndex, conn.toGenerationIndex }].push_back (conn);
    }

    auto connectionPriority = [] (const VoiceLeadingConnection& c) noexcept -> int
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
    };

    for (auto& entry : genGroups)
    {
        const auto& key = entry.first;
        auto& rawGroup  = entry.second;
        const int fromIdx = key.fromIdx;
        const int toIdx   = key.toIdx;

        if (fromIdx <= toIdx || fromIdx < 0 || toIdx < 0
            || static_cast<size_t> (fromIdx) >= chords.size()
            || static_cast<size_t> (toIdx)   >= chords.size())
        {
            continue;
        }

        const auto& fromChord = chords[static_cast<size_t> (fromIdx)];
        const auto& toChord   = chords[static_cast<size_t> (toIdx)];
        if (fromChord.isEmpty() || toChord.isEmpty() || rawGroup.size() < 2)
            continue;

        const float fromZ = fromChord.zPosition;
        const float toZ   = (toIdx == 0) ? 0.0f : toChord.zPosition;
        const bool isLatestTransition = (toIdx == 0);
        const int span = fromIdx - toIdx;
        const float skipDamp = (span >= 2) ? 0.72f : 1.0f;

        const float genDamp = (isLatestTransition
            ? 1.0f
            : std::max (0.0f, 0.58f - 0.15f * static_cast<float> (toIdx))) * skipDamp;
        if (genDamp <= 0.01f)
            continue;

        // 同一の五度圏頂点からの重複分岐・収束（オクターブ重複やベース跳躍の二重化）を整理し、
        // 各五度圏頂点につき最も和声的優先度の高い1対1の主要声部スレッドを抽出
        std::sort (rawGroup.begin(), rawGroup.end(),
                   [&] (const VoiceLeadingConnection& a, const VoiceLeadingConnection& b)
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

        if (primaryThreads.size() < 2)
            continue;

        // 五度圏インデックス順に整列
        std::sort (primaryThreads.begin(), primaryThreads.end(),
                   [] (const VoiceLeadingConnection& a, const VoiceLeadingConnection& b)
                   {
                       return a.fromCircleIndex < b.fromCircleIndex;
                   });

        struct SurfaceCandidate
        {
            size_t idxA;
            size_t idxB;
            int distFrom;
            int distTo;
            bool isTritoneEvent;
            bool hasIntervalChange;
        };

        std::vector<SurfaceCandidate> surfaces;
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

                const juce::Point<float> pFromA = projection.projectCircleIndex (fromA, fromZ, 1.0f);
                const juce::Point<float> pFromB = projection.projectCircleIndex (fromB, fromZ, 1.0f);
                const juce::Point<float> pToA   = projection.projectCircleIndex (toA,   toZ,   1.0f);
                const juce::Point<float> pToB   = projection.projectCircleIndex (toB,   toZ,   1.0f);

                // 非トライトーン辺は、五度圏上の向きが反転する折れ重なりや自己交差リボンを除外し、クリーンな凸面のみを残す
                if (! isTritoneEvent)
                {
                    const int dFrom = signedCircleDelta (fromA, fromB);
                    const int dTo   = signedCircleDelta (toA, toB);
                    if (dFrom * dTo <= 0)
                        continue;

                    if (segmentsProperlyIntersect (pFromA, pToA, pFromB, pToB)
                        || segmentsProperlyIntersect (pFromA, pFromB, pToA, pToB))
                    {
                        continue;
                    }
                }

                surfaces.push_back ({ a, b, distFrom, distTo, isTritoneEvent, (distFrom != distTo) });
            }
        }

        if (surfaces.empty())
            continue;

        // 3和音以上の閉じたポリゴンで全外周辺の非トライトーン面が同時に残った場合、
        // 残りの面と完全に重なる最大スパンの折り返し辺1つを除外して二重塗りの濁りを防ぐ
        if (fromChord.circleIndices.size() >= 3 && surfaces.size() >= fromChord.circleIndices.size())
        {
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

        const float effectiveToChordAlpha = isLatestTransition ? 1.0f : toChord.alpha;

        // 点 pt から直線 (lineA - lineB) への垂線の足を求める（角度スキューのない正確なグラデーション軸用）
        auto projectPointToLine = [] (juce::Point<float> pt,
                                      juce::Point<float> lineA,
                                      juce::Point<float> lineB) noexcept -> juce::Point<float>
        {
            const juce::Point<float> ab = lineB - lineA;
            const float lenSq = ab.x * ab.x + ab.y * ab.y;
            if (lenSq < 1.0e-4f)
                return lineA;

            const float proj = ((pt.x - lineA.x) * ab.x + (pt.y - lineA.y) * ab.y) / lenSq;
            return lineA + ab * proj;
        };

        // トライトーン解決面が他の面の上に鮮やかに乗るよう最後に描画
        std::stable_sort (surfaces.begin(), surfaces.end(),
                          [] (const SurfaceCandidate& lhs, const SurfaceCandidate& rhs)
                          {
                              return static_cast<int> (lhs.isTritoneEvent) < static_cast<int> (rhs.isTritoneEvent);
                          });

        for (const auto& surf : surfaces)
        {
            const auto& connA = primaryThreads[surf.idxA];
            const auto& connB = primaryThreads[surf.idxB];

            const juce::Point<float> pFromA = projection.projectCircleIndex (connA.fromCircleIndex, fromZ, 1.0f);
            const juce::Point<float> pFromB = projection.projectCircleIndex (connB.fromCircleIndex, fromZ, 1.0f);
            const juce::Point<float> pToA   = projection.projectCircleIndex (connA.toCircleIndex,   toZ,   1.0f);
            const juce::Point<float> pToB   = projection.projectCircleIndex (connB.toCircleIndex,   toZ,   1.0f);

            const juce::Colour rawColFrom = getIntervalColour (surf.distFrom, 1.0f);
            const juce::Colour rawColTo   = getIntervalColour (surf.distTo,   1.0f);

            const float aerialResistance = surf.isTritoneEvent ? 0.55f : 0.22f;

            // 音程が変化・解決する面を主役とし、平行移動面（distFrom == distTo）は繊細なガラス膜に抑える
            float peakTargetOpacity = 0.09f;
            if (surf.isTritoneEvent)
                peakTargetOpacity = isLatestTransition ? 0.30f : 0.16f;
            else if (surf.hasIntervalChange)
                peakTargetOpacity = isLatestTransition ? 0.23f : 0.12f;
            else
                peakTargetOpacity = isLatestTransition ? 0.12f : 0.06f;

            const float opacityFrom = peakTargetOpacity * 0.72f * genDamp * fromChord.alpha;
            const float opacityTo   = peakTargetOpacity * 1.00f * genDamp * effectiveToChordAlpha;
            if (opacityFrom < 0.004f && opacityTo < 0.004f)
                continue;

            auto evalAuroraColour = [&] (float tNorm, float alphaVal) noexcept -> juce::Colour
            {
                const float clamped = juce::jlimit (0.0f, 1.0f, tNorm);
                const float zAtT = fromZ + (toZ - fromZ) * clamped;
                const juce::Colour harm = interpolateHarmonicColour (rawColFrom, rawColTo, clamped);
                return applyAerialPerspective (harm, zAtT, juce::jlimit (0.0f, 1.0f, alphaVal), aerialResistance);
            };

            auto fillWithMultiStopAurora = [&] (const juce::Path& shapePath,
                                                juce::Point<float> axisStart,
                                                juce::Point<float> axisEnd,
                                                float tStart,
                                                float tEnd,
                                                float alphaStart,
                                                float alphaEnd,
                                                juce::Point<float> sheenCenter,
                                                float sheenRadius,
                                                float tMid)
            {
                if (axisStart.getDistanceFrom (axisEnd) < 1.5f)
                    axisEnd.y += 1.5f;

                juce::ColourGradient grad (
                    evalAuroraColour (tStart, alphaStart), axisStart.x, axisStart.y,
                    evalAuroraColour (tEnd,   alphaEnd),   axisEnd.x,   axisEnd.y,
                    false);

                // 色相が大きく動く遷移でも折れ線の段差が見えないよう、中間ストップを細かく取る
                constexpr int numInnerStops = 8;
                for (int s = 1; s <= numInnerStops; ++s)
                {
                    const float frac = static_cast<float> (s) / static_cast<float> (numInnerStops + 1);
                    const float tVal = tStart + (tEnd - tStart) * frac;
                    const float aVal = alphaStart + (alphaEnd - alphaStart) * frac;
                    grad.addColour (static_cast<double> (frac), evalAuroraColour (tVal, aVal));
                }

                g.setGradientFill (grad);
                g.fillPath (shapePath);

                // 分割線を一切作らずに同一パスへ柔らかなラジアル光沢を重ね、ガラス／オーロラ膜の透明感を出す
                if (isLatestTransition && sheenRadius > 4.0f)
                {
                    const float sheenAlpha = juce::jlimit (0.0f, 1.0f, 0.32f * std::max (alphaStart, alphaEnd));
                    if (sheenAlpha >= 0.003f)
                    {
                        const juce::Colour midCol = evalAuroraColour (tMid, 1.0f)
                                                        .interpolatedWith (juce::Colours::white, 0.34f);
                        const juce::Point<float> rimPt = sheenCenter + juce::Point<float> (sheenRadius, 0.0f);
                        juce::ColourGradient radialSheen (
                            midCol.withAlpha (sheenAlpha), sheenCenter.x, sheenCenter.y,
                            midCol.withAlpha (0.0f),       rimPt.x,       rimPt.y,
                            true);
                        radialSheen.addColour (0.55, midCol.withAlpha (sheenAlpha * 0.38f));
                        g.setGradientFill (radialSheen);
                        g.fillPath (shapePath);
                    }
                }
            };

            // =================================================================
            // 継ぎ目ゼロ（Zero-Seam）連続ベクター光膜描画
            // 1) 反行トライトーン等で声部線が交差する場合は、厳密な交点 X で2つの凸三角形へ分割
            // 2) 非交差面は単一の連続4頂点パスとして一括描画（分割筋・葉脈ゼロ）
            // =================================================================
            juce::Point<float> crossPt;
            float ta = 0.5f, tb = 0.5f;

            if (findSegmentIntersection (pFromA, pToA, pFromB, pToB, crossPt, ta, tb))
            {
                const float tCross = juce::jlimit (0.15f, 0.85f, 0.5f * (ta + tb));
                const float alphaCross = (opacityFrom + (opacityTo - opacityFrom) * tCross) * 0.88f;

                // Lobe 1: 始点コード辺 (pFromA - pFromB) から交点 X へ収束する三角形
                juce::Path lobeFrom;
                lobeFrom.startNewSubPath (pFromA);
                lobeFrom.lineTo (pFromB);
                lobeFrom.lineTo (crossPt);
                lobeFrom.closeSubPath();

                const juce::Point<float> footFrom = projectPointToLine (crossPt, pFromA, pFromB);
                const juce::Point<float> centroidFrom = (pFromA + pFromB + crossPt) * (1.0f / 3.0f);
                const float radiusFrom = 0.52f * std::max (pFromA.getDistanceFrom (pFromB),
                                                           footFrom.getDistanceFrom (crossPt));
                fillWithMultiStopAurora (lobeFrom,
                                         footFrom, crossPt,
                                         0.0f, tCross,
                                         opacityFrom, alphaCross,
                                         centroidFrom, radiusFrom,
                                         0.5f * tCross);

                // Lobe 2: 交点 X から終点コード辺 (pToB - pToA) へ開く三角形
                juce::Path lobeTo;
                lobeTo.startNewSubPath (crossPt);
                lobeTo.lineTo (pToB);
                lobeTo.lineTo (pToA);
                lobeTo.closeSubPath();

                const juce::Point<float> footTo = projectPointToLine (crossPt, pToA, pToB);
                const juce::Point<float> centroidTo = (pToA + pToB + crossPt) * (1.0f / 3.0f);
                const float radiusTo = 0.52f * std::max (pToA.getDistanceFrom (pToB),
                                                         footTo.getDistanceFrom (crossPt));
                fillWithMultiStopAurora (lobeTo,
                                         crossPt, footTo,
                                         tCross, 1.0f,
                                         alphaCross, opacityTo,
                                         centroidTo, radiusTo,
                                         0.5f * (tCross + 1.0f));
            }
            else if (findSegmentIntersection (pFromA, pFromB, pToA, pToB, crossPt, ta, tb))
            {
                // コード辺同士が交差する特殊回転ケースも自己交差なしに2三角形へ分割
                const float alphaMid = 0.5f * (opacityFrom + opacityTo);

                juce::Path triA;
                triA.startNewSubPath (pFromA);
                triA.lineTo (crossPt);
                triA.lineTo (pToA);
                triA.closeSubPath();

                juce::Path triB;
                triB.startNewSubPath (crossPt);
                triB.lineTo (pFromB);
                triB.lineTo (pToB);
                triB.closeSubPath();

                const juce::Point<float> centA = (pFromA + crossPt + pToA) * (1.0f / 3.0f);
                const juce::Point<float> centB = (pFromB + crossPt + pToB) * (1.0f / 3.0f);
                fillWithMultiStopAurora (triA, pFromA, pToA, 0.0f, 1.0f, opacityFrom, opacityTo,
                                         centA, 0.45f * pFromA.getDistanceFrom (pToA), 0.5f);
                fillWithMultiStopAurora (triB, pFromB, pToB, 0.0f, 1.0f, opacityFrom, opacityTo,
                                         centB, 0.45f * pFromB.getDistanceFrom (pToB), 0.5f);
                juce::ignoreUnused (alphaMid);
            }
            else
            {
                // 非交差の凸四角形：分割なしの単一パス＋両コード辺の平均法線軸グラデーションで滑らかに一括描画
                juce::Path quadPath;
                quadPath.startNewSubPath (pFromA);
                quadPath.lineTo (pFromB);
                quadPath.lineTo (pToB);
                quadPath.lineTo (pToA);
                quadPath.closeSubPath();

                const juce::Point<float> midFrom  = (pFromA + pFromB) * 0.5f;
                const juce::Point<float> midTo    = (pToA + pToB) * 0.5f;
                const juce::Point<float> centroid = (midFrom + midTo) * 0.5f;
                const juce::Point<float> flowDir  = midTo - midFrom;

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

                juce::Point<float> axisDir = orientedEdgeNormal (pFromA, pFromB)
                                           + orientedEdgeNormal (pToA, pToB);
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

                const juce::Point<float> gradStart = centroid + axisDir * sFrom;
                const juce::Point<float> gradEnd   = centroid + axisDir * sTo;
                const float sheenRadius = 0.52f * std::max (pFromA.getDistanceFrom (pToB),
                                                            pFromB.getDistanceFrom (pToA));

                fillWithMultiStopAurora (quadPath,
                                         gradStart, gradEnd,
                                         0.0f, 1.0f,
                                         opacityFrom, opacityTo,
                                         centroid, sheenRadius,
                                         0.5f);
            }
        }
    }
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

    // Layer 1: 最外層ロングテール裾野（大気中に広がる極めて淡い超広域オーラ）
    // 中心から外側へ向けて幅が指数的・幾何級数的に広がる比率を維持したまま、全体をスマートに縮小
    const float wideTailWidth = strokeWidth * (conn.isBassLine() ? 5.2f : 4.5f) * (1.0f + avgBlur * 0.70f);
    juce::ColourGradient wideTailGrad (
        startColour.withMultipliedAlpha (finalFromAlpha * (0.065f + fromBlur * 0.055f)), pFrom.x, pFrom.y,
        endColour.withMultipliedAlpha   (finalToAlpha   * (0.085f + toBlur   * 0.050f)), pTo.x,   pTo.y,
        false);
    g.setGradientFill (wideTailGrad);
    g.drawLine (line, wideTailWidth);

    // Layer 2: 外層ソフトハロー（ロングテールの中間裾野を滑らかに繋ぐ柔らかい光彩）
    const float haloWidth = strokeWidth * (conn.isBassLine() ? 2.8f : 2.4f) * (1.0f + avgBlur * 0.55f);
    juce::ColourGradient broadGlowGrad (
        startColour.withMultipliedAlpha (finalFromAlpha * (0.15f + fromBlur * 0.11f)), pFrom.x, pFrom.y,
        endColour.withMultipliedAlpha   (finalToAlpha   * (0.19f + toBlur   * 0.09f)), pTo.x,   pTo.y,
        false);
    g.setGradientFill (broadGlowGrad);
    g.drawLine (line, haloWidth);

    // Layer 3: 中間層ソフトガウスローブ（ボケの中核を担う充実した光帯）
    const float bloomWidth = strokeWidth * (conn.isBassLine() ? 1.55f : 1.35f) * (1.0f + avgBlur * 0.38f);
    juce::ColourGradient innerBloomGrad (
        startColour.withMultipliedAlpha (finalFromAlpha * (0.36f + fromBlur * 0.08f)), pFrom.x, pFrom.y,
        endColour.withMultipliedAlpha   (finalToAlpha   * (0.44f + toBlur   * 0.07f)), pTo.x,   pTo.y,
        false);
    g.setGradientFill (innerBloomGrad);
    g.drawLine (line, bloomWidth);

    // Layer 4: メインのカラー光線ビーム（奥ではエッジの鋭さを落として周囲のボケに溶け込ませる）
    juce::ColourGradient mainBeamGrad (
        startColour.withMultipliedAlpha (finalFromAlpha * (0.85f * (1.0f - fromBlur * 0.45f))), pFrom.x, pFrom.y,
        endColour.withMultipliedAlpha   (finalToAlpha   * (0.95f * (1.0f - toBlur   * 0.45f))), pTo.x,   pTo.y,
        false);
    g.setGradientFill (mainBeamGrad);
    g.drawLine (line, strokeWidth * 0.75f * (1.0f + avgBlur * 0.15f));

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

    // 最前面（Z=0）の外周12音名ラベルを描画（中央テキストは廃止し3Dタイムトンネルの消失点視認性を確保）
    const juce::Font regularFont (juce::FontOptions (labelCircle_fontsize, juce::Font::plain));
    const juce::Font boldFont    (juce::FontOptions (labelCircle_fontsize * 1.06f, juce::Font::bold));

    for (int i = 0; i < 12; ++i)
    {
        const auto p = projection.projectCircleIndex (i, 0.0f, 1.1f);
        const bool isInChord  = foregroundChord.hasCircleIndex (i);
        const bool isSounding = chordDetector.isCircleIndexSounding (i);
        const bool isBass     = (i == foregroundChord.bassCircleIndex);

        const juce::Rectangle<float> labelBounds (p.x - labelCircle_size * 0.5f,
                                                 p.y - labelCircle_size * 0.5f,
                                                 labelCircle_size,
                                                 labelCircle_size);

        if (isSounding)
        {
            // 現在押鍵中（またはペダル保持中）のアクティブ音：ネオングロー＋太字ハイライト
            const juce::Colour glowBase = isBass ? pointColour_root : juce::Colour (0xff38bdf8);

            // 外周ソフトネオングロー（ラジアルグラデーション）
            const float glowRadius = labelCircle_size * 0.62f;
            juce::ColourGradient labelGlow (
                glowBase.withAlpha (0.36f), p.x, p.y,
                glowBase.withAlpha (0.0f),  p.x + glowRadius, p.y,
                true);
            labelGlow.addColour (0.45, glowBase.withAlpha (0.16f));
            g.setGradientFill (labelGlow);
            g.fillEllipse (p.x - glowRadius, p.y - glowRadius, glowRadius * 2.0f, glowRadius * 2.0f);

            // リング上の頂点ポイントにも発音中の光彩オーラを付与
            const auto ringPt = projection.projectCircleIndex (i, 0.0f, 1.0f);
            const float ptHaloRadius = pitchPoint_radius * 2.6f;
            juce::ColourGradient ptGlow (
                glowBase.withAlpha (0.45f), ringPt.x, ringPt.y,
                glowBase.withAlpha (0.0f),  ringPt.x + ptHaloRadius, ringPt.y,
                true);
            g.setGradientFill (ptGlow);
            g.fillEllipse (ringPt.x - ptHaloRadius, ringPt.y - ptHaloRadius, ptHaloRadius * 2.0f, ptHaloRadius * 2.0f);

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

    // 2. 最前面のみ12音位置の控えめなガイドドットを描画
    if (isForeground)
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
            int dist = std::abs (idxA - idxB);
            if (dist > 6)
                dist = 12 - dist;

            const juce::Point<float> endPoint = projection.projectCircleIndex (idxB, z, 1.0f);
            const juce::Line<float> intervalLine (startPoint, endPoint);

            const juce::Colour baseIntervalCol = (dist >= 1 && dist <= 6)
                ? pitchLine_colours[static_cast<size_t> (dist)]
                : juce::Colours::white;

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

    lastSyncedSettingsRevision = audioProcessor.getSettingsRevision();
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
    const float drawerW = juce::jlimit (190.0f, 240.0f, w * 0.48f);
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
    historySizeSlider.setVisible (showControls);
    quantizeWindowSlider.setVisible (showControls);
    arpeggioThresholdSlider.setVisible (showControls);
    resetSettingsButton.setVisible (showControls);

    historySizeSlider.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);
    quantizeWindowSlider.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);
    arpeggioThresholdSlider.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);
    resetSettingsButton.setInterceptsMouseClicks (isSettingsModalOpen, isSettingsModalOpen);

    if (showControls)
    {
        historySizeSlider.setAlpha (settingsModalAlpha);
        quantizeWindowSlider.setAlpha (settingsModalAlpha);
        arpeggioThresholdSlider.setAlpha (settingsModalAlpha);
        resetSettingsButton.setAlpha (settingsModalAlpha);

        const int contentX = static_cast<int> (std::round (modalCardBounds.getX() + 14.0f));
        const int contentW = static_cast<int> (std::round (modalCardBounds.getWidth() - 28.0f));
        const int baseTop = static_cast<int> (std::round (modalCardBounds.getY() + 54.0f));
        const int rowStep = 50;

        historySizeSlider.setBounds (contentX, baseTop + 18, contentW, 24);
        quantizeWindowSlider.setBounds (contentX, baseTop + rowStep + 18, contentW, 24);
        arpeggioThresholdSlider.setBounds (contentX, baseTop + rowStep * 2 + 18, contentW, 24);

        const int resetBtnH = 26;
        const int resetBtnY = static_cast<int> (std::round (modalCardBounds.getBottom() - 78.0f));
        resetSettingsButton.setBounds (contentX, resetBtnY, contentW, resetBtnH);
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

    // 4. 各スライダー項目のラベル
    const float baseTop = modalCardBounds.getY() + 54.0f;
    const float rowStep = 50.0f;

    g.setFont (juce::FontOptions (11.5f));
    g.setColour (juce::Colour (0xffcbd5e1).withAlpha (a));
    g.drawText ("History Generations",
                juce::Rectangle<float> (contentX, baseTop, contentW, 18.0f),
                juce::Justification::centredLeft, false);

    g.drawText ("Quantize Window",
                juce::Rectangle<float> (contentX, baseTop + rowStep, contentW, 18.0f),
                juce::Justification::centredLeft, false);

    g.drawText ("Arpeggio Window",
                juce::Rectangle<float> (contentX, baseTop + rowStep * 2.0f, contentW, 18.0f),
                juce::Justification::centredLeft, false);

    // 5. フッター区切り線 ＆ About（バージョン・ビルド情報）表示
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
