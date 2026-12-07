#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <atomic>

// Standalone app only: a sound file dropped on the window replaces the audio input, so it is heard through the suite
// as it would be in a DAW. FileRender (FileDeck.cpp) exports the processed file offline.
class FilePlayer
{
public:
    FilePlayer();
    ~FilePlayer();

    bool load (const juce::File&, juce::String& error);   // message thread
    void prepare (double sampleRate, int blockSize);       // from prepareToPlay
    void release();
    bool fill (juce::AudioBuffer<float>&);                 // audio thread: true when a file is loaded (buffer replaced)

    bool isLoaded() const { return loaded.load(); }
    void setPlaying (bool);
    bool isPlaying() const { return transport.isPlaying(); }
    double position() const { return transport.getCurrentPosition(); }
    void setPosition (double s) { transport.setPosition (s); }
    double length() const { return transport.getLengthInSeconds(); }
    juce::File file() const { return current; }
    double fileRate() const { return rate; }
    int fileChannels() const { return channels; }
    int fileBits() const { return bits; }

    juce::AudioFormatManager formats;

private:
    juce::TimeSliceThread thread { "SineForma lecture" };
    std::unique_ptr<juce::AudioFormatReaderSource> source;
    juce::AudioTransportSource transport;
    std::atomic<bool> loaded { false };
    juce::File current;
    double rate = 0.0, fs = 48000.0;
    int channels = 0, bits = 0, block = 512;
    bool prepared = false;
};
