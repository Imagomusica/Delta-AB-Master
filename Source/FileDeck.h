#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <atomic>
#include <functional>

// Standalone app only: a sound file or a link (YouTube via yt-dlp when present, or any stream ffmpeg can open) replaces
// the audio input, so it is heard through the suite as it would be in a DAW. A link is played while it arrives and
// decoded at the same time into a cache file; once complete, playback moves to that file (seek, export).
class FilePlayer : private juce::Thread
{
public:
    FilePlayer();
    ~FilePlayer() override;

    bool load (const juce::File&, juce::String& error);    // message thread
    void loadUrl (const juce::String& url);                 // message thread; progress through onStatus
    void prepare (double sampleRate, int blockSize);        // from prepareToPlay
    void release();
    bool fill (juce::AudioBuffer<float>&);                  // audio thread: true when a source is loaded (buffer replaced)

    bool isLoaded() const { return loaded.load(); }
    bool isStreaming() const { return streaming.load(); }
    void setPlaying (bool);
    bool isPlaying() const;
    double position() const;
    void setPosition (double s);
    double length() const;                                  // 0 while a link is arriving
    juce::File file() const { return current; }
    juce::String title() const { return name; }
    juce::String status() const { const juce::ScopedLock l (statusLock); return statusText; }
    double fileRate() const { return rate; }
    int fileBits() const { return bits; }
    double bufferedSeconds() const;

    static juce::File toolsDir();
    static juce::File ytdlp();   // the onedir build starts in 0.2 s, the one-file build in 6 s
    static bool looksLikeUrl (const juce::String&);
    static juce::String urlFromWebloc (const juce::File&);

    std::function<void()> onChange;                         // called on the message thread when the source changes
    juce::AudioFormatManager formats;

private:
    void run() override;                                    // stream reader
    void setStatus (const juce::String&);
    void stopStream();

    juce::TimeSliceThread thread { "SineForma lecture" };
    std::unique_ptr<juce::AudioFormatReaderSource> source;
    juce::AudioTransportSource transport;
    std::atomic<bool> loaded { false }, streaming { false }, streamPlaying { false };
    juce::File current;
    juce::String name;
    double rate = 0.0;
    std::atomic<double> fs { 48000.0 };
    int bits = 0, block = 512;
    bool prepared = false;

    // stream
    juce::String pendingUrl;
    juce::File cacheFile;
    double streamRate = 48000.0;
    juce::AbstractFifo fifo { 1 << 21 };
    std::vector<float> fifoL, fifoR;
    std::atomic<juce::int64> framesPlayed { 0 };
    std::unique_ptr<juce::ChildProcess> proc;
    juce::CriticalSection procLock, statusLock;
    juce::String statusText;
};
