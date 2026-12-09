#pragma once
// Portable stand-in for the few Accelerate (vDSP) double-precision calls used by DConv, so the suite builds on
// Windows and Linux. Same conventions as vDSP:
//   vDSP_fft_zripD forward: packed real FFT, every bin scaled by 2 (realp[0] = 2 DC, imagp[0] = 2 Nyquist);
//   vDSP_fft_zripD inverse: no scaling (forward then inverse = 2N x the input);
//   vDSP_ctozD / vDSP_ztocD: interleaved even/odd samples <-> split complex; vDSP_zvmaD: D = A * B + C.
// Exact double-precision radix-2 FFT (precomputed twiddles and bit reversal), used only where Accelerate is absent.
#include <cmath>
#include <complex>
#include <vector>

using vDSP_Length = unsigned long;
using vDSP_Stride = long;
struct DSPDoubleSplitComplex { double* realp; double* imagp; };
struct DSPDoubleComplex { double real, imag; };
enum { kFFTRadix2 = 0 };
enum { FFT_FORWARD = 1, FFT_INVERSE = -1 };

struct VdspShimSetup
{
    int log2Max = 0;
    std::vector<std::complex<double>> tw;   // e^{-2 pi i k / Nmax}, k < Nmax / 2
    std::vector<std::complex<double>> buf;
};
using FFTSetupD = VdspShimSetup*;

inline FFTSetupD vDSP_create_fftsetupD (vDSP_Length log2n, int)
{
    auto* s = new VdspShimSetup();
    s->log2Max = (int) log2n;
    const size_t n = (size_t) 1 << log2n;
    s->tw.resize (n / 2 > 0 ? n / 2 : 1);
    const double pi = 3.14159265358979323846264338327950288;
    for (size_t k = 0; k < s->tw.size(); ++k) s->tw[k] = std::polar (1.0, -2.0 * pi * (double) k / (double) n);
    s->buf.resize (n);
    return s;
}
inline void vDSP_destroy_fftsetupD (FFTSetupD s) { delete s; }

// in-place complex FFT of size 2^log2n (sign -1 forward, +1 inverse, no scaling)
inline void vdspShimFft (FFTSetupD s, std::complex<double>* a, int log2n, int sign)
{
    const size_t n = (size_t) 1 << log2n;
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap (a[i], a[j]);
    }
    const size_t stride0 = (size_t) 1 << (s->log2Max - log2n);
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const size_t half = len / 2, step = (n / len) * stride0;
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < half; ++k)
            {
                std::complex<double> w = s->tw[k * step];
                if (sign > 0) w = std::conj (w);
                const std::complex<double> u = a[i + k], v = a[i + k + half] * w;
                a[i + k] = u + v; a[i + k + half] = u - v;
            }
    }
}

inline void vDSP_fft_zripD (FFTSetupD s, const DSPDoubleSplitComplex* io, vDSP_Stride, vDSP_Length log2n, int dir)
{
    const int L = (int) log2n;
    const size_t N = (size_t) 1 << L, H = N / 2;
    auto* a = s->buf.data();
    if (dir == FFT_FORWARD)
    {
        for (size_t i = 0; i < H; ++i) { a[2 * i] = { io->realp[i], 0.0 }; a[2 * i + 1] = { io->imagp[i], 0.0 }; }
        vdspShimFft (s, a, L, -1);
        io->realp[0] = 2.0 * a[0].real(); io->imagp[0] = 2.0 * a[H].real();
        for (size_t k = 1; k < H; ++k) { io->realp[k] = 2.0 * a[k].real(); io->imagp[k] = 2.0 * a[k].imag(); }
    }
    else
    {
        a[0] = { io->realp[0], 0.0 }; a[H] = { io->imagp[0], 0.0 };
        for (size_t k = 1; k < H; ++k) { a[k] = { io->realp[k], io->imagp[k] }; a[N - k] = std::conj (a[k]); }
        vdspShimFft (s, a, L, +1);
        for (size_t i = 0; i < H; ++i) { io->realp[i] = a[2 * i].real(); io->imagp[i] = a[2 * i + 1].real(); }
    }
}

inline void vDSP_ctozD (const DSPDoubleComplex* c, vDSP_Stride, const DSPDoubleSplitComplex* z, vDSP_Stride, vDSP_Length n)
{
    for (vDSP_Length i = 0; i < n; ++i) { z->realp[i] = c[i].real; z->imagp[i] = c[i].imag; }
}
inline void vDSP_ztocD (const DSPDoubleSplitComplex* z, vDSP_Stride, DSPDoubleComplex* c, vDSP_Stride, vDSP_Length n)
{
    for (vDSP_Length i = 0; i < n; ++i) { c[i].real = z->realp[i]; c[i].imag = z->imagp[i]; }
}
inline void vDSP_zvmaD (const DSPDoubleSplitComplex* a, vDSP_Stride, const DSPDoubleSplitComplex* b, vDSP_Stride,
                        const DSPDoubleSplitComplex* c, vDSP_Stride, const DSPDoubleSplitComplex* d, vDSP_Stride, vDSP_Length n)
{
    for (vDSP_Length i = 0; i < n; ++i)
    {
        const double ar = a->realp[i], ai = a->imagp[i], br = b->realp[i], bi = b->imagp[i];
        const double re = ar * br - ai * bi + c->realp[i], im = ar * bi + ai * br + c->imagp[i];
        d->realp[i] = re; d->imagp[i] = im;
    }
}
