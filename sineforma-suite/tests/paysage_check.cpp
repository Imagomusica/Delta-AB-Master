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
    if (argc > 4 && juce::String (argv[1]) == "--kst-render")   // --kst-render in.wav out.wav pct : Delta Comp neutral + K-STEREO
    {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (juce::File (argv[2])));
        const double fs = rd->sampleRate; const int block = 512; const int n = (int) rd->lengthInSamples;
        DeltaCompProcessor dc; dc.setPlayConfigDetails (2, 2, fs, block); dc.setNonRealtime (true);
        const float pct = (float) std::atof (argv[4]); setP (dc, "kstOn", pct > 0 ? 1.0f : 0.0f); setP (dc, "kStereo", pct);
        dc.prepareToPlay (fs, block); pump (200);
        const int lat = dc.getLatencySamples();
        juce::AudioBuffer<float> b (2, n + lat); b.clear(); rd->read (&b, 0, n, 0, true, true);
        runRT (dc, b, block);
        juce::AudioBuffer<float> o (2, n); for (int c = 0; c < 2; ++c) o.copyFrom (c, 0, b, c, lat, n);
        juce::File out (argv[3]); out.deleteFile();
        std::unique_ptr<juce::AudioFormatWriter> w (juce::WavAudioFormat().createWriterFor (out.createOutputStream().release(), fs, 2, 24, {}, 0));
        w->writeFromAudioSampleBuffer (o, 0, n);
        std::printf ("%s : K-STEREO %.0f %%, latence %d\n", argv[3], pct, lat);
        return 0;
    }
    if (argc > 1 && juce::String (argv[1]) == "--amb")   // ambience recovery: direct sound kept, diffuse sound raised
    {
        const double fs = 48000; const int block = 512; const int N = (int) fs * 8;
        juce::Random rnd (7);
        // direct: a coherent source panned slightly left (same signal both sides); room: independent noise L / R
        juce::AudioBuffer<float> dir (2, N), room (2, N);
        double ph = 0;
        for (int i = 0; i < N; ++i)
        {
            ph += 2 * M_PI * (220.0 + 30 * std::sin (i / fs * 2.0)) / fs;
            const float d = 0.3f * (float) (std::sin (ph) + 0.4 * std::sin (3 * ph) + 0.2 * std::sin (5.03 * ph));
            dir.setSample (0, i, d * 0.8f); dir.setSample (1, i, d * 0.6f);
            room.setSample (0, i, 0.05f * (rnd.nextFloat() * 2 - 1)); room.setSample (1, i, 0.05f * (rnd.nextFloat() * 2 - 1));
        }
        auto run = [&] (float pct, const juce::AudioBuffer<float>& in)
        {
            DeltaCompProcessor dc; dc.setPlayConfigDetails (2, 2, fs, block); dc.setNonRealtime (true);
            setP (dc, "kstOn", pct > 0 ? 1.0f : 0.0f); setP (dc, "kStereo", pct);
            dc.prepareToPlay (fs, block); pump (200); auto b = in; runRT (dc, b, block); return std::make_pair (b, dc.getLatencySamples());
        };
        auto mixb = dir; for (int c = 0; c < 2; ++c) mixb.addFrom (c, 0, room, c, 0, N);
        auto e = [&] (const juce::AudioBuffer<float>& b, int lat, const juce::AudioBuffer<float>* ref)
        {   double s = 0; for (int c = 0; c < 2; ++c) for (int i = (int) fs * 3; i < N; ++i) { const double v = b.getSample (c, i) - (ref ? ref->getSample (c, i - lat) : 0.0); s += v * v; } return 10 * std::log10 (s + 1e-30); };
        // linearity: process dir and room separately (the mask comes from the mix, so instead measure mix and subtract)
        auto [y0, lat0] = run (0, mixb);
        std::printf ("0 %% : ecart a l'entree retardee %.1f dB (latence %d)\n", e (y0, lat0, &mixb) - e (mixb, 0, nullptr), lat0);
        for (float pct : { 25.0f, 50.0f, 100.0f })
        {
            auto [y, lat] = run (pct, mixb);
            // projection: how much of the added signal correlates with dir vs room
            double cd = 0, cr = 0, dd = 0, rr = 0;
            for (int c = 0; c < 2; ++c) for (int i = (int) fs * 3; i < N; ++i)
            {
                const double add = y.getSample (c, i) - mixb.getSample (c, i - lat);
                const double d = dir.getSample (c, i - lat), r = room.getSample (c, i - lat);
                cd += add * d; cr += add * r; dd += d * d; rr += r * r;
            }
            std::printf ("%3.0f %% : son direct ajoute %+.1f dB, piece ajoutee %+.1f dB (gain relatif sur chaque partie)\n", pct,
                         20 * std::log10 (std::abs (1 + cd / dd)), 20 * std::log10 (std::abs (1 + cr / rr)));
        }
        return 0;
    }
    if (argc > 1 && juce::String (argv[1]) == "--grit")   // transient shaper distortion: steady tones and tone bursts
    {
        const double fs = 48000; const int block = 512; const int N = (int) fs * 6;
        auto run1 = [&] (float amt, juce::AudioBuffer<float> b)
        {
            DeltaCompProcessor dc; dc.setPlayConfigDetails (2, 2, fs, block); dc.setNonRealtime (true);
            setP (dc, "trOn", 1); setP (dc, "transient", amt);
            dc.prepareToPlay (fs, block); pump (200); runRT (dc, b, block); return b;
        };
        // distortion residue: what is left after removing the best fit of the input tones (sine and cosine at each f)
        auto residueDb = [&] (const juce::AudioBuffer<float>& y, std::vector<double> freqs, int from)
        {
            std::vector<double> v (y.getReadPointer (0) + from, y.getReadPointer (0) + y.getNumSamples());
            double tot = 0; for (double x : v) tot += x * x;
            std::vector<double> r = v;
            for (double f : freqs)
            {
                double a = 0, b = 0, cc = 0, ss = 0;
                for (size_t i = 0; i < r.size(); ++i) { const double w = 2 * M_PI * f * (double) i / fs; a += r[i] * std::cos (w); b += r[i] * std::sin (w); cc += std::cos (w) * std::cos (w); ss += std::sin (w) * std::sin (w); }
                a /= cc; b /= ss;
                for (size_t i = 0; i < r.size(); ++i) { const double w = 2 * M_PI * f * (double) i / fs; r[i] -= a * std::cos (w) + b * std::sin (w); }
            }
            double e = 0; for (double x : r) e += x * x;
            return 10 * std::log10 ((e + 1e-30) / (tot + 1e-30));
        };
        for (double f0 : { 50.0, 200.0, 1000.0 })
        {
            juce::AudioBuffer<float> b (2, N);
            for (int i = 0; i < N; ++i) for (int c = 0; c < 2; ++c) b.setSample (c, i, 0.3f * (float) std::sin (2 * M_PI * f0 * i / fs) + 0.1f * (float) std::sin (2 * M_PI * 3.1 * f0 * i / fs));
            std::printf ("sons tenus %4.0f + %4.0f Hz : residu  neutre %6.1f dB   +80 %6.1f dB   -80 %6.1f dB\n", f0, 3.1 * f0,
                         residueDb (run1 (0, b), { f0, 3.1 * f0 }, (int) fs * 2), residueDb (run1 (80, b), { f0, 3.1 * f0 }, (int) fs * 2), residueDb (run1 (-80, b), { f0, 3.1 * f0 }, (int) fs * 2));
        }
        return 0;
    }
    if (argc > 1 && juce::String (argv[1]) == "--kst")   // K-Stereo and transient shaper: do they change the sound?
    {
        const double fs = 48000; const int block = 512;
        auto base = sig ((int) fs * 10);
        for (int i = 0; i < base.getNumSamples(); i += (int) (fs / 4))   // drum-like hits every 250 ms
            for (int k = 0; k < 2000 && i + k < base.getNumSamples(); ++k)
                for (int c = 0; c < 2; ++c) base.addSample (c, i + k, 0.6f * std::exp (-k / 300.0f) * std::sin (0.08f * k));
        auto measure = [&] (std::vector<std::pair<const char*, float>> set, double& sideDb, double& crestDb, double& diffDb, juce::AudioBuffer<float>* ref)
        {
            DeltaCompProcessor dc; dc.setPlayConfigDetails (2, 2, fs, block); dc.setNonRealtime (true);
            for (auto& [id, v] : set) setP (dc, id, v);
            dc.prepareToPlay (fs, block); pump (200);
            auto b = base; runRT (dc, b, block);
            double ss = 0, mm = 0, pk = 0, e = 0, r = 0; const int from = (int) fs * 3;
            for (int i = from; i < b.getNumSamples(); ++i)
            {
                const double L = b.getSample (0, i), R = b.getSample (1, i);
                ss += 0.25 * (L - R) * (L - R); mm += 0.25 * (L + R) * (L + R); pk = std::max (pk, std::abs (L));
                if (ref) { const double d = L - ref->getSample (0, i); e += d * d; r += L * L; }
            }
            const int n = b.getNumSamples() - from;
            sideDb = 10 * std::log10 (ss / n + 1e-30) - 10 * std::log10 (mm / n + 1e-30);
            crestDb = 20 * std::log10 (pk + 1e-30) - 10 * std::log10 (mm / n + 1e-30);
            diffDb = ref ? 10 * std::log10 ((e + 1e-30) / (r + 1e-30)) : 0;
            return b;
        };
        double s0, c0, d0; auto ref = measure ({}, s0, c0, d0, nullptr);
        std::printf ("reference : side/mid %.2f dB, crete/rms %.2f dB\n", s0, c0);
        const std::vector<std::pair<const char*, std::vector<std::pair<const char*, float>>>> cases = {
            { "K-Stereo ON 30 %", { { "kstOn", 1 }, { "kStereo", 30 } } },
            { "K-Stereo ON 100 %", { { "kstOn", 1 }, { "kStereo", 100 } } },
            { "K-Stereo 100 % mais OFF", { { "kstOn", 0 }, { "kStereo", 100 } } },
            { "Transitoires +80 (ATT.)", { { "trOn", 1 }, { "transient", 80 } } },
            { "Transitoires -80 (ROND)", { { "trOn", 1 }, { "transient", -80 } } },
            { "Transitoires +80, duree 100 ms", { { "trOn", 1 }, { "transient", 80 }, { "trDur", 100 } } },
        };
        for (auto& [name, set] : cases)
        {
            double sd, cr, df; measure (set, sd, cr, df, &ref);
            std::printf ("%-32s side/mid %+6.2f dB   crete %+6.2f dB   ecart au neutre %6.1f dB\n", name, sd - s0, cr - c0, df);
        }
        return 0;
    }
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
        juce::MemoryBlock mb;
        if (juce::File (argv[1]).hasFileExtension ("sineforma")) juce::File (argv[1]).loadFileAsData (mb);   // a suite state (work file / autosave)
        else
        {
            auto xml = juce::XmlDocument::parse (juce::File (argv[1]));
            for (auto* v : xml->getChildIterator()) if (v->getStringAttribute ("name") == "filterState") mb.fromBase64Encoding (v->getStringAttribute ("val"));
        }
        SuiteProcessor s; s.setStateInformation (mb.getData(), (int) mb.getSize());
        if (argc > 4 && juce::String (argv[2]) == "export")   // write the suite state and the DUNE preset
        {
            juce::MemoryBlock a; s.getStateInformation (a); juce::File (argv[3]).replaceWithData (a.getData(), a.getSize());
            juce::MemoryBlock b; s.module (0).getStateInformation (b); juce::File (argv[4]).replaceWithData (b.getData(), b.getSize());
        }
        if (argc > 2 && juce::String (argv[2]) == "ab")   // A/B: output with monitor A vs B on his settings
        {
            const double fs = 48000; const int block = 512;
            s.setPlayConfigDetails (2, 2, fs, block); s.prepareToPlay (fs, block); s.abEnabled = true;
            auto src = sig ((int) fs * 12);
            std::vector<juce::AudioBuffer<float>> outs;
            for (int mon : { 1, 0, 1 })
            {
                s.monitor = mon; auto b = src; runRT (s, b, block); outs.push_back (b);
                double e = 0, eo = 0; const int from = (int) fs * 6;
                for (int i = from; i < b.getNumSamples(); ++i) { e += b.getSample (0, i) * b.getSample (0, i); eo += src.getSample (0, i) * src.getSample (0, i); }
                // delay-free compare: best lag of src vs output in 0..20000 samples, residual
                double best = 1e9; int bl = 0;
                int L0 = 0; for (int m = 0; m < 3; ++m) L0 += s.module (m).getLatencySamples();
                for (int lag = L0 - 200; lag < L0 + 200; lag += 1)
                {
                    double r = 0, rr = 0; for (int i = from; i < from + 4800; ++i) { const double d = b.getSample (0, i) - src.getSample (0, i - lag); r += d * d; rr += src.getSample (0, i - lag) * src.getSample (0, i - lag); }
                    const double v = 10 * std::log10 ((r + 1e-30) / (rr + 1e-30)); if (v < best) { best = v; bl = lag; }
                }
                std::printf ("monitor %s : niveau sortie %+.2f dB vs entree, ecart a l'original %.1f dB (decalage %d)\n", mon ? "B TRAITE" : "A ORIGINAL", 10 * std::log10 (e / eo), best, bl);
            }
            {   // octave bands, B vs A (both as heard, level match on)
                juce::dsp::FFT fft (14); const int N = 1 << 14;
                auto spec = [&] (const juce::AudioBuffer<float>& b, int ch) { std::vector<double> acc (N / 2, 0.0); std::vector<float> w (2 * N);
                    for (int st = (int) fs * 6; st + N < b.getNumSamples(); st += N / 2) { for (int i = 0; i < N; ++i) w[(size_t) i] = b.getSample (ch, st + i) * (float) (0.5 - 0.5 * std::cos (2 * M_PI * i / N)); std::fill (w.begin() + N, w.end(), 0.0f);
                        fft.performFrequencyOnlyForwardTransform (w.data()); for (int k = 0; k < N / 2; ++k) acc[(size_t) k] += (double) w[(size_t) k] * w[(size_t) k]; } return acc; };
                for (int ch : { 0, 1 }) { auto sb = spec (outs[0], ch), sa = spec (outs[1], ch);
                    std::printf ("%s : ", ch ? "R" : "L");
                    for (double f = 31.25; f < 20000; f *= 2) { double a = 0, b = 0; for (int k = (int) (f / std::sqrt (2.0) / fs * N); k < (int) (f * std::sqrt (2.0) / fs * N); ++k) { a += sa[(size_t) k]; b += sb[(size_t) k]; }
                        std::printf ("%g:%+.1f ", f, 10 * std::log10 (b / a)); }
                    std::printf ("\n"); }
                // side vs mid
                auto sm = [&] (const juce::AudioBuffer<float>& b) { double S = 0, M = 0; for (int i = (int) fs * 6; i < b.getNumSamples(); ++i) { const double l = b.getSample (0, i), r = b.getSample (1, i); S += (l - r) * (l - r); M += (l + r) * (l + r); } return 10 * std::log10 (S / M); };
                std::printf ("side/mid A %.1f dB, B %.1f dB\n", sm (outs[1]), sm (outs[0]));
                auto crest = [&] (const juce::AudioBuffer<float>& b) { double pk = 0, e = 0; int n = 0; for (int i = (int) fs * 6; i < b.getNumSamples(); ++i) { const double v = b.getSample (0, i); pk = std::max (pk, std::abs (v)); e += v * v; ++n; } return 20 * std::log10 (pk) - 10 * std::log10 (e / n); };
                std::printf ("crete/rms A %.1f dB, B %.1f dB\n", crest (outs[1]), crest (outs[0]));
            }
            for (int m = 0; m < 3; ++m) std::printf ("  latence %s : %d\n", SuiteProcessor::moduleName (m), s.module (m).getLatencySamples());
            std::printf ("latence %d, niveaux K orig %.1f traite %.1f\n", s.getLatencySamples(), s.loudOrig.load(), s.loudProc.load());
        }
        if (argc > 2 && juce::String (argv[2]) == "paysage-seul")   // Paysage alone, its tab shown
        {
            s.bypassParam (0).setValueNotifyingHost (1.0f); s.bypassParam (1).setValueNotifyingHost (1.0f);
            s.bypassParam (2).setValueNotifyingHost (0.0f);
            s.editorTab = 2;
            juce::MemoryBlock out; s.getStateInformation (out);
            auto xml = juce::XmlDocument::parse (juce::File (argv[1]));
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
                            { ++changed; if (r->paramID.startsWith (getenv ("PFX") ? getenv ("PFX") : "du_")) std::printf ("  %s = %s\n", r->paramID.toRawUTF8(), r->getCurrentValueAsText().toRawUTF8()); }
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
