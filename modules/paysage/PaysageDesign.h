// PaysageDesign.h - pure C++17, no JUCE.
// Paysage: tone shaper EQ, everything at 6 dB/oct.
//   * bands in parallel: y = x + sum_i (H_i - 1) x, each band a 2nd-order band shape whose skirts fall at 6 dB/oct
//     (band-pass s/Q / (s^2 + s/Q + 1) with real poles, Q = 0.5 for the Dune colour);
//   * each band has a Mid/Side balance: its gain (dB) is weighted per path, M weight = min(1, 1 - bal), S = min(1, 1 + bal);
//   * low cut / high cut: 1st order (6 dB/oct); Contrast: 1st-order tilt around 1 kHz (6 dB/oct maximum slope);
//   * Transfo: linear transformer response (LF corner and HF resonance, no distortion at all);
//   * bass phase rotation 0..360 degrees below 700 Hz (Hilbert-type, exact magnitude 1);
//   * colours: how a band's width follows its gain - Dune (parallel, fixed poles), Weiss (width x 10^(-|G|/40),
//     cut = exact inverse of the boost), MAAT (width x 10^((3-|G|)/40), cut = inverse).
// Everything is an analog prototype evaluated on the FFT grid (no bilinear transform): exact up to Nyquist at any rate
// (DXD included). Two FIRs are designed: Mid path and Side path (the Side one carries the Width gain).
//   Natural : phase of the analog prototype (minimum-phase blend near Nyquist), 0.5 ms pre-delay (see natDelay)
//   Linear  : zero phase, delayed by L/2
// The rotation is not causal (a constant phase shift down to a few Hz): when it is on, the filter is delayed by L/2
// in both modes.
#pragma once
#include "EqDesign.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace pays
{
using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxBands = 8;
constexpr double kPivot = 1000.0;          // Contrast pivot (Hz)
constexpr double kRotHi = 700.0;           // rotation: full angle below this frequency...
constexpr double kRotTop = 1000.0;         // ...fading to none at this one (raised cosine in log f)
constexpr double kRotLo = 5.0, kRotBottom = 2.0;   // and fading in between 2 and 5 Hz (DC has to stay real)
#ifndef NATDELAY_MS
 #define NATDELAY_MS 0.5
#endif
constexpr double kFloor = 3.1622776601683794e-8;   // -150 dB

enum Colour { Dune = 0, Weiss = 1, Maat = 2 };

struct BandP
{
    bool on = false;
    double freq = 1000.0;
    double gainDb = 0.0;
    double bal = 0.0;   // -1 Mid only ... 0 both ... +1 Side only
};

struct Params
{
    BandP band[kMaxBands];
    int colour = Dune;
    bool lcOn = false; double lcFreq = 20.0;
    bool hcOn = false; double hcFreq = 20000.0;
    double contrastDb = 0.0;      // total tilt, -12..+12 dB (half below the pivot, half above)
    bool transfo = false;
    double width = 1.0;           // Side gain (0..2)
    bool rotOn = false;
    int rotMode = 0;              // 0 Mono: Mid only; 1 L/R: both channels (Mid and Side)
    double rotDeg = 0.0;
    int mode = 0;                 // 0 Natural, 1 Linear
    int quality = 2;              // resolution (same durations as Dune: 0.35 .. 5.6 s)
};

inline double weightM (double bal) { return std::min (1.0, 1.0 - bal); }
inline double weightS (double bal) { return std::min (1.0, 1.0 + bal); }

// deviation H - 1 of one band with gain gDb (already weighted for the path)
inline cd bandDelta (int colour, double f, double f0, double gDb)
{
    if (std::abs (gDb) < 1e-12) return cd (0.0, 0.0);
    const cd s (0.0, f / f0);
    auto bp = [&] (double q) { return (s / q) / (s * s + s / q + 1.0); };
    const double G = std::pow (10.0, gDb / 20.0);
    if (colour == Dune) return (G - 1.0) * bp (0.5);
    const double q = colour == Weiss ? 0.5 * std::pow (10.0, -std::abs (gDb) / 40.0)
                                     : 0.5 * std::pow (10.0, (3.0 - std::abs (gDb)) / 40.0);
    if (gDb > 0.0) return (G - 1.0) * bp (q);
    return 1.0 / (1.0 + (1.0 / G - 1.0) * bp (q)) - 1.0;   // cut = exact inverse of the boost
}

// common part (both paths): contrast, low cut, high cut, transfo
inline cd commonResponse (const Params& p, double f)
{
    cd H (1.0, 0.0);
    if (std::abs (p.contrastDb) > 1e-9)
    {
        const double g = std::pow (10.0, p.contrastDb / 20.0), r = std::sqrt (g);
        const cd s (0.0, f / kPivot);
        H *= (1.0 + s * r) / (1.0 + s / r) / r;
    }
    if (p.lcOn) { const cd s (0.0, f / p.lcFreq); H *= s / (s + 1.0); }
    if (p.hcOn) { const cd s (0.0, f / p.hcFreq); H *= 1.0 / (s + 1.0); }
    if (p.transfo)
    {
        // linear model of an output transformer: magnetising inductance (2nd-order high-pass 6 Hz, Q 0.8: +0.15 dB
        // at 20 Hz, phase lead in the bass), leakage inductance / winding capacitance (resonant low-pass 60 kHz, Q 0.9:
        // +0.3 dB at 20 kHz). No distortion term: no H3.
        const cd a (0.0, f / 6.0), b (0.0, f / 60000.0);
        H *= (a * a) / (a * a + a / 0.8 + 1.0);
        H *= 1.0 / (b * b + b / 0.9 + 1.0);
    }
    return H;
}

inline int dcZeros (const Params& p) { return (p.lcOn ? 1 : 0) + (p.transfo ? 2 : 0); }

// complex analog response of a path (side = false: Mid, true: Side), rotation excluded
inline cd pathResponse (const Params& p, double f, bool side)
{
    cd d (0.0, 0.0);
    for (const auto& b : p.band)
        if (b.on)
            d += bandDelta (p.colour, f, b.freq, b.gainDb * (side ? weightS (b.bal) : weightM (b.bal)));
    cd H = (1.0 + d) * commonResponse (p, f);
    if (side) H *= p.width;
    return H;
}

inline double rotWeight (double f)
{
    auto rc = [] (double x) { x = std::clamp (x, 0.0, 1.0); return 0.5 - 0.5 * std::cos (kPi * x); };
    if (f <= kRotBottom || f >= kRotTop) return 0.0;
    if (f < kRotLo) return rc (std::log (f / kRotBottom) / std::log (kRotLo / kRotBottom));
    if (f <= kRotHi) return 1.0;
    return 1.0 - rc (std::log (f / kRotHi) / std::log (kRotTop / kRotHi));
}

inline bool rotates (const Params& p, bool side)
{
    if (! p.rotOn || std::abs (std::remainder (p.rotDeg, 360.0)) < 1e-9) return false;
    return side ? p.rotMode == 1 : true;
}

inline int natDelay (double fs) { return (int) std::lround (NATDELAY_MS * 0.001 * fs); }

struct Design
{
    std::vector<double> hM, hS;
    int L = 0;
    int latency = 0;
};

inline Design design (const Params& p, double fs)
{
    const int L = eqd::irLengthFor (fs, p.quality);
    const size_t N = (size_t) L * 4, half = N / 2;
    eqd::Fft fft (N);
    Design res;
    res.L = L;
    const bool anyRot = rotates (p, false) || rotates (p, true);
    const bool centred = p.mode == 1 || anyRot;
    // Natural: the sampled analog phase is not exactly causal near Nyquist (the prototype keeps some phase there); a
    // short pre-delay keeps that tiny pre-ring instead of folding it away, so magnitude and phase stay exact.
    res.latency = centred ? L / 2 : natDelay (fs);
    const double fNyq = fs / 2.0;

    auto naturalWeight = [&] (double f)
    {
        const double x = f / fNyq;
        if (x <= 0.45) return 1.0;
        if (x >= 0.95) return 0.0;
        return 0.5 + 0.5 * std::cos (kPi * (x - 0.45) / 0.5);
    };

    auto minPhase = [&] (const std::vector<double>& lnMag)
    {
        std::vector<cd> c (N);
        for (size_t k = 0; k < N; ++k) c[k] = cd (lnMag[k], 0.0);
        fft.transform (c, true);
        for (auto& v : c) v /= (double) N;
        std::vector<cd> folded (N, cd (0.0, 0.0));
        folded[0] = c[0].real();
        for (size_t n = 1; n < half; ++n) folded[n] = 2.0 * c[n].real();
        folded[half] = c[half].real();
        fft.transform (folded, false);
        for (auto& v : folded) v = std::exp (v);
        return folded;
    };

    auto spectrum = [&] (bool side)
    {
        std::vector<cd> H (N);
        if (side && p.width < 1e-9) return H;   // Side muted
        const int nz = p.mode == 0 ? dcZeros (p) : 0;
        std::vector<double> lnMag (N);
        for (size_t k = 0; k <= half; ++k)
        {
            const double f = fs * (double) k / (double) N;
            const double ff = std::max (f, (k == 0 && p.mode == 0) ? fs / (double) N : 1e-3);
            double ln = std::log (std::max (std::abs (pathResponse (p, ff, side)), 1e-300));
            if (p.mode == 1) ln = std::max (ln, std::log (kFloor));
            else ln = std::max (ln - (double) nz * std::log (std::max (2.0 * std::sin (kPi * ff / fs), 1e-300)), std::log (1e-15));
            lnMag[k] = ln;
            if (k > 0 && k < half) lnMag[N - k] = ln;
        }
        if (p.mode == 1)
            for (size_t k = 0; k < N; ++k) H[k] = cd (std::exp (lnMag[k]), 0.0);
        else
        {
            H = minPhase (lnMag);
            if (nz > 0)
                for (size_t k = 0; k < N; ++k)
                    H[k] *= std::pow (cd (1.0, 0.0) - std::polar (1.0, -2.0 * kPi * (double) k / (double) N), nz);
            // pull the phase onto that of the analog prototype (exact below 0.45 Nyquist)
            for (size_t k = 1; k < half; ++k)
            {
                const double f = fs * (double) k / (double) N;
                const double w = naturalWeight (f);
                if (w > 0.0)
                {
                    const cd A = pathResponse (p, f, side);
                    const double am = std::abs (A), hm = std::abs (H[k]);
                    if (am > 1e-12 && hm > 1e-12)
                        H[k] *= std::polar (1.0, std::arg ((A / am) * std::conj (H[k] / hm)) * w);
                }
                H[N - k] = std::conj (H[k]);
            }
        }
        if (rotates (p, side))
        {
            const double th = -p.rotDeg * kPi / 180.0;   // phase lag
            for (size_t k = 1; k < half; ++k)
            {
                const double w = rotWeight (fs * (double) k / (double) N);
                if (w <= 0.0) continue;
                H[k] *= std::polar (1.0, th * w);
                H[N - k] = std::conj (H[k]);
            }
        }
        if (res.latency > 0)
            for (size_t k = 0; k < N; ++k)
            {
                const double kk = (k <= half) ? (double) k : (double) k - (double) N;
                H[k] *= std::polar (1.0, -2.0 * kPi * kk * (double) res.latency / (double) N);
            }
        return H;
    };

    auto taper = [&] (size_t n)
    {
        const double pos = (double) n / (double) (L - 1);
        if (centred)
        {
            const double edge = 0.2;
            if (pos < edge)       return 0.5 - 0.5 * std::cos (kPi * pos / edge);
            if (pos > 1.0 - edge) return 0.5 - 0.5 * std::cos (kPi * (1.0 - pos) / edge);
            return 1.0;
        }
        if (pos > 0.85) return 0.5 + 0.5 * std::cos (kPi * (pos - 0.85) / 0.15);
        return 1.0;
    };

    auto emit = [&] (std::vector<cd> H, std::vector<double>& out)
    {
        fft.transform (H, true);
        out.assign ((size_t) L, 0.0);
        for (size_t n = 0; n < (size_t) L; ++n) out[n] = H[n].real() / (double) N * taper (n);
    };
    emit (spectrum (false), res.hM);
    emit (spectrum (true), res.hS);
    return res;
}

} // namespace pays
