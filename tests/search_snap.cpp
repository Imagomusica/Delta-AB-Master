#include "../Source/SuiteProcessor.h"
#include "../Source/SuiteEditor.h"
int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_Standalone);
    SuiteProcessor proc;
    proc.setPlayConfigDetails (2, 2, 48000.0, 512);
    proc.prepareToPlay (48000.0, 512);
    auto outer = std::make_unique<ScaledSuiteEditor> (proc);
    auto& ed = outer->inner();
    juce::DocumentWindow w ("t", juce::Colours::black, 0); w.setContentNonOwned (outer.get(), true); w.setVisible (true);
    ed.askLink();
    ed.searchPanel().searchFor (argc > 2 ? argv[2] : "daft punk");
    for (int i = 0; i < 1000; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
    auto img = ed.createComponentSnapshot (ed.getLocalBounds(), true, 1.0f);
    juce::File f (juce::String (argc > 1 ? argv[1] : ".") + "/search.png"); f.deleteFile();
    juce::FileOutputStream os (f); juce::PNGImageFormat().writeImageToStream (img, os);
    w.clearContentComponent();
    return 0;
}
