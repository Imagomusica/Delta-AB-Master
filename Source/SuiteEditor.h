#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "SuiteProcessor.h"
#include "SineFormaLook.h"

// Shell of the suite: a SineForma bar (chain, order, bypass levers, latency, meters) above the editor of the module
// being worked on. The module editors are the plugins' own.
class SuiteEditor : public juce::AudioProcessorEditor,
                    private juce::Timer,
                    private juce::ComponentListener
{
public:
    explicit SuiteEditor (SuiteProcessor&);
    ~SuiteEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void showModule (int m);
    int shownModule() const { return shown; }
    static constexpr int kBarH = 84;

private:
    void timerCallback() override;
    void componentMovedOrResized (juce::Component&, bool, bool) override;
    void layoutChain();
    void fitToModule();

    SuiteProcessor& proc;
    sf::Look look;
    std::array<juce::TextButton, 3> tabs;
    std::array<std::unique_ptr<sf::Lever>, 3> levers;
    std::array<std::unique_ptr<juce::ButtonParameterAttachment>, 3> leverAtt;
    juce::ComboBox orderBox;
    std::unique_ptr<juce::ComboBoxParameterAttachment> orderAtt;
    std::unique_ptr<juce::AudioProcessorEditor> modEditor;
    int shown = -1;
    std::array<int, 3> lastOrder { -1, -1, -1 };
    float inDb[2] { -120, -120 }, outDb[2] { -120, -120 };
    juce::Rectangle<int> chainArea, meterArea, latArea;
};
