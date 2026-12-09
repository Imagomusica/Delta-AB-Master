#include "FileDeck.h"

FilePlayer::FilePlayer() : juce::Thread ("SineForma flux")
{
    formats.registerBasicFormats();
    fifoL.resize ((size_t) fifo.getTotalSize()); fifoR.resize ((size_t) fifo.getTotalSize());
}

FilePlayer::~FilePlayer()
{
    stopStream();
    transport.setSource (nullptr);
    source.reset();
    thread.stopThread (2000);
}

juce::File FilePlayer::toolsDir() { return juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("dc-tools/bin"); }

juce::File FilePlayer::ytdlp()
{
    const auto fast = toolsDir().getParentDirectory().getChildFile ("yt-dlp-app/yt-dlp_macos");
    return fast.existsAsFile() ? fast : toolsDir().getChildFile ("yt-dlp");
}

bool FilePlayer::looksLikeUrl (const juce::String& s)
{
    const auto t = s.trim();
    return ! t.containsChar ('\n') && (t.startsWithIgnoreCase ("http://") || t.startsWithIgnoreCase ("https://") || t.startsWithIgnoreCase ("rtmp://")
                                       || t.startsWithIgnoreCase ("www.youtube.") || t.startsWithIgnoreCase ("youtu.be/"));
}

juce::String FilePlayer::urlFromWebloc (const juce::File& f)
{
    if (auto xml = juce::XmlDocument::parse (f))
        for (auto* e : xml->getChildIterator())          // plist > dict > key URL, string
            for (auto* k : e->getChildIterator())
                if (k->getAllSubText() == "URL" && k->getNextElement() != nullptr) return k->getNextElement()->getAllSubText().trim();
    return {};
}

void FilePlayer::setStatus (const juce::String& s)
{
    { const juce::ScopedLock l (statusLock); statusText = s; }
    juce::MessageManager::callAsync ([this] { if (onChange) onChange(); });
}

void FilePlayer::stopStream()
{
    signalThreadShouldExit();
    { const juce::ScopedLock l (procLock); if (proc != nullptr) proc->kill(); }
    stopThread (4000);
    streaming = false; streamPlaying = false;
}

bool FilePlayer::load (const juce::File& f, juce::String& error)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
    if (reader == nullptr) { error = "Format non reconnu : " + f.getFileName(); return false; }
    if (reader->lengthInSamples <= 0) { error = "Fichier vide : " + f.getFileName(); return false; }
    if (isThreadRunning() && f != cacheFile) stopStream();
    if (! thread.isThreadRunning()) thread.startThread();

    rate = reader->sampleRate; bits = (int) reader->bitsPerSample;
    auto src = std::make_unique<juce::AudioFormatReaderSource> (reader.release(), true);
    transport.stop();
    transport.setSource (nullptr);
    source = std::move (src);
    transport.setSource (source.get(), 1 << 16, &thread, rate, 2);   // resampled to the device rate if needed
    if (prepared) transport.prepareToPlay (block, fs.load());
    transport.setPosition (0.0);
    current = f;
    if (f != cacheFile) { name = f.getFileName(); setStatus ({}); }
    loaded = true;
    streaming = false;
    return true;
}

void FilePlayer::loadUrl (const juce::String& url)
{
    stopStream();
    transport.stop();
    pendingUrl = url.trim();
    if (! pendingUrl.startsWithIgnoreCase ("http") && ! pendingUrl.startsWithIgnoreCase ("rtmp")) pendingUrl = "https://" + pendingUrl;
    name = pendingUrl;
    streamRate = fs.load();
    fifo.reset(); framesPlayed = 0;
    auto dir = juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Library/Caches/SineForma Mastering/liens");
    dir.createDirectory();
    for (const auto& old : dir.findChildFiles (juce::File::findFiles, false, "*.wav"))   // keep two days of cache
        if (old.getLastModificationTime() < juce::Time::getCurrentTime() - juce::RelativeTime::days (2)) old.deleteFile();
    cacheFile = dir.getChildFile (juce::String::toHexString (pendingUrl.hashCode64()) + ".wav");
    rate = streamRate; bits = 32;
    streaming = true; loaded = true; streamPlaying = true;
    setStatus ("connexion...");
    startThread();
}

