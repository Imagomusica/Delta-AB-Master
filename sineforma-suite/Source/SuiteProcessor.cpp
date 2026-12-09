#include "SuiteProcessor.h"
#include "SuiteEditor.h"
#include "ForwardParam.h"
#include "../modules/dune/PluginProcessor.h"
#include "../modules/deltacomp/PluginProcessor.h"
#include "../modules/paysage/PluginProcessor.h"

namespace
{
    const char* kIds[]    = { "dune", "deltacomp", "paysage" };
    const char* kPrefix[] = { "du_", "dc_", "pa_" };
    const char* kNames[]  = { "DUNE", "MEGALITH", "PAYSAGE" };   // MEGALITH = ex Delta Comp (ids and dc_ prefixes kept: old sessions load)
    const char* kShort[]  = { "DUNE ", "MEGA ", "PAYS " };
    constexpr double kRingSeconds = 8.0;   // longest module latency the bypass can follow (Dune 5.6 s IR: 2.8 s)
}

const char* SuiteProcessor::moduleName (int m)  { return kNames[juce::jlimit (0, 2, m)]; }
const char* SuiteProcessor::moduleShort (int m) { return kShort[juce::jlimit (0, 2, m)]; }

std::array<int, 3> SuiteProcessor::orderFor (int index)
{
    static const std::array<int, 3> perms[6] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
    return perms[juce::jlimit (0, 5, index)];
}

juce::StringArray SuiteProcessor::orderNames()
{
    juce::StringArray s;
    for (int i = 0; i < 6; ++i)
    {
        const auto o = orderFor (i);
        s.add (juce::String (kNames[o[0]]) + " > " + kNames[o[1]] + " > " + kNames[o[2]]);
    }
    return s;
}

SuiteProcessor::SuiteProcessor()
    : AudioProcessor (BusesProperties().withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
    const ScopedFpMask fpMask;
    mods[Dune]      = std::make_unique<MasteringEQAudioProcessor>();
    mods[DeltaComp] = std::make_unique<DeltaCompProcessor>();
    mods[Paysage]   = std::make_unique<PaysageProcessor>();

    // the suite's own parameters first
    auto o = std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "sf_order", 1 }, "Ordre", orderNames(), 0);
    order = o.get();
    addParameter (o.release());
    for (int m = 0; m < kNumModules; ++m)
    {
        auto b = std::make_unique<juce::AudioParameterBool> (juce::ParameterID { juce::String ("sf_bypass_") + kIds[m], 1 },
                                                             juce::String ("Bypass ") + kNames[m], false);
        bypass[(size_t) m] = b.get();
        addParameter (b.release());
    }

    // then every module parameter, in groups
    for (int m = 0; m < kNumModules; ++m)
    {
        auto group = std::make_unique<juce::AudioProcessorParameterGroup> (kIds[m], kNames[m], " | ");
        for (auto* p : mods[(size_t) m]->getParameters())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
                group->addChild (std::make_unique<ForwardParam> (*rp, kPrefix[m], kShort[m]));
        addParameterGroup (std::move (group));
    }

    for (auto& m : mods) m->setPlayConfigDetails (2, 2, 48000.0, 512);
}

SuiteProcessor::~SuiteProcessor()
{
    cancelPendingUpdate();
    for (auto* prm : getParameters())   // before the modules die (see ForwardParam::detach)
        if (auto* f = dynamic_cast<ForwardParam*> (prm)) f->detach();
}

bool SuiteProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void SuiteProcessor::setNonRealtime (bool nr) noexcept
{
    AudioProcessor::setNonRealtime (nr);
    for (auto& m : mods) m->setNonRealtime (nr);
}

