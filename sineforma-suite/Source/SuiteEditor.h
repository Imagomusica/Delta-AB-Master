#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "SuiteProcessor.h"
#include "SineFormaLook.h"
#include "SearchPanel.h"

// Shell of the suite: a SineForma bar (chain, order, bypass levers, latency, meters) above the editor of the module
// being worked on. The module editors are the plugins' own.
class SuiteEditor : public juce::AudioProcessorEditor,
                    private juce::Timer,
                    private juce::ComponentListener,
                    public juce::FileDragAndDropTarget,
                    public juce::TextDragAndDropTarget
{
public:
    explicit SuiteEditor (SuiteProcessor&);
    ~SuiteEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void showModule (int m);
    int shownModule() const { return shown; }
    static constexpr int kBarH = 84;
    static constexpr int kFileH = 92;   // file strip, standalone app only
    int topH() const { return kBarH + (fileMode ? kFileH : 0); }

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dragOver = false; repaint(); }
    void filesDropped (const juce::StringArray&, int, int) override;
    bool isInterestedInTextDrag (const juce::String& t) override { return fileMode && FilePlayer::looksLikeUrl (t); }
    void textDragEnter (const juce::String&, int, int) override { dragOver = true; repaint(); }
    void textDragExit (const juce::String&) override { dragOver = false; repaint(); }
    void textDropped (const juce::String& t, int, int) override { dragOver = false; loadLink (t); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void componentMovedOrResized (juce::Component&, bool, bool) override;
    void layoutChain();
    void dropModuleEditor();
    void fitToModule();

    void loadFile (const juce::File&);
    void loadLink (const juce::String&);
public:
    void askLink();
    SearchPanel& searchPanel() { return search; }
private:
    void setMonitor (int m);      // 0 = A original, 1 = B processed, 2 = X
    void answerX (bool saysOriginal);
    double abxP() const;
    void exportFile();
    void paintFileStrip (juce::Graphics&);
    void drawModulometer (juce::Graphics&, juce::Rectangle<int>, const char* label, float dbL, float dbR);

    SuiteProcessor& proc;
    const bool fileMode;
    bool dragOver = false;
    juce::TextButton openButton { "OUVRIR" }, linkButton { "LIEN" }, playButton { "LECTURE" }, exportButton { "EXPORTER" };
    juce::TextButton aButton { "A  ORIGINAL" }, bButton { "B  TRAITE" }, xButton { "X" }, xaButton { "X = A" }, xbButton { "X = B" }, matchButton { "NIVEAU EGAL" };
    int listening = 1;            // what the buttons show: 0 A, 1 B, 2 X
    bool xIsOriginal = false, xDrawn = false;
    int abxTrials = 0, abxRight = 0;
    juce::String abxLast;
    juce::Rectangle<int> abInfoArea;
    juce::Random rng;
    SearchPanel search;
    juce::ComboBox bitsBox;
    juce::Rectangle<int> fileArea, posArea;
    std::unique_ptr<juce::FileChooser> chooser;
    std::atomic<bool> rendering { false };
    sf::Look look;
    std::array<juce::TextButton, 3> tabs;
    std::array<std::unique_ptr<sf::Lever>, 3> levers;
    std::array<std::unique_ptr<juce::ButtonParameterAttachment>, 3> leverAtt;
    juce::ComboBox orderBox;
    juce::TextButton presetButton { "PRESETS" };
    void showPresetMenu();
    void autosave();
    juce::MemoryBlock lastAutosave;
    int autosaveTicks = 0;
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
