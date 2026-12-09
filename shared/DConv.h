#pragma once
// Double-precision uniform-partitioned FFT convolution (mono), zero latency.
// Same idea as juce::dsp::ConvolutionEngine (each call outputs at once: FFT of the partly filled block, times the
// first partition, plus the contribution of the past blocks computed once per block), but every operation and the
// impulse response itself are in double precision. Float32 is only the audio in/out.
#if defined(__APPLE__)
 #include <Accelerate/Accelerate.h>
#else
 #include "VdspShim.h"   // Windows / Linux: same calls, portable double-precision FFT
#endif
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

class DConv
{
public:
    ~DConv() { if (setup) vDSP_destroy_fftsetupD (setup); }

    void prepare (int maxBlock) { maxBlk = std::max (1, maxBlock); }

    // Builds the partitioned spectra (call from a background thread); installed by the audio thread at its next call.
    void load (const double* h, int len)
    {
        auto e = std::make_unique<Engine>();
        e->len = len;
        int B = 1;
        const int want = std::max ({ 512, nextPow2 (maxBlk), std::min (8192, nextPow2 (std::max (1, len / 128))) });
        while (B < want) B <<= 1;
        e->B = B;
        e->log2N = 0; while ((1 << e->log2N) < 2 * B) ++e->log2N;
        e->P = std::max (1, (len + B - 1) / B);
        const int H = B;                                  // packed half-spectrum length (N/2)
        e->hre.assign ((size_t) e->P * H, 0.0); e->him.assign ((size_t) e->P * H, 0.0);
        e->fdlre.assign ((size_t) e->P * H, 0.0); e->fdlim.assign ((size_t) e->P * H, 0.0);
        e->accre.assign ((size_t) H, 0.0); e->accim.assign ((size_t) H, 0.0);
        e->xre.assign ((size_t) H, 0.0); e->xim.assign ((size_t) H, 0.0);
        e->frame.assign ((size_t) 2 * B, 0.0); e->out.assign ((size_t) 2 * B, 0.0);
        e->setup = vDSP_create_fftsetupD ((vDSP_Length) e->log2N, kFFTRadix2);
        const double scale = 1.0 / (4.0 * (double) (2 * B));   // zrip forward x2 per spectrum, inverse x N
        std::vector<double> seg ((size_t) 2 * B);
        for (int p = 0; p < e->P; ++p)
        {
            std::fill (seg.begin(), seg.end(), 0.0);
            const int n0 = p * B, n = std::min (B, len - n0);
            for (int i = 0; i < n; ++i) seg[(size_t) i] = h[n0 + i] * scale;
            DSPDoubleSplitComplex s { e->hre.data() + (size_t) p * H, e->him.data() + (size_t) p * H };
            vDSP_ctozD ((const DSPDoubleComplex*) seg.data(), 2, &s, 1, (vDSP_Length) H);
            vDSP_fft_zripD (e->setup, &s, 1, (vDSP_Length) e->log2N, FFT_FORWARD);
        }
        std::lock_guard<std::mutex> g (mtx);
        trash.reset();                                    // engine retired at the previous swap, freed off the audio thread
        pending = std::move (e);
        hasPending = true;
    }

    int irSize() const { return installedLen.load(); }
    bool hasPendingIR() const { return hasPending.load(); }

    void reset()
    {
        if (! eng) return;
        auto& e = *eng;
        std::fill (e.fdlre.begin(), e.fdlre.end(), 0.0); std::fill (e.fdlim.begin(), e.fdlim.end(), 0.0);
        std::fill (e.accre.begin(), e.accre.end(), 0.0); std::fill (e.accim.begin(), e.accim.end(), 0.0);
        std::fill (e.frame.begin(), e.frame.end(), 0.0);
        e.pos = 0; e.head = 0;
    }

