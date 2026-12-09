#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

// A host-visible parameter of the suite that stands for one parameter of a module (Dune, Delta Comp, Paysage).
// The module keeps its own parameter and its own APVTS untouched: the host writes through this proxy exactly the way
// a JUCE plugin wrapper writes to a plugin's own parameter (setValue, then the listeners), and every change made in the
// module's editor is passed back to the host (value and gestures).
class ForwardParam : public juce::RangedAudioParameter,
                     private juce::AudioProcessorParameter::Listener
{
public:
    ForwardParam (juce::RangedAudioParameter& target, const juce::String& idPrefix, const juce::String& namePrefix)
        : juce::RangedAudioParameter (juce::ParameterID { idPrefix + target.paramID, target.getVersionHint() > 0 ? target.getVersionHint() : 1 },
                                      namePrefix + target.getName (128),
                                      juce::AudioProcessorParameterWithIDAttributes().withLabel (target.getLabel())),
          inner (target)
    {
        inner.addListener (this);
    }

    ~ForwardParam() override { detach(); }

    // The suite's parameter tree (owned by the AudioProcessor base class) is destroyed AFTER the modules (members of
    // the suite), so the suite calls this from its own destructor, while the modules' parameters still exist.
    // Without it the proxy would unregister from a deleted parameter: a crash when the host unloads the plugin
    // (seen on Windows with the VST3).
    void detach()
    {
        if (attached) { inner.removeListener (this); attached = false; }
    }

    juce::RangedAudioParameter& target() { return inner; }

    float getValue() const override                 { return inner.getValue(); }
    void setValue (float v) override
    {
        const juce::ScopedValueSetter<bool> guard (fromHost, true);
        inner.setValue (v);
        inner.sendValueChangedMessageToListeners (v);   // the module's own listeners (APVTS, redesign triggers)
    }
    float getDefaultValue() const override          { return inner.getDefaultValue(); }
    int getNumSteps() const override                { return inner.getNumSteps(); }
    bool isDiscrete() const override                { return inner.isDiscrete(); }
    bool isBoolean() const override                 { return inner.isBoolean(); }
    bool isOrientationInverted() const override     { return inner.isOrientationInverted(); }
    bool isAutomatable() const override             { return inner.isAutomatable(); }
    bool isMetaParameter() const override           { return false; }
    Category getCategory() const override           { return inner.getCategory(); }
    juce::String getText (float v, int len) const override        { return inner.getText (v, len); }
    float getValueForText (const juce::String& t) const override  { return inner.getValueForText (t); }
    juce::StringArray getAllValueStrings() const override         { return inner.getAllValueStrings(); }
    const juce::NormalisableRange<float>& getNormalisableRange() const override { return inner.getNormalisableRange(); }

private:
    void parameterValueChanged (int, float v) override
    {
        if (! fromHost) sendValueChangedMessageToListeners (v);   // changed in the module's editor: tell the host
    }
    void parameterGestureChanged (int, bool starting) override
    {
        if (starting) beginChangeGesture(); else endChangeGesture();
    }

    juce::RangedAudioParameter& inner;
    bool attached = true;
    static inline thread_local bool fromHost = false;   // per thread: the host and the editor may write at the same time
};
