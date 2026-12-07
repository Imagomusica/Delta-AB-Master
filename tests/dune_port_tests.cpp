// The four DUNE additions from GitHub (23 Nov), ported into the suite's DUNE:
//  - nothing changes with their defaults (vs the DUNE VST3 built from ~/DuneBuild options-max),
//  - pre-ringing blend: same magnitude, shorter latency, energy moved behind the peak,
//  - pre-ringing limiter caps Q, EQ on/off, oversampling on/off.
#include <juce_audio_processors/juce_audio_processors.h>
#include "../modules/dune/PluginProcessor.h"
#include <cstdio>
#include <complex>

static int fails = 0;
static void check (bool ok, const juce::String& w) { std::printf ("%s  %s\n", ok ? "OK  " : "FAIL", w.toRawUTF8()); if (! ok) ++fails; }
static void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

static void set (juce::AudioProcessor& p, const juce::String& id, float plain)
{
    for (auto* q : p.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (q))
            if (r->paramID == id) { r->setValueNotifyingHost (r->convertTo0to1 (plain)); return; }
    check (false, "parametre " + id);
}

static void prep (juce::AudioProcessor& p, double fs)
{
    p.setPlayConfigDetails (2, 2, fs, 512);
    p.setNonRealtime (true);
    p.prepareToPlay (fs, 512);
    pump (800);
}

static juce::AudioBuffer<float> run (juce::AudioProcessor& p, juce::AudioBuffer<float> b)
{
    juce::MidiBuffer mb;
    for (int pos = 0; pos < b.getNumSamples(); pos += 512)
    {
        juce::AudioBuffer<float> part (b.getArrayOfWritePointers(), 2, pos, juce::jmin (512, b.getNumSamples() - pos));
        p.processBlock (part, mb);
    }
    return b;
}

static juce::AudioBuffer<float> impulse (int n) { juce::AudioBuffer<float> b (2, n); b.clear(); b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f); return b; }

// magnitude (dB) of channel 0 at f, by DFT of the whole response
static double magDb (const juce::AudioBuffer<float>& b, double fs, double f)
{
    std::complex<double> s (0, 0);
    const double w = 2.0 * juce::MathConstants<double>::pi * f / fs;
    for (int i = 0; i < b.getNumSamples(); ++i) s += (double) b.getSample (0, i) * std::polar (1.0, -w * i);
    return 20.0 * std::log10 (std::abs (s) + 1e-30);
}

static int peakPos (const juce::AudioBuffer<float>& b)
{
    int k = 0; float m = 0;
    for (int i = 0; i < b.getNumSamples(); ++i) if (std::abs (b.getSample (0, i)) > m) { m = std::abs (b.getSample (0, i)); k = i; }
    return k;
}

static double energyBefore (const juce::AudioBuffer<float>& b, int pos)
{
    double e = 0, t = 0;
    for (int i = 0; i < b.getNumSamples(); ++i) { const double v = b.getSample (0, i); t += v * v; if (i < pos - 8) e += v * v; }
    return 10.0 * std::log10 ((e + 1e-30) / (t + 1e-30));
}