void FilePlayer::run()
{
    const auto bin = toolsDir();
    juce::String url = pendingUrl;

    // YouTube and the other sites: yt-dlp gives the title and the audio stream address
    const auto ytdlp = FilePlayer::ytdlp();
    const bool isSite = ! (url.containsIgnoreCase (".mp3") || url.containsIgnoreCase (".m3u8") || url.containsIgnoreCase (".aac")
                           || url.containsIgnoreCase (".wav") || url.containsIgnoreCase (".flac") || url.containsIgnoreCase (".ogg"));
    if (isSite && ytdlp.existsAsFile())
    {
        setStatus ("recherche du flux audio...");
        juce::ChildProcess p;
        if (p.start (juce::StringArray { ytdlp.getFullPathName(), "--no-playlist", "--no-warnings", "-f", "bestaudio/best",
                                         "--print", "title", "--print", "urls", url }, juce::ChildProcess::wantStdOut))
        {
            auto out = p.readAllProcessOutput();
            auto lines = juce::StringArray::fromLines (out.trim());
            lines.removeEmptyStrings();
            if (lines.size() >= 2 && looksLikeUrl (lines[lines.size() - 1]))
            {
                name = lines[0];
                url = lines[lines.size() - 1];
            }
        }
        if (threadShouldExit()) return;
    }
    else if (isSite && (url.containsIgnoreCase ("youtube.") || url.containsIgnoreCase ("youtu.be")))
    {
        setStatus ("YouTube : yt-dlp manque dans ~/dc-tools/bin");
        streaming = false; loaded = false;
        return;
    }

    const auto ffmpeg = bin.getChildFile ("ffmpeg");
    const auto part = cacheFile.withFileExtension ("partiel.wav");
    const juce::String ar (juce::roundToInt (streamRate));
    juce::StringArray args { ffmpeg.getFullPathName(), "-nostdin", "-hide_banner", "-loglevel", "error" };
    if (url.startsWithIgnoreCase ("http")) args.addArray (juce::StringArray { "-reconnect", "1", "-reconnect_streamed", "1", "-reconnect_delay_max", "5" });
    if (url.startsWithIgnoreCase ("https") && juce::File ("/etc/ssl/cert.pem").existsAsFile()) args.addArray (juce::StringArray { "-ca_file", "/etc/ssl/cert.pem" });   // this ffmpeg has no CA list of its own
    args.addArray (juce::StringArray { "-i", url, "-vn", "-ac", "2", "-ar", ar, "-f", "f32le", "pipe:1",
                                       "-vn", "-ac", "2", "-ar", ar, "-c:a", "pcm_f32le", "-y", part.getFullPathName() });
    {
        const juce::ScopedLock l (procLock);
        proc = std::make_unique<juce::ChildProcess>();
        if (! proc->start (args, juce::ChildProcess::wantStdOut)) { proc.reset(); setStatus ("ffmpeg introuvable dans ~/dc-tools/bin"); streaming = false; loaded = false; return; }
    }
    setStatus ("lecture du lien");

    std::vector<char> bytes (1 << 15);
    int carry = 0;
    juce::int64 got = 0;
    bool announced = false;
    for (;;)
    {
        if (threadShouldExit()) break;
        const int n = proc->readProcessOutput (bytes.data() + carry, (int) bytes.size() - carry);
        if (n <= 0) break;
        const int total = carry + n, frames = total / 8;
        const float* f = reinterpret_cast<const float*> (bytes.data());
        int done = 0;
        while (done < frames && ! threadShouldExit())
        {
            int s1, n1, s2, n2;
            fifo.prepareToWrite (frames - done, s1, n1, s2, n2);
            for (int i = 0; i < n1; ++i) { fifoL[(size_t) (s1 + i)] = f[2 * (done + i)]; fifoR[(size_t) (s1 + i)] = f[2 * (done + i) + 1]; }
            for (int i = 0; i < n2; ++i) { fifoL[(size_t) (s2 + i)] = f[2 * (done + n1 + i)]; fifoR[(size_t) (s2 + i)] = f[2 * (done + n1 + i) + 1]; }
            fifo.finishedWrite (n1 + n2);
            done += n1 + n2;
            if (n1 + n2 == 0) wait (5);     // buffer full: playback catches up
        }
        got += frames;
        carry = total - frames * 8;
        if (carry > 0) std::memmove (bytes.data(), bytes.data() + frames * 8, (size_t) carry);
        if (! announced && got > 0) { announced = true; setStatus ({}); }
    }
    bool ok = false;
    {
        const juce::ScopedLock l (procLock);
        if (proc != nullptr) { proc->waitForProcessToFinish (3000); ok = ! threadShouldExit() && proc->getExitCode() == 0 && got > 0; proc.reset(); }
    }
    if (! ok) { if (got == 0 && ! threadShouldExit()) { setStatus ("lien illisible"); streaming = false; loaded = false; } return; }

    // complete: move playback to the cache file, at the same place
    cacheFile.deleteFile();
    part.moveFileTo (cacheFile);
    juce::MessageManager::callAsync ([this]
    {
        if (! streaming.load()) return;
        const bool wasPlaying = streamPlaying.load();
        const double pos = (double) framesPlayed.load() / streamRate;
        juce::String err;
        const auto keepName = name;
        if (load (cacheFile, err))
        {
            name = keepName;
            transport.setPosition (pos);
            if (wasPlaying) transport.start();
        }
        if (onChange) onChange();
    });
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

bool FilePlayer::isPlaying() const { return streaming.load() ? streamPlaying.load() : transport.isPlaying(); }

void FilePlayer::setPlaying (bool p)
{
    if (! loaded) return;
    if (streaming) { streamPlaying = p; return; }
    if (p)
    {
        if (transport.hasStreamFinished() || transport.getCurrentPosition() >= transport.getLengthInSeconds() - 0.01) transport.setPosition (0.0);
        transport.start();
    }
    else transport.stop();
}

double FilePlayer::position() const { return streaming.load() ? (double) framesPlayed.load() / streamRate : transport.getCurrentPosition(); }
void FilePlayer::setPosition (double s) { if (! streaming.load()) transport.setPosition (s); }
double FilePlayer::length() const { return streaming.load() ? 0.0 : transport.getLengthInSeconds(); }
double FilePlayer::bufferedSeconds() const { return streaming.load() ? fifo.getNumReady() / streamRate : 0.0; }

bool FilePlayer::fill (juce::AudioBuffer<float>& buffer)
{
    if (! loaded.load()) return false;
    const int n = buffer.getNumSamples();
    if (streaming.load())
    {
        buffer.clear();
        if (! streamPlaying.load()) return true;
        int s1, n1, s2, n2;
        fifo.prepareToRead (n, s1, n1, s2, n2);
        float* L = buffer.getWritePointer (0);
        float* R = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
        for (int i = 0; i < n1; ++i) { L[i] = fifoL[(size_t) (s1 + i)]; if (R) R[i] = fifoR[(size_t) (s1 + i)]; }
        for (int i = 0; i < n2; ++i) { L[n1 + i] = fifoL[(size_t) (s2 + i)]; if (R) R[n1 + i] = fifoR[(size_t) (s2 + i)]; }
        fifo.finishedRead (n1 + n2);
        framesPlayed += n1 + n2;
        return true;
    }
    juce::AudioSourceChannelInfo info (&buffer, 0, n);
    transport.getNextAudioBlock (info);
    return true;
}