void SuiteProcessor::KW::design (double fs)
{
    {   // high shelf
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan (juce::MathConstants<double>::pi * f0 / fs), Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        b[0][0] = (Vh + Vb * K / Q + K * K) / a0; b[0][1] = 2.0 * (K * K - Vh) / a0; b[0][2] = (Vh - Vb * K / Q + K * K) / a0;
        a[0][1] = 2.0 * (K * K - 1.0) / a0; a[0][2] = (1.0 - K / Q + K * K) / a0;
    }
    {   // high pass
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan (juce::MathConstants<double>::pi * f0 / fs), a0 = 1.0 + K / Q + K * K;
        b[1][0] = 1.0; b[1][1] = -2.0; b[1][2] = 1.0;
        a[1][1] = 2.0 * (K * K - 1.0) / a0; a[1][2] = (1.0 - K / Q + K * K) / a0;
    }
    std::memset (z, 0, sizeof (z));
}

double SuiteProcessor::KW::process (int ch, double x)
{
    for (int s = 0; s < 2; ++s)   // transposed direct form II
    {
        auto& zz = z[ch][s];
        const double y = b[s][0] * x + zz[0];
        zz[0] = b[s][1] * x - a[s][1] * y + zz[1];
        zz[1] = b[s][2] * x - a[s][2] * y;
        x = y;
    }
    return x;
}

void SuiteProcessor::allocateDelays()
{
    ringSize = (int) std::ceil (kRingSeconds * fs) + maxBlock + 16;
    for (auto& r : origRing) r.assign ((size_t) ringSize, 0.0f);
    origWrite = 0;
    kwOrig.design (fs); kwProc.design (fs);
    msOrig = msProc = msCount = 0.0;
    for (int m = 0; m < kNumModules; ++m)
    {
        auto& d = dry[(size_t) m];
        for (auto& r : d.ring) r.assign ((size_t) ringSize, 0.0f);
        d.write = 0;
        d.mix = bypass[(size_t) m]->get() ? 1.0f : 0.0f;
    }
}

void SuiteProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const ScopedFpMask fpMask;
    fs = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);
    for (auto& m : mods)
    {
        m->setPlayConfigDetails (2, 2, sampleRate, maxBlock);
        m->setNonRealtime (isNonRealtime());
        m->prepareToPlay (sampleRate, maxBlock);
    }
    allocateDelays();
    player.prepare (sampleRate, maxBlock);
    dryIn.setSize (2, maxBlock, false, false, true);
    curOrder = order->getIndex();
    fadeGain = 1.0f; fadeStep = 0.0f;

    int lat = 0;
    for (auto& m : mods) lat += m->getLatencySamples();
    wantedLatency = lat; reportedLatency = lat;
    setLatencySamples (lat);
}

void SuiteProcessor::releaseResources()
{
    for (auto& m : mods) m->releaseResources();
    player.release();
}

double SuiteProcessor::getTailLengthSeconds() const
{
    double t = 0.0;
    for (auto& m : mods) t += m->getTailLengthSeconds();
    return t;
}

void SuiteProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const ScopedFpMask fpMask;
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    if (n <= 0 || buffer.getNumChannels() < 2) return;
    if (n > maxBlock)   // a host sent more than it announced: process in pieces
    {
        for (int pos = 0; pos < n; pos += maxBlock)
        {
            const int len = juce::jmin (maxBlock, n - pos);
            juce::AudioBuffer<float> part (buffer.getArrayOfWritePointers(), 2, pos, len);
            juce::MidiBuffer mb;
            processBlock (part, mb);
        }
        return;
    }

    player.fill (buffer);   // standalone: the dropped file in place of the audio input
    const bool ab = abEnabled.load();
    if (ab)
        for (int c = 0; c < 2; ++c)
        {
            const float* x = buffer.getReadPointer (c);
            auto& r = origRing[(size_t) c];
            int w = origWrite;
            for (int i = 0; i < n; ++i) { r[(size_t) w] = x[i]; if (++w == ringSize) w = 0; }
        }
    for (int c = 0; c < 2; ++c) inPeak[c] = juce::jmax (inPeak[c].load(), buffer.getMagnitude (c, 0, n));

    const float bypassK = (float) std::exp (-1.0 / (0.02 * fs));   // 20 ms crossfade
    for (int idx : orderFor (curOrder))
    {
        auto& d = dry[(size_t) idx];
        auto& mod = *mods[(size_t) idx];

        // dry history (always written, so the bypass can come in at any time)
        for (int c = 0; c < 2; ++c)
        {
            const float* x = buffer.getReadPointer (c);
            auto& r = d.ring[(size_t) c];
            int w = d.write;
            for (int i = 0; i < n; ++i) { r[(size_t) w] = x[i]; if (++w == ringSize) w = 0; }
        }

        noMidi.clear();
        mod.processBlock (buffer, noMidi);

        const float target = bypass[(size_t) idx]->get() ? 1.0f : 0.0f;
        if (target > 0.0f || d.mix > 1.0e-6f)
        {
            const int lat = juce::jlimit (0, ringSize - n - 1, mod.getLatencySamples());
            float mix = d.mix;
            float* L = buffer.getWritePointer (0);
            float* R = buffer.getWritePointer (1);
            int rd = d.write - lat; if (rd < 0) rd += ringSize;
            for (int i = 0; i < n; ++i)
            {
                mix = target + (mix - target) * bypassK;
                L[i] += mix * (d.ring[0][(size_t) rd] - L[i]);
                R[i] += mix * (d.ring[1][(size_t) rd] - R[i]);
                if (++rd == ringSize) rd = 0;
            }
            d.mix = (std::abs (mix - target) < 1.0e-5f) ? target : mix;
        }
        d.write = (d.write + n) % ringSize;
    }

    // a new chain order: fade out, swap at the block boundary, fade in (10 ms each way)
    const int wantOrder = order->getIndex();
    if (wantOrder != curOrder && fadeStep >= 0.0f) fadeStep = -1.0f / (float) (0.01 * fs);
    if (fadeStep != 0.0f || fadeGain < 1.0f)
    {
        for (int i = 0; i < n; ++i)
        {
            fadeGain = juce::jlimit (0.0f, 1.0f, fadeGain + fadeStep);
            buffer.getWritePointer (0)[i] *= fadeGain;
            buffer.getWritePointer (1)[i] *= fadeGain;
        }
        if (fadeGain <= 0.0f && fadeStep < 0.0f) { curOrder = wantOrder; fadeStep = 1.0f / (float) (0.01 * fs); }
        else if (fadeGain >= 1.0f && fadeStep > 0.0f) fadeStep = 0.0f;
    }

    if (ab) abOutput (buffer, n);
    else if (mixOrig != 0.0f) mixOrig = 0.0f;

    for (int c = 0; c < 2; ++c) outPeak[c] = juce::jmax (outPeak[c].load(), buffer.getMagnitude (c, 0, n));

    int lat = 0;
    for (auto& m : mods) lat += m->getLatencySamples();
    if (lat != wantedLatency.load()) { wantedLatency = lat; triggerAsyncUpdate(); }
}

