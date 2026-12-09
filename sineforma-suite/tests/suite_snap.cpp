// Renders the suite editor offscreen, one PNG per module tab, for checking the look.
#include "../Source/SuiteProcessor.h"
#include "../Source/SuiteEditor.h"
int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    SuiteProcessor proc;
    proc.setPlayConfigDetails (2, 2, 48000.0, 512);
    proc.prepareToPlay (48000.0, 512);
    proc.bypassParam (SuiteProcessor::Paysage).setValueNotifyingHost (1.0f);
    const juce::String dir = argc > 1 ? argv[1] : ".";
    auto outer = std::make_unique<ScaledSuiteEditor> (proc); auto* ed = &outer->inner();
    const char* names[] = { "dune", "deltacomp", "paysage" };
    for (int m = 0; m < 3; ++m)
    {
        ed->showModule (m);
        for (int i = 0; i < 20; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 1.0f);
        juce::File f (dir + "/suite_" + names[m] + ".png");
        f.deleteFile();
        juce::FileOutputStream os (f);
        juce::PNGImageFormat().writeImageToStream (img, os);
        std::printf ("%s %dx%d\n", names[m], ed->getWidth(), ed->getHeight());
    }
    return 0;
}
