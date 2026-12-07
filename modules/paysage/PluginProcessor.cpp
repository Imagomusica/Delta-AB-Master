#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
juce::NormalisableRange<float> logRange (float lo, float hi)
{
    return { lo, hi,
             [] (float s, float e, float n) { return s * std::pow (e / s, n); },
             [] (float s, float e, float v) { return std::log (v / s) / std::log (e / s); },
             nullptr };
}
juce::AudioParameterFloatAttributes hz()
{
    return juce::AudioParameterFloatAttributes().withLabel ("Hz").withStringFromValueFunction ([] (float v, int)
        { return v < 1000.0f ? juce::String (v, v < 100.0f ? 1 : 0) + " Hz" : juce::String (v / 1000.0f, v < 10000.0f ? 2 : 1) + " kHz"; });
}
juce::AudioParameterFloatAttributes dbs()
{
    return juce::AudioParameterFloatAttributes().withLabel ("dB").withStringFromValueFunction ([] (float v, int)
        { if (std::abs (v) < 0.05f) v = 0.0f; return (v > 0.0f ? "+" : "") + juce::String (v, 1) + " dB"; });
}
juce::AudioParameterFloatAttributes pcs()
{
    return juce::AudioParameterFloatAttributes().withLabel ("%").withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)) + " %"; });
}
juce::AudioParameterFloatAttributes msec()
{
    return juce::AudioParameterFloatAttributes().withLabel ("ms").withStringFromValueFunction ([] (float v, int) { return juce::String (v, v < 10.0f ? 1 : 0) + " ms"; });
}
const float kDefFreq[pays::kMaxBands] { 100.0f, 1000.0f, 8000.0f, 300.0f, 3000.0f, 50.0f, 15000.0f, 600.0f };
const char* kEqIds[] { "mode", "quality", "colour", "nbands", "lc_on", "lc_freq", "hc_on", "hc_freq", "contrast", "transfo",
                       "width", "rot_on", "rot_mode", "rot_angle" };
}

juce::AudioProcessorValueTreeState::ParameterLayout PaysageProcessor::layout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout l;
    auto pct = [] { return pcs(); };
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "mode", 1 }, "Phase", StringArray { "Naturelle", "Lineaire" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "quality", 1 }, "Resolution",
                                                   StringArray { "Court 0.35 s", "Moyen 0.7 s", "Standard 1.4 s", "Long 2.8 s", "Tres long 5.6 s" }, 2));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "colour", 1 }, "Couleur", StringArray { "Dune", "Weiss", "MAAT" }, 0));
    l.add (std::make_unique<AudioParameterInt> (ParameterID { "nbands", 1 }, "Bandes", 1, pays::kMaxBands, 3));
    for (int i = 0; i < pays::kMaxBands; ++i)
    {
        const String n = "Bande " + String (i + 1) + " ";
        l.add (std::make_unique<AudioParameterBool> (ParameterID { bid (i, "on"), 1 }, n + "On", true));
        l.add (std::make_unique<AudioParameterFloat> (ParameterID { bid (i, "freq"), 1 }, n + "Frequence", logRange (20.0f, 20000.0f), kDefFreq[i],
                                                      hz()));
        l.add (std::make_unique<AudioParameterFloat> (ParameterID { bid (i, "gain"), 1 }, n + "Gain", NormalisableRange<float> (-12.0f, 12.0f, 0.01f), 0.0f,
                                                      dbs()));
        l.add (std::make_unique<AudioParameterFloat> (ParameterID { bid (i, "bal"), 1 }, n + "Balance M/S", NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f, pct()));
    }
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "lc_on", 1 }, "Low cut On", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "lc_freq", 1 }, "Low cut", logRange (5.0f, 1000.0f), 20.0f, hz()));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "hc_on", 1 }, "High cut On", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "hc_freq", 1 }, "High cut", logRange (1000.0f, 40000.0f), 20000.0f, hz()));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "contrast", 1 }, "Contrast", NormalisableRange<float> (-12.0f, 12.0f, 0.01f), 0.0f,
                                                  dbs()));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "transfo", 1 }, "Transfo", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "width", 1 }, "Width", NormalisableRange<float> (0.0f, 200.0f, 0.1f), 100.0f, pct()));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "solo", 1 }, "Solo M/S", StringArray { "Off", "M", "S" }, 0));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "harm_on", 1 }, "Harmoniques On", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "harm_freq", 1 }, "Harmoniques frequence", logRange (20.0f, 8000.0f), 200.0f,
                                                  hz()));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "harm_amt", 1 }, "Harmoniques quantite", NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f, pct()));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "harm_decay", 1 }, "Harmoniques decroissance", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 50.0f, pct()));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "tr_on", 1 }, "Transient On", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "tr_focus", 1 }, "Blur/Focus", NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f, pct()));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "tr_time", 1 }, "Time", logRange (1.0f, 200.0f), 20.0f, msec()));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "tr_soft", 1 }, "Soft", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 30.0f, pct()));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "tr_phase", 1 }, "Phase transitoire", false));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "rot_on", 1 }, "Rotation On", false));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "rot_mode", 1 }, "Rotation mode", StringArray { "Mono", "L/R" }, 0));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "rot_angle", 1 }, "Rotation", NormalisableRange<float> (0.0f, 360.0f, 0.1f), 0.0f,
                                                  AudioParameterFloatAttributes().withLabel ("deg").withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)) + juce::String::fromUTF8 ("\u00b0"); })));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "blind", 1 }, "Blind", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "out", 1 }, "Sortie", NormalisableRange<float> (-24.0f, 24.0f, 0.01f), 0.0f,
                                                  dbs()));
    return l;
}

