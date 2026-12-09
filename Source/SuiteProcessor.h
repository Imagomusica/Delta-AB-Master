#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include <vector>
#include <functional>
#include "FileDeck.h"
#if JUCE_WINDOWS
 #include <float.h>
#endif
// Some hosts (seen with Pyramix) run plugins with floating-point exceptions unmasked: mask them while the suite's
// code runs, restore the host's setting after. No effect on macOS / Linux.
struct ScopedFpMask
{
   #if JUCE_WINDOWS
    unsigned int old = 0;
    ScopedFpMask()  { _controlfp_s (&old, 0, 0); unsigned int t; _controlfp_s (&t, _MCW_EM, _MCW_EM); }
    ~ScopedFpMask() { unsigned int t; _controlfp_s (&t, old, _MCW_EM); }
   #endif
};

// SineForma Mastering: Dune -> Megalith (ex Delta Comp) -> Paysage in one plugin.
// Each module is its own, unmodified AudioProcessor, run in place one after the other. The suite adds:
//  - the order of the chain (6 orders, changed at a block boundary under a short fade),
//  - a bypass per module that keeps the module's latency (dry signal delayed by the module's own latency, crossfaded),
//  - the sum of the latencies reported to the host,
//  - every module parameter exposed to the host under a prefix (du_, dc_, pa_), see ForwardParam.h.
class SuiteProcessor : public juce::AudioProcessor, private juce::AsyncUpdater
{
public:
    enum Module { Dune = 0, DeltaComp = 1, Paysage = 2, kNumModules = 3 };
    static const char* moduleName (int m);
    static const char* moduleShort (int m);
    static std::array<int, 3> orderFor (int index);   // the 6 permutations, index 0 = Dune, Delta Comp, Paysage
    static juce::StringArray orderNames();

    SuiteProcessor();
    ~SuiteProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void setNonRealtime (bool) noexcept override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "SineForma Mastering"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override;
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessor& module (int m) { return *mods[(size_t) m]; }
    juce::AudioParameterBool& bypassParam (int m) { return *bypass[(size_t) m]; }
    juce::AudioParameterChoice& orderParam() { return *order; }
    std::array<int, 3> currentOrder() const { return orderFor (order->getIndex()); }
    int moduleLatency (int m) const { return mods[(size_t) m]->getLatencySamples(); }
    int totalLatency() const { return reportedLatency.load(); }

    // standalone app: a dropped file replaces the input (see FileDeck.h)
    FilePlayer player;
    int editorW = 0, editorH = 0, editorTab = 0;

    // A/B in the app: A = the original (input delayed by the latency, so the switch keeps its place), B = processed,
    // both at the same loudness (K-weighted, ITU-R BS.1770) when levelMatch is on. Off in the plugin (abEnabled false).
    std::atomic<bool> abEnabled { false }, levelMatch { true };
    std::atomic<int> monitor { 1 };                       // 0 = original, 1 = processed
    std::atomic<float> loudOrig { -120.0f }, loudProc { -120.0f };
    std::atomic<bool> loudReset { false };
    void resetLoudness() { loudReset = true; }   // last window size (kept while the plugin lives)

    // offline export of a sound file through a suite that is already prepared (setNonRealtime (true), prepareToPlay at
    // the file's rate): output aligned on the input (latency removed), same length, 24 bits (TPDF dither) or 32 bits float
    static juce::Result renderFile (SuiteProcessor& prepared, const juce::File& in, const juce::File& out, int bits,
                                    const std::function<bool (double)>& progress);

    // meters for the shell (peak dBFS, decayed by the editor)
    std::atomic<float> inPeak[2] { { 0.0f }, { 0.0f } }, outPeak[2] { { 0.0f }, { 0.0f } };

private:
    void handleAsyncUpdate() override;
    void allocateDelays();
    void abOutput (juce::AudioBuffer<float>&, int n);

    std::array<std::unique_ptr<juce::AudioProcessor>, kNumModules> mods;
    std::array<juce::AudioParameterBool*, kNumModules> bypass {};
    juce::AudioParameterChoice* order = nullptr;

    // bypass: dry ring per module (2 channels), delayed by the module's latency
    struct Dry
    {
        std::array<std::vector<float>, 2> ring;
        int write = 0;
        float mix = 0.0f;   // 0 = module heard, 1 = bypassed
    };
    std::array<Dry, kNumModules> dry;
    int ringSize = 0;
    juce::AudioBuffer<float> dryIn;

    struct KW
    {
        double b[2][3] {}, a[2][3] {}, z[2][2][2] {};   // [stage][coef], z[ch][stage][2]
        void design (double fs);
        double process (int ch, double x);
    };
    KW kwOrig, kwProc;
    double msOrig = 0.0, msProc = 0.0, msCount = 0.0;
    float mixOrig = 0.0f, gainOrig = 1.0f, gainProc = 1.0f;
    std::array<std::vector<float>, 2> origRing;
    int origWrite = 0;

    int curOrder = 0;
    float fadeGain = 1.0f, fadeStep = 0.0f;
    double fs = 48000.0;
    int maxBlock = 512;
    std::atomic<int> reportedLatency { 0 }, wantedLatency { 0 };
    juce::MidiBuffer noMidi;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SuiteProcessor)
};