static void eqSettings (juce::AudioProcessor& p)
{
    set (p, "b3_gain", 4.0f); set (p, "b3_q", 8.0f);
    set (p, "b6_gain", -3.0f); set (p, "b6_q", 2.0f);
    set (p, "b1_freq", 30.0f);
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const double fs = 48000.0;
    const int N = 1 << 17;

    // A) defaults of the new parameters change nothing: suite DUNE vs the DUNE VST3 built from ~/DuneBuild
    if (argc > 1)
    {
        juce::VST3PluginFormat fmt;
        juce::OwnedArray<juce::PluginDescription> d;
        fmt.findAllTypesForFile (d, argv[1]);
        juce::String err;
        auto ref = d.isEmpty() ? nullptr : fmt.createInstanceFromDescription (*d[0], fs, 512, err);
        check (ref != nullptr, "DUNE de reference charge (" + juce::String (argv[1]) + ")");
        if (ref)
        {
            MasteringEQAudioProcessor dune;
            eqSettings (dune);
            juce::MemoryBlock st; dune.getStateInformation (st);
            for (auto* q : ref->getParameters())       // hosted VST3: copy the settings parameter by parameter
                for (auto* q2 : dune.getParameters())
                    if (q->getName (128) == q2->getName (128)) q->setValueNotifyingHost (q2->getValue());
            prep (*ref, fs); prep (dune, fs);
            juce::AudioBuffer<float> noise (2, N); juce::Random r (5);
            for (int c = 0; c < 2; ++c) for (int i = 0; i < N; ++i) noise.setSample (c, i, 0.3f * (r.nextFloat() * 2 - 1));
            run (*ref, noise); run (dune, noise); pump (1500);           // let any filter crossfade finish
            const auto a = run (*ref, noise), b = run (dune, noise);
            int same = 0, tot = 0;
            for (auto* q : ref->getParameters())
                for (auto* q2 : dune.getParameters())
                    if (auto* r2 = dynamic_cast<juce::RangedAudioParameter*> (q2))
                        if (q->getName (128) == r2->getName (128)) { ++tot; if (std::abs (q->getValue() - r2->getValue()) < 1e-5f) ++same; else std::printf ("  diff %s\n", r2->paramID.toRawUTF8()); }
            std::printf ("  parametres identiques %d/%d\n", same, tot);
            double e = 0, t = 0;
            for (int c = 0; c < 2; ++c) for (int i = 0; i < N; ++i) { const double x = a.getSample (c, i), y = b.getSample (c, i); e += (x - y) * (x - y); t += x * x; }
            const double db = 10.0 * std::log10 ((e + 1e-30) / (t + 1e-30));
            check (ref->getLatencySamples() == dune.getLatencySamples() && db < -120.0,
                   "nouveaux reglages a leur defaut = DUNE d'avant (" + juce::String (db, 1) + " dB, latence " + juce::String (dune.getLatencySamples()) + ")");
        }
    }

    // B) pre-ringing blend
    {
        MasteringEQAudioProcessor lin, half;
        eqSettings (lin); eqSettings (half);
        set (half, "eq_pre", 50.0f);
        prep (lin, fs); prep (half, fs);
        const auto a = run (lin, impulse (N)), b = run (half, impulse (N));
        double worst = 0;
        for (double f : { 40.0, 100.0, 200.0, 500.0, 1000.0, 3000.0, 6000.0, 10000.0, 16000.0 })
            worst = std::max (worst, std::abs (magDb (a, fs, f) - magDb (b, fs, f)));
        check (worst < 0.05, "pre-ringing 50 % : meme courbe (ecart max " + juce::String (worst, 3) + " dB)");
        check (half.getLatencySamples() < lin.getLatencySamples() * 0.6,
               "latence " + juce::String (lin.getLatencySamples()) + " -> " + juce::String (half.getLatencySamples()) + " ech.");
        const double ea = energyBefore (a, peakPos (a)), eb = energyBefore (b, peakPos (b));
        check (eb < ea - 3.0, "energie avant le pic " + juce::String (ea, 1) + " -> " + juce::String (eb, 1) + " dB");
    }

    // C) limiter: Q 8 capped at Q 2 = the same band designed at Q 2
    {
        MasteringEQAudioProcessor lim, q2;
        set (lim, "b3_gain", 6.0f); set (lim, "b3_q", 8.0f); set (lim, "pr_lim", 1.0f); set (lim, "pr_qmax", 2.0f);
        set (q2, "b3_gain", 6.0f); set (q2, "b3_q", 2.0f);
        prep (lim, fs); prep (q2, fs);
        const auto a = run (lim, impulse (N)), b = run (q2, impulse (N));
        double worst = 0;
        for (double f : { 100.0, 150.0, 200.0, 260.0, 400.0 }) worst = std::max (worst, std::abs (magDb (a, fs, f) - magDb (b, fs, f)));
        check (worst < 0.01, "limiteur : Q 8 plafonne a 2 (ecart " + juce::String (worst, 4) + " dB)");
    }

    // D) EQ off: flat; oversampling off: no SRC latency
    {
        MasteringEQAudioProcessor off;
        eqSettings (off); set (off, "eq_on", 0.0f);
        prep (off, fs);
        const auto a = run (off, impulse (N));
        double worst = 0;
        for (double f : { 30.0, 200.0, 1000.0, 6000.0, 15000.0 }) worst = std::max (worst, std::abs (magDb (a, fs, f)));
        check (worst < 0.01, "EQ coupe : reponse plate (ecart " + juce::String (worst, 4) + " dB)");

        MasteringEQAudioProcessor os, nos;
        set (os, "proc_os", 2.0f); set (nos, "proc_os", 2.0f); set (nos, "os_on", 0.0f);
        prep (os, fs); prep (nos, fs);
        check (nos.getLatencySamples() < os.getLatencySamples(),
               "oversampling 4x coupe : latence " + juce::String (os.getLatencySamples()) + " -> " + juce::String (nos.getLatencySamples()));
    }
    std::printf ("%s\n", fails == 0 ? "TOUT OK" : "ECHECS");
    return fails;
}