PaysageProcessor::PaysageProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PAYSAGE", layout())
{
    for (auto* p : getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
            apvts.addParameterListener (rp->paramID, this);
    designThread.startThread();
}

PaysageProcessor::~PaysageProcessor()
{
    cancelPendingUpdate();
    designThread.signalThreadShouldExit();
    designThread.notify();
    designThread.stopThread (5000);
}

bool PaysageProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainInputChannelSet() == juce::AudioChannelSet::stereo();
}

pays::Params PaysageProcessor::readParams() const
{
    pays::Params p;
    const int nb = juce::jlimit (1, pays::kMaxBands, (int) std::lround (get ("nbands")));
    for (int i = 0; i < pays::kMaxBands; ++i)
    {
        auto& b = p.band[i];
        b.on = i < nb && apvts.getRawParameterValue (bid (i, "on"))->load() > 0.5f;
        b.freq = apvts.getRawParameterValue (bid (i, "freq"))->load();
        b.gainDb = apvts.getRawParameterValue (bid (i, "gain"))->load();
        b.bal = apvts.getRawParameterValue (bid (i, "bal"))->load() / 100.0;
    }
    p.colour = juce::jlimit (0, 2, (int) std::lround (get ("colour")));
    p.lcOn = get ("lc_on") > 0.5f; p.lcFreq = get ("lc_freq");
    p.hcOn = get ("hc_on") > 0.5f; p.hcFreq = get ("hc_freq");
    p.contrastDb = get ("contrast");
    p.transfo = get ("transfo") > 0.5f;
    p.width = get ("width") / 100.0;
    p.rotOn = get ("rot_on") > 0.5f;
    p.rotMode = juce::jlimit (0, 1, (int) std::lround (get ("rot_mode")));
    p.rotDeg = get ("rot_angle");
    p.mode = juce::jlimit (0, 1, (int) std::lround (get ("mode")));
    p.quality = juce::jlimit (0, 4, (int) std::lround (get ("quality")));
    return p;
}

void PaysageProcessor::parameterChanged (const juce::String& id, float)
{
    if (id.startsWith ("b") && id.contains ("_")) { designThread.trigger(); return; }
    for (auto* e : kEqIds) if (id == e) { designThread.trigger(); return; }
    if (id.startsWith ("tr_") || id.startsWith ("harm_")) { dynDirty = true; triggerAsyncUpdate(); }
}

void PaysageProcessor::runDesign()
{
    std::lock_guard<std::mutex> lock (designMtx);
    double fs = fsNow.load();
    auto p = readParams();
    while (p.quality > 0 && eqd::irLengthFor (fs, p.quality) > (1 << 21)) --p.quality;   // bounded FFT at very high rates
    const auto d = pays::design (p, fs);
    convM.loadImpulseResponse (d.hM);
    convS.loadImpulseResponse (d.hS);
    designLatency = d.latency;
    triggerAsyncUpdate();
}

void PaysageProcessor::updateDynamics()
{
    trActive = get ("tr_on") > 0.5f;
    shaper.set (get ("tr_focus") / 100.0, get ("tr_time"), get ("tr_soft") / 100.0, trActive && get ("tr_phase") > 0.5f);
    harmActive = get ("harm_on") > 0.5f && std::abs (get ("harm_amt")) > 1e-4f;
    harm.set (get ("harm_freq"), get ("harm_amt") / 100.0, get ("harm_decay") / 100.0);
}

int PaysageProcessor::totalLatency() const
{
    const bool trPhase = get ("tr_on") > 0.5f && get ("tr_phase") > 0.5f;
    return designLatency.load() + (trPhase ? (int) std::lround (0.020 * fsNow.load()) : 0) + harm.latency();
}

