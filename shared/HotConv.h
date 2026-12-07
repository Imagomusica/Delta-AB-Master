#pragma once
#include <juce_dsp/juce_dsp.h>
#include "DConv.h"
#include <atomic>
#include <mutex>

// Click-free convolution whose impulse response can be replaced while audio runs.
// juce::dsp::Convolution swaps its engine with an empty history, so a long (linear-phase) IR
// drops out for its whole length on every change. Here the new IR is loaded into a second
// convolver that is fed the same input until it holds a full IR length of history, and only
// then is it cross-faded in.
class HotConv
{
public:
    using Stereo = juce::dsp::Convolution::Stereo;
    using Trim = juce::dsp::Convolution::Trim;
    using Normalise = juce::dsp::Convolution::Normalise;

    void prepare (const juce::dsp::ProcessSpec& s)
    {
        for (auto& c : cv) { c.prepare ((int) s.maximumBlockSize); c.reset(); }
        tmp.setSize (1, (int) s.maximumBlockSize, false, false, true);
        std::lock_guard<std::mutex> g (mtx);
        sr = s.sampleRate;
        maxBlk = (int) s.maximumBlockSize;
        hist.assign ((size_t) kHist, 0.0f); histPos = 0; histFilled = 0;
        hasIR = false; pending = false; fadeLeft = 0; warm = 0; active = 0;
    }

    void reset()
    {
        for (auto& c : cv) c.reset();
        fadeLeft = 0; warm = 0;
    }

    void loadImpulseResponse (const std::vector<double>& b)
    {
        const int len = (int) b.size();
        for (int i = 0; i < 100 && fadeLeft.load() > 0; ++i) juce::Thread::sleep (2);   // let a running fade finish
        std::lock_guard<std::mutex> g (mtx);
        const int dst = (! hasIR || fadeLeft.load() > 0 || (juce::Time::getMillisecondCounter() - lastProc.load()) > 250u) ? active.load() : 1 - active.load();
        expected[(size_t) dst] = len;
        const bool idle = ! hasIR || fadeLeft.load() > 0 || (juce::Time::getMillisecondCounter() - lastProc.load()) > 250u;
        if (idle)                                       // nothing is playing: replace directly
        {
            cv[(size_t) active.load()].load (b.data(), len);
            hasIR = true; pending = false;
            return;
        }
        cv[(size_t) (1 - active.load())].load (b.data(), len);
        warm = 0;
        target = len + (int) (0.5 * sr);                // full IR of history + time for the engine to be built
        pending = true;
    }

    void process (const juce::dsp::ProcessContextReplacing<float>& ctx)
    {
        auto out = ctx.getOutputBlock();
        const int n = (int) out.getNumSamples();
        lastProc = juce::Time::getMillisecondCounter();
        {   // input history, used to prime a new engine at once in offline rendering
            const float* in = out.getChannelPointer (0);
            for (int i = 0; i < n; ++i) { hist[histPos] = in[i]; histPos = (histPos + 1) % (size_t) kHist; }
            histFilled = std::min (histFilled + (size_t) n, (size_t) kHist);
        }

        if (pending.load() && fadeLeft.load() == 0 && warm.load() >= target.load() && mtx.try_lock())
        {
            if (pending.load() && warm.load() >= target.load())
            {
                active = 1 - active.load();
                pending = false;
                fadeLen = std::max (1024, (int) (0.03 * sr));
                fadeLeft = fadeLen;
            }
            mtx.unlock();
        }

        const int a = active.load();
        const bool other = pending.load() || fadeLeft.load() > 0;
        if (other)
        {
            std::copy (out.getChannelPointer (0), out.getChannelPointer (0) + n, tmp.getWritePointer (0));
            cv[(size_t) (1 - a)].process (tmp.getWritePointer (0), n);
        }
        cv[(size_t) a].process (out.getChannelPointer (0), n);

        int fl = fadeLeft.load();
        if (fl > 0)
        {
            float* o = out.getChannelPointer (0);
            const float* t = tmp.getReadPointer (0);
            for (int i = 0; i < n && fl > 0; ++i, --fl)
            {
                const float w = 1.0f - (float) fl / (float) fadeLen;
                o[i] = o[i] * w + t[i] * (1.0f - w);
            }
            fadeLeft = fl;
        }
        else if (pending.load())
            warm += n;
    }

    // Offline rendering (host not in real time): make the latest impulse response active before this block,
    // so an export never runs on a stale filter. Waits for the convolution engine to be built, primes it with
    // the input history (so it starts with a full IR of past signal, as if it had been running), then swaps
    // without a cross-fade. Call from the audio thread only when the host is rendering offline.
    void settleOffline()
    {
        std::lock_guard<std::mutex> g (mtx);
        auto ready = [&] (int i) { return ! cv[(size_t) i].hasPendingIR() && cv[(size_t) i].irSize() == expected[(size_t) i]; };
        auto settle = [&] (int i)
        {
            float z = 0.0f; float* zp = &z;
            for (int t = 0; t < 10000 && ! ready (i); ++t)            // the engine is built on JUCE's background thread
            {
                cv[(size_t) i].process (zp, 1);           // lets the convolver install it
                juce::Thread::sleep (1);
            }
            cv[(size_t) i].reset();
            // feed the stored past input (at least 0.2 s, so the convolver's own engine cross-fade is over)
            const size_t need = (size_t) std::max (expected[(size_t) i], (int) (0.2 * sr));
            const size_t len = std::min (need, (size_t) kHist);
            size_t pos = (histPos + (size_t) kHist - len) % (size_t) kHist;
            const size_t zeros = len > histFilled ? len - histFilled : 0;
            size_t done = 0;
            while (done < len)
            {
                const int m = (int) std::min ((size_t) maxBlk, len - done);
                float* tp = tmp.getWritePointer (0);
                for (int k = 0; k < m; ++k)
                {
                    const size_t idx = done + (size_t) k;
                    tp[k] = idx < zeros ? 0.0f : hist[(pos + idx) % (size_t) kHist];
                }
                cv[(size_t) i].process (tp, m);
                done += (size_t) m;
            }
        };
        if (pending.load())
        {
            const int i = 1 - active.load();
            settle (i);
            active = i; pending = false; fadeLeft = 0; warm = 0;
        }
        else if (hasIR && ! ready (active.load()))
            settle (active.load());
    }

private:
    static constexpr int kHist = (1 << 21) + 65536;
    std::vector<float> hist;
    size_t histPos = 0, histFilled = 0;
    int expected[2] { 0, 0 };
    int maxBlk = 512;
    DConv cv[2];                                   // double-precision engine (IR and arithmetic in double)
    juce::AudioBuffer<float> tmp;
    std::mutex mtx;
    std::atomic<int> active { 0 }, fadeLeft { 0 }, warm { 0 }, target { 0 };
    std::atomic<bool> pending { false };
    std::atomic<juce::uint32> lastProc { 0 };
    int fadeLen = 1024;
    double sr = 44100.0;
    bool hasIR = false;
};
