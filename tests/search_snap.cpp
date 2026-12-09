// Renders the scaled editor like the app window (CoreGraphics images), optionally after a YouTube search.
#include "../Source/SuiteProcessor.h"
#include "../Source/SuiteEditor.h"
#include <typeinfo>
static void pump (int n) { for (int i = 0; i < n; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20); }
static bool soft = getenv ("SOFT") != nullptr;
static void save (juce::Component& c, const juce::String& path)
{
    juce::Image img (juce::Image::ARGB, c.getWidth(), c.getHeight(), true, soft ? (juce::ImageType&&) juce::SoftwareImageType() : (juce::ImageType&&) juce::NativeImageType());
    { juce::Graphics g (img); c.paintEntireComponent (g, true); }
    juce::File f (path); f.deleteFile();
    juce::FileOutputStream os (f); juce::PNGImageFormat().writeImageToStream (img, os);
}
int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_Standalone);
    SuiteProcessor proc;
    proc.setPlayConfigDetails (2, 2, 48000.0, 512);
    proc.prepareToPlay (48000.0, 512);
    auto outer = std::make_unique<ScaledSuiteEditor> (proc);
    auto& ed = outer->inner();
    juce::DocumentWindow w ("t", juce::Colours::black, 0);
    if (getenv ("NOWIN") == nullptr) { w.setContentNonOwned (outer.get(), true); w.setVisible (true); }
    const juce::String dir = argc > 1 ? argv[1] : ".";
    if (argc > 2 && juce::String (argv[2]) == "tabs")
    {
        outer->setSize (1100, 820);
        for (int m : { 0, 1, 2, 1 })
        {
            ed.showModule (m); pump (25); save (*outer, dir + "/win_tab" + juce::String (m) + ".png"); save (ed, dir + "/inner_tab" + juce::String (m) + ".png");
            for (auto* c : ed.getChildren())
                if (dynamic_cast<juce::AudioProcessorEditor*> (c) != nullptr)
                    save (*c, dir + "/mod_tab" + juce::String (m) + ".png"),
                    std::printf ("tab %d: editor %s visible %d bounds %s transform %d inner %dx%d\n", m, typeid (*c).name(), c->isVisible(), c->getBounds().toString().toRawUTF8(), c->isTransformed(), ed.getWidth(), ed.getHeight());
        }
        for (auto* c : ed.getChildren()) std::printf ("  child %s vis %d opaque %d %s\n", typeid (*c).name(), c->isVisible(), c->isOpaque(), c->getBounds().toString().toRawUTF8());
        w.clearContentComponent();
        return 0;
    }
    ed.askLink();
    ed.searchPanel().searchFor (argc > 2 ? argv[2] : "daft punk");
    pump (1000);
    save (ed, dir + "/search.png");
    w.clearContentComponent();
    return 0;
}
