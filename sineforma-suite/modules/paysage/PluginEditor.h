#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"

// Black and white look: big round knobs, outlined buttons
struct PaysageLook : juce::LookAndFeel_V4
{
    PaysageLook();
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool over, bool down) override;
    juce::Font getTextButtonFont (juce::TextButton&, int h) override;
};

// The curve as grains of sand; in Blind mode a landscape, without any number
class SandView : public juce::Component, private juce::Timer
{
public:
    explicit SandView (PaysageProcessor& p);
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    float xOf (double f) const;
    double fOf (float x) const;
    float yOf (double db) const;
    PaysageProcessor& proc;
    std::vector<float> curveM, curveS;   // dB per column
    struct Grain { float u, v, a; };
    std::vector<Grain> grains;
    juce::String lastKey;
    int dragBand = -1;
    bool blind = false;
};

class PaysageEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit PaysageEditor (PaysageProcessor&);
    ~PaysageEditor() override;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Knob
    {
        juce::Slider s;
        juce::Label name, value;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> att;
    };
    struct Toggle
    {
        juce::TextButton b;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> att;
    };
    void timerCallback() override;
    Knob& addKnob (const juce::String& id, const juce::String& label);
    Toggle& addToggle (const juce::String& id, const juce::String& label);
    juce::TextButton& addChoice (const juce::String& id);
    void cycle (const juce::String& id, int dir = 1);
    void placeKnob (Knob& k, int cx, int y, int d);
    void refreshTexts();

    PaysageProcessor& proc;
    PaysageLook look;
    SandView sand;
    std::vector<std::unique_ptr<Knob>> knobs;
    std::vector<std::unique_ptr<Toggle>> toggles;
    std::vector<std::pair<juce::String, std::unique_ptr<juce::TextButton>>> choices;
    Knob* bandFreq[pays::kMaxBands] {};
    Knob* bandGain[pays::kMaxBands] {};
    Knob* bandBal[pays::kMaxBands] {};
    Toggle* bandOn[pays::kMaxBands] {};
    juce::TextButton plus { "+" }, minus { "-" }, soloM { "Solo M" }, soloS { "Solo S" };
    std::map<juce::String, Knob*> byId;
    Toggle* blindT = nullptr;
    int shownBands = -1;
    bool blindNow = false;
};
