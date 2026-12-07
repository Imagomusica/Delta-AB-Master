#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "SuiteProcessor.h"
#include "SineFormaLook.h"

// Shell of the suite: a SineForma bar (chain, order, bypass levers, latency, meters) above the editor of the module
// being worked on. The module editors are the plugins' own.
class SuiteEditor : public juce::AudioProcessorEditor,
                    private juce::Timer,
                    private juce::ComponentListener,
                    public juce::FileDragAndDropTarget
{
public:
    explicit SuiteEditor (SuiteProcessor&);
    ~SuiteEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void showModule (int m);
    int shownModule() const { return shown; }
    static constexpr int kBarH = 84;
    static constexpr int kFileH = 44;   // file strip, standalone app only
    int topH() const { return kBarH + (fileMode ? kFileH : 0); }

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dragOver = false; repaint(); }
    void filesDropped (const juce::StringArray&, int, int) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void componentMovedOrResized (juce::Component&, bool, bool) override;
    void layoutChain();
    void fitToModule();

    void loadFile (const juce::File&);
    void exportFile();
    void paintFileStrip (juce::Graphics&);
    void drawModulometer (juce::Graphics&, juce::Rectangle<int>, const char* label, float dbL, float dbR);

    SuiteProcessor& proc;
    const bool fileMode;
    bool dragOver = false;
    juce::TextButton openButton { "OUVRIR" }, playButton { "LECTURE" }, exportButton { "EXPORTER" };
    juce::ComboBox bitsBox;
    juce::Rectangle<int> fileArea, posArea;
    std::unique_ptr<juce::FileChooser> chooser;
    std::atomic<bool> rendering { false };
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

// What the host or the app window shows: the SuiteEditor at its natural size, scaled to fit a resizable window.
class ScaledSuiteEditor : public juce::AudioProcessorEditor, private juce::ComponentListener
{
public:
    explicit ScaledSuiteEditor (SuiteProcessor&);
    ~ScaledSuiteEditor() override;
    void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }
    void resized() override;
    SuiteEditor& inner() { return content; }

private:
    void componentMovedOrResized (juce::Component&, bool, bool) override { resized(); }
    SuiteProcessor& proc;
    SuiteEditor content;
};
