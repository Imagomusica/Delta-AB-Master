#pragma once
#include <functional>
#include "PluginProcessor.h"
#include <memory>
#include <vector>

// ---------------------------------------------------------------------------
// Themes: White 9016, Anthracite 7016, Black 9005
struct Palette
{
    juce::Colour bg, fg, dim, ring;
};
Palette paletteFor (int theme);

class DuneLnF : public juce::LookAndFeel_V4
{
public:
    void setPalette (const Palette& p);
    juce::Font font (float size, int style = juce::Font::plain) const;

    juce::Font getComboBoxFont (juce::ComboBox&) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getTextButtonFont (juce::TextButton&, int) override;
    void drawComboBox (juce::Graphics&, int w, int h, bool down, int bx, int by, int bw, int bh, juce::ComboBox&) override;
    void positionComboBoxText (juce::ComboBox&, juce::Label&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool highlighted, bool down) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool highlighted, bool down) override;
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float startAngle, float endAngle, juce::Slider&) override;
    void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float sliderPos, float minPos, float maxPos,
                           juce::Slider::SliderStyle, juce::Slider&) override;

private:
    Palette pal = paletteFor (2);
};

// ---------------------------------------------------------------------------
// Nagra-style toggle: lever in a recessed round bezel (up = ON, down = OFF), label beside it
class NagraSwitch : public juce::Button
{
public:
    NagraSwitch (const juce::String& text, const Palette& p) : juce::Button (text), pal (p) { setClickingTogglesState (true); }
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
    void setLabel (const juce::String& s) { label = s; repaint(); }
    juce::String label;
private:
    const Palette& pal;
};

// ---------------------------------------------------------------------------
// Split compressor panel: one band (low cut + high cut with slopes), pre/post EQ, stereo or mid/side
class PresetGlyph : public juce::Button
{
public:
    PresetGlyph (int k, const Palette& p) : juce::Button ("preset"), kind (k), pal (p) {}
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
private:
    int kind;
    const Palette& pal;
};

class CompPanel : public juce::Component
{
public:
    CompPanel (MasteringEQAudioProcessor&, const Palette&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();
    bool isCollapsed() const { return collapsed; }
    std::function<void()> onFold;

private:
    void setCollapsed (bool);
    bool collapsed = false;
    juce::TextButton foldBtn;
    MasteringEQAudioProcessor& proc;
    const Palette& pal;
    NagraSwitch onBtn, postBtn, minBtn, linBtn, msBtn;
    PresetGlyph pLow, pMid, pHigh;
    juce::ComboBox msBox, sloBox, shiBox;
    juce::Slider knob[8];
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> knobAtt[8];
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> msAtt, sloAtt, shiAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> onAtt, postAtt, minAtt, linAtt;
};

// ---------------------------------------------------------------------------
// Oversampling of the whole chain and the filters used to go up / down (cutoff, steepness, pre-ringing)
class SrcPanel : public juce::Component
{
public:
    SrcPanel (MasteringEQAudioProcessor&, const Palette&);
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    MasteringEQAudioProcessor& proc;
    const Palette& pal;
    NagraSwitch osSw;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> osSwAtt;
    juce::ComboBox osBox, steepBox;
    juce::Slider cutKnob, preKnob;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> osAtt, steepAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> cutAtt, preAtt;
};

// ---------------------------------------------------------------------------
// Sand-dune field: dotted ridges that follow the EQ curve and the live spectrum, plus the modulometer
class DuneField : public juce::Component, private juce::Timer
{
public:
    DuneField (MasteringEQAudioProcessor&, const Palette&);
    ~DuneField() override { stopTimer(); }
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;

private:
    struct Particle { float u, jy, h; int layer; };
    void timerCallback() override;
    void updateAnalyzer();
    void drawMeters (juce::Graphics&);

    MasteringEQAudioProcessor& proc;
    const Palette& pal;
    std::vector<Particle> particles;
    static constexpr int kPoints = 512;
    static constexpr int kLayers = 16;
    std::array<float, kPoints> dbL {}, dbM {}, dbS {}, specN {}, phaseDeg {}, compMag {};
    float level = 0.0f, transient = 0.0f, corr = 0.0f, gonioPeak = 0.1f;
    bool demo = false;
    std::vector<juce::Point<float>> gonio;
    bool anyMS = false;
    float t = 0.0f;
    juce::Rectangle<float> meterPanel;

    static constexpr int fftOrder = 13;
    static constexpr int fftSize = 1 << fftOrder;
    juce::dsp::FFT fft { fftOrder };
    juce::dsp::WindowingFunction<float> window { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::array<float, 2 * fftSize> fftData {};
    std::array<float, fftSize / 2> spectrum {};
};

// ---------------------------------------------------------------------------
class BandStrip : public juce::Component
{
public:
    BandStrip (MasteringEQAudioProcessor&, int index, const Palette&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();

private:
    void setChannel (int idx);

    MasteringEQAudioProcessor& proc;
    const int band;
    const Palette& pal;
    bool bandOn = true;
    bool isPass = false, hasGain = true;

    NagraSwitch numBtn;
    juce::TextButton stBtn, mBtn, sBtn;
    juce::ComboBox typeBox, slopeBox, famBox, phaseBox;
    juce::Slider freqKnob, gainKnob, qKnob;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> onAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> typeAtt, slopeAtt, famAtt, phaseAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> freqAtt, gainAtt, qAtt;
};

// ---------------------------------------------------------------------------
class PreRingPanel : public juce::Component
{
public:
    PreRingPanel (MasteringEQAudioProcessor&, const Palette&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();

private:
    MasteringEQAudioProcessor& proc;
    const Palette& pal;
    juce::TextButton modeBtn[3];
    NagraSwitch limSw;
    juce::Slider blendKnob, qKnob;
    juce::ComboBox slopeBox;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> blendAtt, qAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> slopeAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> limAtt;
};

// ---------------------------------------------------------------------------
class DuneContent : public juce::Component, private juce::Timer
{
public:
    explicit DuneContent (MasteringEQAudioProcessor&);
    ~DuneContent() override;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void applyTheme();
    void setParamIndex (const char* id, int idx);

    MasteringEQAudioProcessor& proc;
    DuneLnF lnf;
    Palette palette = paletteFor (2);

    juce::TextButton modeBtn[4];
    juce::ComboBox qualityBox, tuningBox, themeBox;
    NagraSwitch curvesBtn, curvesTopBtn, tiltBtn, bypassBtn, lookBtn, eqBtn;
    juce::ComboBox osBox;
    NagraSwitch lineBtn;
    juce::Slider lineSlider, linePivot;
    NagraSwitch prBtn;
    PreRingPanel prPanel;
    CompPanel comp;
    SrcPanel src;
    juce::TextButton plusBtn { "+" }, minusBtn { "-" };
    juce::Slider tiltSlider, outSlider;
    DuneField field;
    std::vector<std::unique_ptr<BandStrip>> strips;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> qualityAtt, tuningAtt, themeAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> tiltAtt, bypassAtt, curvesAtt, curvesTopAtt, lookAtt, eqAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> osAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> lineAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> lineSAtt, linePAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> tiltSliderAtt, outAtt;
    juce::String footerText;
    int lastTheme = -1;
};

class MasteringEQAudioProcessorEditor : public juce::AudioProcessorEditor
{
public:
    explicit MasteringEQAudioProcessorEditor (MasteringEQAudioProcessor&);
    void resized() override;

private:
    DuneContent content;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MasteringEQAudioProcessorEditor)
};