void PaysageProcessor::handleAsyncUpdate()
{
    setLatencySamples (totalLatency());
}

void PaysageProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    fsNow = sampleRate;
    maxBlock = std::max (64, samplesPerBlock);
    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) maxBlock, 1 };
    convM.prepare (spec); convS.prepare (spec);
    bufM.setSize (1, maxBlock, false, false, true);
    bufS.setSize (1, maxBlock, false, false, true);
    for (auto* v : { &dL, &dR, &hL, &hR }) v->assign ((size_t) maxBlock, 0.0);
    shaper.prepare (sampleRate);
    harm.prepare (sampleRate, maxBlock);
    dlyL.assign ((size_t) harm.latency() + 1, 0.0); dlyR = dlyL; dlyPos = 0;
    updateDynamics(); dynDirty = false;
    outGain.reset (sampleRate, 0.02);
    outGain.setCurrentAndTargetValue (juce::Decibels::decibelsToGain ((double) get ("out")));
    runDesign();
    cancelPendingUpdate();
    setLatencySamples (totalLatency());
}

void PaysageProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int total = buffer.getNumSamples();
    if (buffer.getNumChannels() < 2) return;

    if (isNonRealtime())   // offline export: the filters must match the parameters before this block
    {
        if (designThread.dirty.exchange (false)) runDesign();
        else { std::lock_guard<std::mutex> wait (designMtx); }
        convM.settleOffline(); convS.settleOffline();
    }
    if (dynDirty.exchange (false)) updateDynamics();
    const int solo = juce::jlimit (0, 2, (int) std::lround (get ("solo")));
    outGain.setTargetValue (juce::Decibels::decibelsToGain ((double) get ("out")));
    const int hl = harm.latency();

    float* L = buffer.getWritePointer (0);
    float* R = buffer.getWritePointer (1);
    for (int start = 0; start < total; start += maxBlock)
    {
        const int n = std::min (maxBlock, total - start);
        float* m = bufM.getWritePointer (0);
        float* s = bufS.getWritePointer (0);
        for (int i = 0; i < n; ++i) { m[i] = 0.5f * (L[start + i] + R[start + i]); s[i] = 0.5f * (L[start + i] - R[start + i]); }
        auto conv = [n] (HotConv& c, juce::AudioBuffer<float>& b)
        {
            juce::dsp::AudioBlock<float> blk (b);
            auto sub = blk.getSubBlock (0, (size_t) n);
            juce::dsp::ProcessContextReplacing<float> ctx (sub);
            c.process (ctx);
        };
        conv (convM, bufM);
        conv (convS, bufS);
        for (int i = 0; i < n; ++i)
        {
            const double mm = m[i], ss = s[i];
            if (solo == 1)      { dL[(size_t) i] = mm; dR[(size_t) i] = mm; }
            else if (solo == 2) { dL[(size_t) i] = ss; dR[(size_t) i] = ss; }
            else                { dL[(size_t) i] = mm + ss; dR[(size_t) i] = mm - ss; }
        }
        if (trActive) shaper.process (dL.data(), dR.data(), n);
        if (harmActive) harm.process (dL.data(), dR.data(), hL.data(), hR.data(), n);
        const size_t dl = dlyL.size();
        for (int i = 0; i < n; ++i)
        {
            double yl = dL[(size_t) i], yr = dR[(size_t) i];
            if (hl > 0)   // dry path delayed like the harmonics (constant latency, harmonics on or off)
            {
                dlyL[(size_t) dlyPos] = yl; dlyR[(size_t) dlyPos] = yr;
                const size_t rd = (dlyPos + 1) % dl;          // buffer of hl + 1: oldest sample = hl samples ago
                yl = dlyL[rd]; yr = dlyR[rd];
                dlyPos = (int) rd;
            }
            if (harmActive) { yl += hL[(size_t) i]; yr += hR[(size_t) i]; }
            const double g = outGain.getNextValue();
            L[start + i] = (float) (yl * g);
            R[start + i] = (float) (yr * g);
        }
    }
}

void PaysageProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    if (auto xml = apvts.copyState().createXml()) copyXmlToBinary (*xml, dest);
}

void PaysageProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        if (xml->hasTagName (apvts.state.getType())) apvts.replaceState (juce::ValueTree::fromXml (*xml));
    designThread.trigger();
    dynDirty = true;
}

juce::AudioProcessorEditor* PaysageProcessor::createEditor() { return new PaysageEditor (*this); }

#ifndef SINEFORMA_SUITE
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new PaysageProcessor(); }

#endif
