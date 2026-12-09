// Suite tests: the suite must sound exactly like the three plugins in series, its bypasses must give the input back
// delayed by the reported latency, forwarded parameters must reach the modules, and the state must round-trip.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../Source/SuiteProcessor.h"
#include "../Source/ForwardParam.h"
#include "../modules/dune/PluginProcessor.h"
#include "../modules/deltacomp/PluginProcessor.h"
#include "../modules/paysage/PluginProcessor.h"
#include <cstdio>
#include <random>

static int failures = 0;
static void check (bool ok, const juce::String& what)
{
    std::printf ("%s  %s\n", ok ? "OK  " : "FAIL", what.toRawUTF8());
    if (! ok) ++failures;
}

static void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

// pink-ish noise with a few transients, -12 dBFS RMS, stereo, decorrelated
static juce::AudioBuffer<float> makeSignal (int n, double fs)
{
    juce::AudioBuffer<float> b (2, n);
    std::mt19937 rng (1234);
    std::normal_distribution<float> nd (0.0f, 1.0f);
    float s[2] { 0, 0 };
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < 2; ++c)
        {
            s[c] = 0.97f * s[c] + 0.03f * nd (rng) * 6.0f;
            float v = 0.25f * s[c] + 0.03f * nd (rng);
            if ((i % (int) fs) < 200) v += 0.5f * std::sin (0.05f * (float) i);
            b.setSample (c, i, v);
        }
    return b;
}

static juce::AudioBuffer<float> run (juce::AudioProcessor& p, const juce::AudioBuffer<float>& in, int block)
{
    juce::AudioBuffer<float> out (in);
    juce::MidiBuffer mb;
    for (int pos = 0; pos < out.getNumSamples(); pos += block)
    {
        const int len = juce::jmin (block, out.getNumSamples() - pos);
        juce::AudioBuffer<float> part (out.getArrayOfWritePointers(), 2, pos, len);
        p.processBlock (part, mb);
    }
    return out;
}

static double diffDb (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int shiftB = 0, int skip = 0)
{
    double e = 0, r = 0;
    for (int c = 0; c < 2; ++c)
        for (int i = skip; i + shiftB < a.getNumSamples(); ++i)
        {
            const double x = a.getSample (c, i), y = b.getSample (c, i + shiftB);
            e += (x - y) * (x - y); r += x * x;
        }
    return 10.0 * std::log10 ((e + 1e-30) / (r + 1e-30));
}

static void prepare (juce::AudioProcessor& p, double fs, int block)
{
    p.setPlayConfigDetails (2, 2, fs, block);
    p.setNonRealtime (true);   // offline: Dune designs synchronously
    p.prepareToPlay (fs, block);
    pump (1500);
}

static juce::RangedAudioParameter* findParam (juce::AudioProcessor& p, const juce::String& id)
{
    for (auto* q : p.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (q)) if (r->paramID == id) return r;
    return nullptr;
}

