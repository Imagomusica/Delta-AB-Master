// Does Paysage act inside the suite, in real time (standalone / DAW playback), as the bare plugin does?
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../Source/SuiteProcessor.h"
#include "../modules/paysage/PluginProcessor.h"
#include "../modules/deltacomp/PluginProcessor.h"
#include <cstdio>
#include <random>
#include <thread>

static void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
static juce::AudioBuffer<float> sig (int n)
{
    juce::AudioBuffer<float> b (2, n); std::mt19937 r (7); std::normal_distribution<float> nd;
    float s[2] {}; for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) { s[c] = 0.97f * s[c] + 0.03f * nd (r) * 6; b.setSample (c, i, 0.25f * s[c] + 0.03f * nd (r) + (c ? 0.1f : -0.1f) * std::sin (0.01f * i)); }
    return b;
}
static void runRT (juce::AudioProcessor& p, juce::AudioBuffer<float>& io, int block)
{
    juce::MidiBuffer mb;
    for (int pos = 0; pos < io.getNumSamples(); pos += block)
    {
        juce::AudioBuffer<float> part (io.getArrayOfWritePointers(), 2, pos, juce::jmin (block, io.getNumSamples() - pos));
        p.processBlock (part, mb);
        if ((pos / block) % 8 == 0) pump (1);   // message thread alive, like an app
    }
}
static double rmsDiffDb (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int from)
{
    double e = 0, r = 0;
    for (int c = 0; c < 2; ++c) for (int i = from; i < a.getNumSamples(); ++i) { double d = a.getSample (c, i) - b.getSample (c, i); e += d * d; r += (double) a.getSample (c, i) * a.getSample (c, i); }
    return 10 * std::log10 ((e + 1e-30) / (r + 1e-30));
}
static void setP (juce::AudioProcessor& p, const juce::String& id, float v)
{
    for (auto* q : p.getParameters()) if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (q)) if (r->paramID == id) { r->beginChangeGesture(); r->setValueNotifyingHost (r->convertTo0to1 (v)); r->endChangeGesture(); return; }
    std::printf ("  ?? %s\n", id.toRawUTF8());
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc > 1 && juce::String (argv[1]) == "--upward")   // does Delta Comp upward lift, and when?
    {
        const double fs = 48000; const int block = 512;
        auto base = sig ((int) fs * 12);
        for (float lvl : { -14.0f, -24.0f, -34.0f, -44.0f })
            for (float thr : getenv ("ABS") ? std::vector<float> { -50.0f, -40.0f, -30.0f } : std::vector<float> { -22.0f, -10.0f, -2.0f })
            {
                double rmsOn = 0, rmsOff = 0;
                for (int on = 0; on < 2; ++on)
                {
                    DeltaCompProcessor dc; dc.setPlayConfigDetails (2, 2, fs, block); dc.setNonRealtime (true);
                    setP (dc, "upOn", (float) on); setP (dc, "upThr", thr); if (getenv ("ABS")) setP (dc, "upRef", 1.0f); else setP (dc, "upRef", 0.0f); setP (dc, "upRange", 6.0f); setP (dc, "upRatio", 2.0f);
                    dc.prepareToPlay (fs, block); pump (200);
                    auto b = base;
                    const float g = juce::Decibels::decibelsToGain (lvl + 14.0f - 3.0f);   // base is about -11 dBFS RMS
                    b.applyGain (g);
                    runRT (dc, b, block);
                    double e = 0; int n = 0;
                    for (int c = 0; c < 2; ++c) for (int i = (int) fs * 6; i < b.getNumSamples(); ++i) { e += b.getSample (c, i) * b.getSample (c, i); ++n; }
                    (on ? rmsOn : rmsOff) = 10 * std::log10 (e / n + 1e-30);
                }
                std::printf ("niveau ~%5.0f dB  seuil %5.0f LU : upward ajoute %+.2f dB\n", lvl, thr, rmsOn - rmsOff);
            }
        return 0;
    }
    if (argc > 2 && juce::String (argv[1]) == "--url")   // link playback as in the app
    {
        FilePlayer pl; pl.prepare (48000.0, 512);
        pl.loadUrl (argv[2]);
        juce::AudioBuffer<float> b (2, 512);
        double heard = 0, energy = 0; int blocks = 0; bool sawFile = false;
        const auto t0 = juce::Time::getMillisecondCounter();
        while (juce::Time::getMillisecondCounter() - t0 < 40000)
        {
            pump (10);
            for (int k = 0; k < 9; ++k)   // ~ real time: 9 x 512 per 10 ms is faster, fine for a check
            {
                pl.fill (b); ++blocks;
                const double e = b.getRMSLevel (0, 0, 512);
                if (e > 1e-5) { heard += 512.0 / 48000.0; energy += e; }
            }
            if (! pl.isStreaming() && pl.isLoaded() && pl.file().existsAsFile()) { sawFile = true; break; }
            if (! pl.isLoaded()) break;
        }
        std::printf ("titre : %s\nstatut : %s\nson entendu : %.1f s\ncache complet, lecture sur fichier : %s (%s, %.1f s)\n", pl.title().toRawUTF8(), pl.status().toRawUTF8(),
                     heard, sawFile ? "oui" : "non", pl.file().getFullPathName().toRawUTF8(), pl.length());
        return 0;
    }
    if (argc > 1)   // print the bypass states of a standalone .settings file
    {
        auto xml = juce::XmlDocument::parse (juce::File (argv[1]));
        juce::MemoryBlock mb;
        for (auto* v : xml->getChildIterator()) if (v->getStringAttribute ("name") == "filterState") mb.fromBase64Encoding (v->getStringAttribute ("val"));
        SuiteProcessor s; s.setStateInformation (mb.getData(), (int) mb.getSize());
        if (argc > 4 && juce::String (argv[2]) == "export")   // write the suite state and the DUNE preset
        {
            juce::MemoryBlock a; s.getStateInformation (a); juce::File (argv[3]).replaceWithData (a.getData(), a.getSize());
            juce::MemoryBlock b; s.module (0).getStateInformation (b); juce::File (argv[4]).replaceWithData (b.getData(), b.getSize());
        }
        if (argc > 2 && juce::String (argv[2]) == "paysage-seul")   // Paysage alone, its tab shown
        {
            s.bypassParam (0).setValueNotifyingHost (1.0f); s.bypassParam (1).setValueNotifyingHost (1.0f);
            s.bypassParam (2).setValueNotifyingHost (0.0f);
            s.editorTab = 2;
            juce::MemoryBlock out; s.getStateInformation (out);
            for (auto* v : xml->getChildIterator()) if (v->getStringAttribute ("name") == "filterState") v->setAttribute ("val", out.toBase64Encoding());
            xml->writeTo (juce::File (argv[1]));
        }
        {
            SuiteProcessor d;   // defaults
            int changed = 0;
            for (auto* q : s.getParameters())
                if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (q))
                    for (auto* q2 : d.getParameters())
                        if (auto* r2 = dynamic_cast<juce::RangedAudioParameter*> (q2))
                            if (r2->paramID == r->paramID && std::abs (r->getValue() - r2->getValue()) > 1e-5f)
                            { ++changed; if (r->paramID.startsWith ("du_")) std::printf ("  %s = %s\n", r->paramID.toRawUTF8(), r->getCurrentValueAsText().toRawUTF8()); }
            std::printf ("reglages differents du defaut : %d\n", changed);
        }
        for (int m = 0; m < 3; ++m) std::printf ("%s : %s\n", SuiteProcessor::moduleName (m), s.bypassParam (m).get() ? "OFF (bypass)" : "ON");
        return 0;
    }
    const double fs = 48000; const int block = 512;
    const auto in = sig ((int) fs * 8);
    const bool offline = getenv ("OFFLINE") != nullptr;
    struct Case { const char* name; std::vector<std::pair<const char*, float>> p; };
    const Case cases[] = {
        { "defauts", {} },
        { "bande 1 +6 dB", { { "b1_gain", 6.0f } } },
        { "3 bandes +6/-6/+6, contrast +6, width 150", { { "b1_gain", 6.0f }, { "b2_gain", -6.0f }, { "b3_gain", 6.0f }, { "contrast", 6.0f }, { "width", 150.0f } } },
        { "harmoniques 60 %", { { "harm_on", 1 }, { "harm_amt", 60 } } },
        { "transient focus 80", { { "tr_on", 1 }, { "tr_focus", 80 } } },
        { "sortie -6 dB", { { "out", -6 } } },
        { "contrast +6 seul", { { "contrast", 6.0f } } },
        { "width 150 seul", { { "width", 150.0f } } },
    };
    for (auto& cs : cases)
    {
        // suite with Dune and Delta Comp bypassed, settings set while playing (as with the knobs), through the module's own parameters
        SuiteProcessor s; s.bypassParam (0).setValueNotifyingHost (1); s.bypassParam (1).setValueNotifyingHost (1);
        s.setPlayConfigDetails (2, 2, fs, block); s.setNonRealtime (offline); s.prepareToPlay (fs, block); pump (300);
        auto warm = in; runRT (s, warm, block);
        for (auto& [id, v] : cs.p) setP (s.module (2), id, v);
        pump (800); std::this_thread::sleep_for (std::chrono::milliseconds (1500)); pump (300);
        auto on = in; runRT (s, on, block);
        s.bypassParam (2).setValueNotifyingHost (1); pump (100);
        auto tmp = in; runRT (s, tmp, block);
        auto off = in; runRT (s, off, block);
        // bare Paysage, same settings, real time
        PaysageProcessor bare; bare.setPlayConfigDetails (2, 2, fs, block); bare.setNonRealtime (offline); bare.prepareToPlay (fs, block); pump (300);
        auto w2 = in; runRT (bare, w2, block);
        for (auto& [id, v] : cs.p) setP (bare, id, v);
        pump (800); std::this_thread::sleep_for (std::chrono::milliseconds (1500)); pump (300);
        auto b = in; runRT (bare, b, block);
        // bare is not delayed by the bypassed Dune/DComp: shift by their latency
        const int pre = s.module (0).getLatencySamples() + s.module (1).getLatencySamples();
        juce::AudioBuffer<float> bs (2, in.getNumSamples()); bs.clear();
        for (int c = 0; c < 2; ++c) bs.copyFrom (c, pre, b, c, 0, in.getNumSamples() - pre);
        std::printf ("%-45s actif vs bypass : %7.1f dB   suite vs Paysage seul : %7.1f dB  (lat PAYS %d)\n", cs.name,
                     rmsDiffDb (off, on, (int) fs * 2), rmsDiffDb (bs, on, (int) fs * 2), s.module (2).getLatencySamples());
    }
    return 0;
}
