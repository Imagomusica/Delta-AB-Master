#include "FileDeck.h"

FilePlayer::FilePlayer()
{
    formats.registerBasicFormats();
}

FilePlayer::~FilePlayer()
{
    transport.setSource (nullptr);
    source.reset();
    thread.stopThread (2000);
}

bool FilePlayer::load (const juce::File& f, juce::String& error)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
    if (reader == nullptr) { error = "Format non reconnu : " + f.getFileName(); return false; }
    if (reader->lengthInSamples <= 0) { error = "Fichier vide : " + f.getFileName(); return false; }
    if (! thread.isThreadRunning()) thread.startThread();

    rate = reader->sampleRate; channels = (int) reader->numChannels; bits = (int) reader->bitsPerSample;
    auto src = std::make_unique<juce::AudioFormatReaderSource> (reader.release(), true);
    transport.stop();
    transport.setSource (nullptr);
    source = std::move (src);
    transport.setSource (source.get(), 1 << 16, &thread, rate, 2);   // resampled to the device rate if needed
    if (prepared) transport.prepareToPlay (block, fs);
    transport.setPosition (0.0);
    current = f;
    loaded = true;
    return true;
}

void FilePlayer::prepare (double sampleRate, int blockSize)
{
    fs = sampleRate; block = blockSize;
    transport.prepareToPlay (blockSize, sampleRate);
    prepared = true;
}

void FilePlayer::release()
{
    transport.releaseResources();
    prepared = false;
}

void FilePlayer::setPlaying (bool p)
{
    if (! loaded) return;
    if (p)
    {
        if (transport.hasStreamFinished() || transport.getCurrentPosition() >= transport.getLengthInSeconds() - 0.01) transport.setPosition (0.0);
        transport.start();
    }
    else transport.stop();
}

bool FilePlayer::fill (juce::AudioBuffer<float>& buffer)
{
    if (! loaded.load()) return false;
    juce::AudioSourceChannelInfo info (&buffer, 0, buffer.getNumSamples());
    transport.getNextAudioBlock (info);
    return true;
}