static void setParam (juce::AudioProcessor& p, const juce::String& id, float plain)
{
    if (auto* r = findParam (p, id)) { r->setValueNotifyingHost (r->convertTo0to1 (plain)); }
    else check (false, "parametre introuvable " + id);
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    const int block = 512;
    for (double fs : { 44100.0, 96000.0 })
    {
        std::printf ("\n== %.1f kHz\n", fs / 1000.0);
        const auto in = makeSignal ((int) (fs * 6), fs);

        // 1) suite with its defaults == Dune -> Delta Comp -> Paysage run one after the other
        SuiteProcessor suite;
        prepare (suite, fs, block);
        MasteringEQAudioProcessor dune; DeltaCompProcessor dc; PaysageProcessor pay;
        prepare (dune, fs, block); prepare (dc, fs, block); prepare (pay, fs, block);
        const auto ref = run (pay, run (dc, run (dune, in, block), block), block);
        const auto out = run (suite, in, block);
        const double d = diffDb (ref, out);
        check (d < -140.0, "suite = trois plugins en serie (" + juce::String (d, 1) + " dB)");
        int sum = dune.getLatencySamples() + dc.getLatencySamples() + pay.getLatencySamples();
        check (suite.getLatencySamples() == sum, "latence annoncee " + juce::String (suite.getLatencySamples()) + " = somme " + juce::String (sum)
               + " (DUNE " + juce::String (dune.getLatencySamples()) + ", DCOMP " + juce::String (dc.getLatencySamples()) + ", PAYS " + juce::String (pay.getLatencySamples()) + ")");

        // 2) all three bypassed: input delayed by the total latency, exactly
        {
            SuiteProcessor s2;
            for (int m = 0; m < 3; ++m) s2.bypassParam (m).setValueNotifyingHost (1.0f);
            prepare (s2, fs, block);
            const auto o2 = run (s2, in, block);
            const int lat = s2.getLatencySamples();
            const double d2 = diffDb (in, o2, lat, 0);
            check (d2 < -140.0, "3 bypass = entree retardee de " + juce::String (lat) + " ech. (" + juce::String (d2, 1) + " dB)");
        }

        // 3) forwarded parameters reach the module: Delta Comp threshold through the suite vs the plugin itself
        {
            SuiteProcessor s3; DeltaCompProcessor dc3;
            prepare (s3, fs, block); prepare (dc3, fs, block);
            for (int m : { 0, 2 }) s3.bypassParam (m).setValueNotifyingHost (1.0f);
            // a real compression setting, written through the suite on one side and on the bare plugin on the other
            const std::pair<const char*, float> settings[] = { { "dnOn", 1.0f }, { "thr1", -30.0f }, { "ratio1", 3.0f }, { "att1", 5.0f },
                                                               { "rel1", 120.0f }, { "pkOn", 1.0f }, { "pkThr", -12.0f }, { "out", 2.0f } };
            int moved = 0;
            for (auto& [id, v] : settings)
                if (auto* r = findParam (dc3, id))
                    if (auto* f = findParam (s3, juce::String ("dc_") + id))
                    {
                        r->setValueNotifyingHost (r->convertTo0to1 (v));
                        f->setValueNotifyingHost (r->convertTo0to1 (v));
                        moved += std::abs (static_cast<juce::AudioProcessorParameter*> (r)->getValue() - static_cast<juce::AudioProcessorParameter*> (f)->getValue()) < 1e-6f ? 1 : 0;
                    }
            prepare (dc3, fs, block); prepare (s3, fs, block);
            pump (500);
            // the bypassed Dune in front delays the signal: give the bare plugin the same delayed input (its loudness
            // detectors see the same leading silence), and line up the bypassed Paysage behind it
            const int duLat = s3.module (SuiteProcessor::Dune).getLatencySamples();
            const int paLat = s3.module (SuiteProcessor::Paysage).getLatencySamples();
            juce::AudioBuffer<float> inDel (2, in.getNumSamples()); inDel.clear();
            for (int c = 0; c < 2; ++c) inDel.copyFrom (c, duLat, in, c, 0, in.getNumSamples() - duLat);
            const auto a = run (dc3, inDel, block);
            const auto b = run (s3, in, block);
            const double d3 = diffDb (a, b, paLat, 0);
            check (moved == 8 && d3 < -120.0, juce::String (moved) + " reglages Delta Comp via la suite = plugin seul (" + juce::String (d3, 1) + " dB)");
            const double changed = diffDb (in, a, dc3.getLatencySamples(), 0);
            check (changed > -60.0, "ces reglages changent bien le son (" + juce::String (changed, 1) + " dB)");

            // 4) state round trip
            juce::MemoryBlock st; s3.getStateInformation (st);
            SuiteProcessor s4; s4.setStateInformation (st.getData(), (int) st.getSize());
            prepare (s4, fs, block);
            int same = 0, total = 0;
            for (auto* q : s3.getParameters())
                if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (q))
                {
                    ++total;
                    if (auto* r4 = findParam (s4, r->paramID)) same += std::abs (r4->getValue() - r->getValue()) < 1e-6f ? 1 : 0;
                }
            check (same == total, "etat sauve et recharge : " + juce::String (same) + "/" + juce::String (total) + " parametres");
            const auto c4 = run (s4, in, block);
            const auto c3 = run (s3, in, block);
            juce::ignoreUnused (c3);
            SuiteProcessor s5; s5.setStateInformation (st.getData(), (int) st.getSize()); prepare (s5, fs, block);
            const double d5 = diffDb (run (s5, in, block), c4);
            check (d5 < -140.0, "son identique apres rechargement (" + juce::String (d5, 1) + " dB)");
        }

        // 5) order: Paysage first etc. still = the plugins in that order
        {
            SuiteProcessor s6; s6.orderParam().setValueNotifyingHost (s6.orderParam().convertTo0to1 (5));   // Paysage > DComp > Dune
            prepare (s6, fs, block);
            MasteringEQAudioProcessor du6; DeltaCompProcessor dc6; PaysageProcessor pa6;
            prepare (du6, fs, block); prepare (dc6, fs, block); prepare (pa6, fs, block);
            const auto r6 = run (du6, run (dc6, run (pa6, in, block), block), block);
            const double d6 = diffDb (r6, run (s6, in, block));
            check (d6 < -140.0, "ordre PAYSAGE > DELTA COMP > DUNE = plugins dans cet ordre (" + juce::String (d6, 1) + " dB)");
        }
        // 6) standalone export: a file rendered offline = the suite in real time, latency removed, same length
        {
            auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("sf_render_test");
            dir.createDirectory();
            auto fin = dir.getChildFile ("in.wav"), fout = dir.getChildFile ("out.wav");
            fin.deleteFile();
            {
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (fin.createOutputStream().release(), fs, 2, 32, {}, 0));
                w->writeFromAudioSampleBuffer (in, 0, in.getNumSamples());
            }
            SuiteProcessor s7; prepare (s7, fs, block);
            const auto res = SuiteProcessor::renderFile (s7, fin, fout, 32, {});
            juce::AudioFormatManager fm; fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (fout));
            const int lat = suite.getLatencySamples();
            bool okLen = rd != nullptr && rd->lengthInSamples == in.getNumSamples();
            double d7 = 0;
            if (rd != nullptr)
            {
                juce::AudioBuffer<float> got (2, (int) rd->lengthInSamples);
                rd->read (&got, 0, got.getNumSamples(), 0, true, true);
                // got[i] == out[i + lat] over what the real-time run has
                juce::AudioBuffer<float> refShift (2, in.getNumSamples() - lat);
                for (int c = 0; c < 2; ++c) refShift.copyFrom (c, 0, out, c, lat, refShift.getNumSamples());
                juce::AudioBuffer<float> gotCut (2, refShift.getNumSamples());
                for (int c = 0; c < 2; ++c) gotCut.copyFrom (c, 0, got, c, 0, gotCut.getNumSamples());
                d7 = diffDb (refShift, gotCut);
            }
            check (res.wasOk() && okLen && d7 < -140.0, "export fichier = suite, latence retiree, meme longueur (" + juce::String (d7, 1) + " dB) " + res.getErrorMessage());
            const auto res24 = SuiteProcessor::renderFile (s7, fin, dir.getChildFile ("out24.wav"), 24, {});
            std::unique_ptr<juce::AudioFormatReader> r24 (fm.createReaderFor (dir.getChildFile ("out24.wav")));
            check (res24.wasOk() && r24 != nullptr && r24->bitsPerSample == 24 && r24->lengthInSamples == in.getNumSamples(), "export 24 bits");
            dir.deleteRecursively();
        }
        std::printf ("parametres exposes a l'hote : %d\n", suite.getParameters().size());
    }
    std::printf ("\n%s (%d echec%s)\n", failures == 0 ? "TOUT OK" : "ECHECS", failures, failures > 1 ? "s" : "");
    return failures == 0 ? 0 : 1;
}