    void process (float* io, int n)
    {
        if (hasPending.load() && mtx.try_lock())
        {
            if (pending)
            {
                trash = std::move (eng);
                eng = std::move (pending);
                installedLen = eng->len;
            }
            hasPending = false;
            mtx.unlock();
        }
        if (! eng) return;                                // no impulse response yet: pass through
        auto& e = *eng;
        const int B = e.B, H = B;
        int done = 0;
        while (done < n)
        {
            const int m = std::min (n - done, B - e.pos);
            for (int i = 0; i < m; ++i) e.frame[(size_t) (B + e.pos + i)] = (double) io[done + i];
            // spectrum of [previous block | current block so far, zeros]
            DSPDoubleSplitComplex x { e.xre.data(), e.xim.data() };
            vDSP_ctozD ((const DSPDoubleComplex*) e.frame.data(), 2, &x, 1, (vDSP_Length) H);
            vDSP_fft_zripD (e.setup, &x, 1, (vDSP_Length) e.log2N, FFT_FORWARD);
            // Y = X * H0 + acc   (packed bin 0: DC in re, Nyquist in im, both real)
            std::vector<double>& yre = e.yre; std::vector<double>& yim = e.yim;
            yre.resize ((size_t) H); yim.resize ((size_t) H);
            DSPDoubleSplitComplex h0 { e.hre.data(), e.him.data() }, acc { e.accre.data(), e.accim.data() }, y { yre.data(), yim.data() };
            vDSP_zvmaD (&x, 1, &h0, 1, &acc, 1, &y, 1, (vDSP_Length) H);
            yre[0] = e.xre[0] * e.hre[0] + e.accre[0];
            yim[0] = e.xim[0] * e.him[0] + e.accim[0];
            vDSP_fft_zripD (e.setup, &y, 1, (vDSP_Length) e.log2N, FFT_INVERSE);
            vDSP_ztocD (&y, 1, (DSPDoubleComplex*) e.out.data(), 2, (vDSP_Length) H);
            for (int i = 0; i < m; ++i) io[done + i] = (float) e.out[(size_t) (B + e.pos + i)];
            e.pos += m; done += m;
            if (e.pos == B)                               // block complete: store its spectrum, prepare the next block
            {
                e.head = (e.head + e.P - 1) % e.P;
                std::copy (e.xre.begin(), e.xre.end(), e.fdlre.begin() + (ptrdiff_t) e.head * H);
                std::copy (e.xim.begin(), e.xim.end(), e.fdlim.begin() + (ptrdiff_t) e.head * H);
                std::fill (e.accre.begin(), e.accre.end(), 0.0); std::fill (e.accim.begin(), e.accim.end(), 0.0);
                double a0r = 0.0, a0i = 0.0;
                for (int p = 1; p < e.P; ++p)             // past block p-1 (0 = newest) times partition p
                {
                    const int slot = (e.head + p - 1) % e.P;
                    DSPDoubleSplitComplex f { e.fdlre.data() + (size_t) slot * H, e.fdlim.data() + (size_t) slot * H };
                    DSPDoubleSplitComplex hp { e.hre.data() + (size_t) p * H, e.him.data() + (size_t) p * H };
                    a0r += f.realp[0] * hp.realp[0]; a0i += f.imagp[0] * hp.imagp[0];
                    vDSP_zvmaD (&f, 1, &hp, 1, &acc, 1, &acc, 1, (vDSP_Length) H);
                }
                e.accre[0] = a0r; e.accim[0] = a0i;
                std::copy (e.frame.begin() + B, e.frame.end(), e.frame.begin());
                std::fill (e.frame.begin() + B, e.frame.end(), 0.0);
                e.pos = 0;
            }
        }
    }

private:
    static int nextPow2 (int v) { int p = 1; while (p < v) p <<= 1; return p; }
    struct Engine
    {
        ~Engine() { if (setup) vDSP_destroy_fftsetupD (setup); }
        int len = 0, B = 512, P = 1, log2N = 10, pos = 0, head = 0;
        FFTSetupD setup = nullptr;
        std::vector<double> hre, him, fdlre, fdlim, accre, accim, xre, xim, yre, yim, frame, out;
    };
    std::unique_ptr<Engine> eng, pending, trash;
    std::atomic<bool> hasPending { false };
    std::atomic<int> installedLen { 0 };
    std::mutex mtx;
    FFTSetupD setup = nullptr;
    int maxBlk = 512;
};
