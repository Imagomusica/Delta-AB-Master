#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include "PaysageDesign.h"
#include "HotConv.h"
#include "Dynamics.h"

class PaysageProcessor : public juce::AudioProcessor,
                         private juce::AudioProcessorValueTreeState::Listener,
                         private juce::AsyncUpdater
{
public:
    PaysageProcessor();
    ~PaysageProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Paysage"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    pays::Params readParams() const;
    double sampleRateNow() const { return fsNow.load(); }
    static juce::String bid (int band, const char* name) { return "b" + juce::String (band + 1) + "_" + name; }

    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout layout();
    void parameterChanged (const juce::String& id, float) override;
    void handleAsyncUpdate() override;
    void runDesign();
    void updateDynamics();
    int totalLatency() const;
    float get (const char* id) const { return apvts.getRawParameterValue (id)->load(); }

    struct DesignThread : juce::Thread
    {
        explicit DesignThread (PaysageProcessor& p) : juce::Thread ("Paysage design"), owner (p) {}
        void run() override
        {
            while (! threadShouldExit())
            {
                wait (-1);
                if (threadShouldExit()) break;
                while (dirty.exchange (false)) owner.runDesign();
            }
        }
        void trigger() { dirty = true; notify(); }
        PaysageProcessor& owner;
        std::atomic<bool> dirty { false };
    } designThread { *this };

    std::mutex designMtx;
    std::atomic<double> fsNow { 48000.0 };
    std::atomic<int> designLatency { 0 };
    int maxBlock = 512;
    HotConv convM, convS;
    juce::AudioBuffer<float> bufM, bufS;
    std::vector<double> dL, dR, hL, hR, dlyL, dlyR;
    int dlyPos = 0;
    TransientShaper shaper;
    Harmonics harm;
    std::atomic<bool> dynDirty { true };
    bool trActive = false, harmActive = false;
    juce::LinearSmoothedValue<double> outGain;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PaysageProcessor)
};