void SuiteProcessor::abOutput (juce::AudioBuffer<float>& buffer, int n)
{
    int lat = 0;
    for (auto& m : mods) lat += m->getLatencySamples();
    lat = juce::jlimit (0, ringSize - n - 1, lat);
    int rd = origWrite - lat; if (rd < 0) rd += ringSize;
    float* L = buffer.getWritePointer (0);
    float* R = buffer.getWritePointer (1);

    if (loudReset.exchange (false)) { msOrig = msProc = msCount = 0.0; loudOrig = -120.0f; loudProc = -120.0f; }
    // loudness of both, K-weighted: running mean from the start, then a 20 s memory; silent blocks do not count
    double eo = 0.0, ep = 0.0;
    for (int i = 0, r = rd; i < n; ++i)
    {
        const double ol = kwOrig.process (0, origRing[0][(size_t) r]), orr = kwOrig.process (1, origRing[1][(size_t) r]);
        const double pl = kwProc.process (0, L[i]), pr = kwProc.process (1, R[i]);
        eo += ol * ol + orr * orr; ep += pl * pl + pr * pr;
        if (++r == ringSize) r = 0;
    }
    eo /= n; ep /= n;
    if (eo > 1e-8 || ep > 1e-8)
    {
        msCount = juce::jmin (msCount + n, 20.0 * fs);
        const double k = n / msCount;
        msOrig += k * (eo - msOrig); msProc += k * (ep - msProc);
        loudOrig = (float) (-0.691 + 10.0 * std::log10 (msOrig + 1e-12));
        loudProc = (float) (-0.691 + 10.0 * std::log10 (msProc + 1e-12));
    }
    float go = 1.0f, gp = 1.0f;
    if (levelMatch.load() && msCount > 0.5 * fs)
    {
        const float d = juce::jlimit (-24.0f, 24.0f, loudProc.load() - loudOrig.load());   // processed louder: bring it down, never up
        if (d > 0.0f) gp = juce::Decibels::decibelsToGain (-d); else go = juce::Decibels::decibelsToGain (d);
    }

    const float target = monitor.load() == 0 ? 1.0f : 0.0f;
    const float kMix = (float) std::exp (-1.0 / (0.004 * fs));    // ~10 ms switch, no click
    const float kGain = (float) std::exp (-1.0 / (0.2 * fs));
    for (int i = 0; i < n; ++i)
    {
        mixOrig = target + (mixOrig - target) * kMix;
        gainOrig = go + (gainOrig - go) * kGain;
        gainProc = gp + (gainProc - gp) * kGain;
        const float a = mixOrig * gainOrig, b = (1.0f - mixOrig) * gainProc;
        L[i] = a * origRing[0][(size_t) rd] + b * L[i];
        R[i] = a * origRing[1][(size_t) rd] + b * R[i];
        if (++rd == ringSize) rd = 0;
    }
    origWrite = (origWrite + n) % ringSize;
}

void SuiteProcessor::handleAsyncUpdate()
{
    const int lat = wantedLatency.load();
    if (lat != reportedLatency.load()) { reportedLatency = lat; setLatencySamples (lat); }
}

juce::AudioProcessorEditor* SuiteProcessor::createEditor() { return new ScaledSuiteEditor (*this); }

void SuiteProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    const ScopedFpMask fpMask;
    juce::XmlElement xml ("SineFormaMastering");
    xml.setAttribute ("version", 1);
    xml.setAttribute ("order", order->getIndex());
    xml.setAttribute ("tab", editorTab);
    if (editorW > 0) { xml.setAttribute ("editorW", editorW); xml.setAttribute ("editorH", editorH); }
    for (int m = 0; m < kNumModules; ++m)
    {
        auto* e = xml.createNewChildElement ("Module");
        e->setAttribute ("id", kIds[m]);
        e->setAttribute ("bypass", bypass[(size_t) m]->get() ? 1 : 0);
        juce::MemoryBlock mb;
        mods[(size_t) m]->getStateInformation (mb);
        e->addTextElement (mb.toBase64Encoding());
    }
    copyXmlToBinary (xml, dest);
}

void SuiteProcessor::setStateInformation (const void* data, int size)
{
    const ScopedFpMask fpMask;
    auto xml = getXmlFromBinary (data, size);
    if (xml == nullptr || ! xml->hasTagName ("SineFormaMastering")) return;
    *order = juce::jlimit (0, 5, xml->getIntAttribute ("order", 0));
    editorTab = juce::jlimit (0, 2, xml->getIntAttribute ("tab", editorTab));
    editorW = xml->getIntAttribute ("editorW", editorW); editorH = xml->getIntAttribute ("editorH", editorH);
    for (auto* e : xml->getChildWithTagNameIterator ("Module"))
        for (int m = 0; m < kNumModules; ++m)
            if (e->getStringAttribute ("id") == kIds[m])
            {
                *bypass[(size_t) m] = e->getIntAttribute ("bypass", 0) != 0;
                juce::MemoryBlock mb;
                if (mb.fromBase64Encoding (e->getAllSubText().trim()) && mb.getSize() > 0)
                    mods[(size_t) m]->setStateInformation (mb.getData(), (int) mb.getSize());
            }
    updateHostDisplay (ChangeDetails().withParameterInfoChanged (true));
}

