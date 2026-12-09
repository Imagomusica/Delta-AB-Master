// Loads the built VST3 the way a DAW does: scan, stereo layout, parameters, latency, processing, state, editor.
#include <juce_audio_processors/juce_audio_processors.h>
#include <cstdio>
static int fails = 0;
static void check (bool ok, const juce::String& what) { std::printf ("%s  %s\n", ok ? "OK  " : "FAIL", what.toRawUTF8()); if (! ok) ++fails; }
static void step (const char* what) { std::printf ("..  %s\n", what); std::fflush (stdout); }
static void onCrash (void*)
{
    std::printf ("CRASH\n%s\n", juce::SystemStats::getStackBacktrace().toRawUTF8()); std::fflush (stdout);
}
int main (int argc, char** argv)
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    juce::SystemStats::setApplicationCrashHandler (onCrash);
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2) return 2;
    juce::VST3PluginFormat fmt;
    juce::OwnedArray<juce::PluginDescription> descs;
    step ("scan");
    fmt.findAllTypesForFile (descs, juce::String (argv[1]));
    check (descs.size() == 1, "VST3 trouve : " + (descs.isEmpty() ? juce::String() : descs[0]->name));
    if (descs.isEmpty()) return 1;
    juce::String err;
    step ("creation de l instance");
    auto p = fmt.createInstanceFromDescription (*descs[0], 48000, 512, err);
    check (p != nullptr, "instance creee " + err);
    if (! p) return 1;
    check (p->getTotalNumInputChannels() == 2 && p->getTotalNumOutputChannels() == 2, "stereo");
    check (p->getParameters().size() >= 278, "parametres (278 + bypass de l hote) : " + juce::String (p->getParameters().size()));
    p->setNonRealtime (false);
    step ("prepareToPlay");
    p->prepareToPlay (48000, 512);
    step ("traitement");
    juce::MessageManager::getInstance()->runDispatchLoopUntil (2000);
    juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer mb; juce::Random r (3);
    double e = 0; bool finite = true;
    for (int k = 0; k < 400; ++k)
    {
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 512; ++i) b.setSample (c, i, 0.2f * (r.nextFloat() * 2.0f - 1.0f));
        p->processBlock (b, mb);
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 512; ++i) { const float v = b.getSample (c, i); finite &= std::isfinite (v); if (k > 200) e += v * v; }
        if (k % 20 == 0) juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    }
    check (finite && e > 1.0, "audio traite, sortie finie (energie " + juce::String (e, 1) + ")");
    check (p->getLatencySamples() > 0, "latence annoncee " + juce::String (p->getLatencySamples()) + " ech.");
    step ("etat");
    juce::MemoryBlock st; p->getStateInformation (st);
    p->setStateInformation (st.getData(), (int) st.getSize());
    check (st.getSize() > 1000, "etat " + juce::String ((int) st.getSize()) + " octets");
    step ("editeur");
    std::unique_ptr<juce::AudioProcessorEditor> ed (p->createEditorIfNeeded());
    check (ed != nullptr && ed->getWidth() > 900, "editeur ouvert " + (ed ? juce::String (ed->getWidth()) + "x" + juce::String (ed->getHeight()) : juce::String()));
    ed.reset();
    p->releaseResources();
    step ("destruction de l instance");
    p.reset();
    step ("message loop apres destruction");
    juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
    std::printf ("%s\n", fails == 0 ? "VST3 OK" : "ECHECS");
    return fails;
}