juce::Result SuiteProcessor::renderFile (SuiteProcessor& r, const juce::File& in, const juce::File& out, int bits,
                                         const std::function<bool (double)>& progress)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (in));
    if (reader == nullptr) return juce::Result::fail ("Format non reconnu : " + in.getFileName());
    const juce::int64 len = reader->lengthInSamples;
    const int srcCh = (int) reader->numChannels;
    if (len <= 0 || srcCh < 1) return juce::Result::fail ("Fichier vide : " + in.getFileName());

    const juce::File tmp = out.getSiblingFile (out.getFileNameWithoutExtension() + ".partiel.wav");
    tmp.deleteFile();
    std::unique_ptr<juce::OutputStream> os (tmp.createOutputStream());
    if (os == nullptr) return juce::Result::fail ("Impossible d'ecrire dans " + out.getParentDirectory().getFullPathName());
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (os.get(), reader->sampleRate, 2, bits == 24 ? 24 : 32, {}, 0));
    if (writer == nullptr) return juce::Result::fail ("Ecriture WAV impossible");
    os.release();

    const int block = juce::jmax (1, r.maxBlock);
    juce::AudioBuffer<float> buf (2, block), src (juce::jmax (2, srcCh), block);
    juce::MidiBuffer mb;
    juce::Random rng (0x5F0A);
    const float lsb = 1.0f / 8388608.0f;
    juce::int64 readPos = 0, written = 0, toSkip = -1;
    while (written < len)
    {
        if (progress && ! progress ((double) written / (double) len)) { writer.reset(); tmp.deleteFile(); return juce::Result::fail ("annule"); }
        buf.clear();
        const int nIn = (int) juce::jmin ((juce::int64) block, len - readPos);
        if (nIn > 0)
        {
            reader->read (&src, 0, nIn, readPos, true, true);
            buf.copyFrom (0, 0, src, 0, 0, nIn);
            buf.copyFrom (1, 0, src, srcCh > 1 ? 1 : 0, 0, nIn);
            readPos += nIn;
        }
        r.processBlock (buf, mb);
        if (toSkip < 0) { int lat = 0; for (auto& m : r.mods) lat += m->getLatencySamples(); toSkip = lat; }   // after the first block: the design is done
        int start = 0;
        if (toSkip > 0) { start = (int) juce::jmin ((juce::int64) block, toSkip); toSkip -= start; }
        const int n = (int) juce::jmin ((juce::int64) (block - start), len - written);
        if (n <= 0) continue;
        if (bits == 24)
            for (int c = 0; c < 2; ++c)
            {
                float* x = buf.getWritePointer (c, start);
                for (int i = 0; i < n; ++i) x[i] = juce::jlimit (-1.0f, 1.0f - lsb, x[i] + (rng.nextFloat() - rng.nextFloat()) * lsb);
            }
        const float* ptr[2] = { buf.getReadPointer (0, start), buf.getReadPointer (1, start) };
        if (! writer->writeFromFloatArrays (ptr, 2, n)) { writer.reset(); tmp.deleteFile(); return juce::Result::fail ("Erreur d'ecriture (disque plein ?)"); }
        written += n;
    }
    writer.reset();
    if (out.exists() && ! out.deleteFile()) return juce::Result::fail ("Impossible de remplacer " + out.getFileName());
    if (! tmp.moveFileTo (out)) return juce::Result::fail ("Impossible de renommer le fichier exporte");
    if (progress) progress (1.0);
    return juce::Result::ok();
}

#ifndef SINEFORMA_NO_ENTRY
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SuiteProcessor(); }
#endif
