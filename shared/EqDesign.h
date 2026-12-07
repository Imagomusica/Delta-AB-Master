// EqDesign.h - pure C++17, no JUCE dependency.
// Designs FIR impulse responses for a parametric EQ from analog-prototype magnitudes
// evaluated directly on the frequency grid (no bilinear transform => no cramping at Nyquist).
//   Linear  : zero phase, delayed by L/2
//   Natural : phase of the equivalent analog filters, blended into minimum phase near Nyquist
//   Minimal : pure minimum phase of the designed magnitude (cepstral method)
//   Hybrid  : minimum phase below a crossover (hybridFc), linear phase above 2 x hybridFc, smooth blend of the
//             phase in between (one octave, raised cosine in log f); exact magnitude; short latency (hybridLatency)
// Stereo handling: bands act on L, R, M or S. The result is a 2x2 filter matrix
//   outL = LL*inL + LR*inR ,  outR = RL*inL + RR*inR
#pragma once
#include "WhiteNoiseDecimation.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace eqd
{
using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;

enum class BandType { Bell = 0, LowShelf, HighShelf, HighPass, LowPass, Notch, BandPass, AllPass };
enum class Channel { Stereo = 0, Left, Right, Mid, Side };
enum class PhaseMode { Linear = 0, Natural = 1, Minimal = 2, Hybrid = 3 };   // Hybrid: minimum phase in the bass, linear above

struct Band
{
    bool on = false;
    BandType type = BandType::Bell;
    double freq = 1000.0;   // Hz
    double gainDb = 0.0;    // bell / shelves
    double q = 1.0;         // bell / shelves / notch
    int slopeDbOct = 12;    // high-pass / low-pass (6 dB/oct steps, Butterworth)
    Channel ch = Channel::Stereo;
    int family = 0;         // high-pass / low-pass: 0 Butterworth, 1 Linkwitz-Riley, 2 critically damped, 3 Chebyshev 1 dB
    double weissRate = 0.0; // > 0: "WhiteNoise" character, the band behaves like a bilinear (RBJ) biquad running at this rate
    bool weissAnalog = false;  // "WhiteNoise analogique": measured Weiss curve laws on the exact analog prototype (no bilinear, no cramping)
    double qLaw = 1.0;         // weissAnalog: 0 = constant Q, 1 = measured Weiss law (bell Q x 10^(-|G|/40), shelf k(|G|)), other values interpolate/extrapolate
    double qScale = 1.0;       // weissAnalog: displayed Q -> internal Q factor (set per band type by the host)
    int phase = -1;            // -1: follows the global phase mode, else a PhaseMode value for this band only
    bool weissLaws = true;     // weissRate > 0: apply the measured Weiss Q laws; false = "Classique pur", plain RBJ cookbook biquads
    bool maatLaw = false;      // "Perspective 03": bell Q law measured on MAAT thEQred, Q = Qdisplayed x 10^((3-|G|)/40)
};

// Tilt: smooth see-saw around a pivot, +db at the top, -db at the bottom
struct Tilt
{
    bool on = false;
    double db = 0.0;
    double pivot = 650.0;
    bool straight = false;   // true: db is a straight-line slope in dB/octave (no curve), applied at the end of the chain
};

constexpr int kMaxBands = 8;
constexpr double kLinearFloor = 3.1622776601683794e-8;   // linear phase stop-band floor: -150 dB (was -100 dB)

inline PhaseMode effectiveMode (const Band& b, PhaseMode global)
{
    return b.phase >= 0 && b.phase <= 3 ? (PhaseMode) b.phase : global;
}

inline double tiltDb (const Tilt& t, double f)
{
    if (! t.on) return 0.0;
    if (t.straight) return std::clamp (t.db * std::log2 (std::max (f, 1.0) / t.pivot), -40.0, 40.0);
    return t.db * std::tanh (std::log2 (std::max (f, 1.0) / t.pivot) / 2.2);
}

// ---------------------------------------------------------------------------
// Normalised low-pass poles (left half plane) for the cut-filter families; qr scales the Q of the sharpest pole pair
inline const std::vector<cd>& passPoles (int family, int n, double qr)
{
    thread_local int kf = -1, kn = -1;
    thread_local double kq = -1.0;
    thread_local std::vector<cd> P;
    if (family == kf && n == kn && qr == kq) return P;
    kf = family; kn = n; kq = qr;
    P.clear();
    auto butter = [&] (int m) { for (int k = 1; k <= m; ++k) P.push_back (std::polar (1.0, kPi * (double) (2 * k + m - 1) / (double) (2 * m))); };
    if (family == 1 && n >= 2 && n % 2 == 0) { butter (n / 2); butter (n / 2); }
    else if (family == 2)
    {
        const double a = 1.0 / std::sqrt (std::pow (2.0, 1.0 / (double) n) - 1.0);
        for (int k = 0; k < n; ++k) P.push_back (cd (-a, 0.0));
    }
    else if (family == 3)
    {
        const double eps = std::sqrt (std::pow (10.0, 0.1) - 1.0), mu = std::asinh (1.0 / eps) / (double) n;
        for (int k = 1; k <= n; ++k)
        {
            const double th = kPi * (double) (2 * k - 1) / (double) (2 * n);
            P.push_back (cd (-std::sinh (mu) * std::sin (th), std::cosh (mu) * std::cos (th)));
        }
    }
    else butter (n);

    if (std::abs (qr - 1.0) > 1e-6)   // resonance / damping of the sharpest complex pair
    {
        int best = -1; double bq = 0.0;
        for (size_t i = 0; i < P.size(); ++i)
            if (P[i].imag() > 1e-9) { const double q = std::abs (P[i]) / (2.0 * std::abs (P[i].real())); if (q > bq) { bq = q; best = (int) i; } }
        if (best >= 0)
        {
            const double mag = std::abs (P[(size_t) best]);
            const double q2 = std::max (bq * qr, 0.5);
            int partner = -1; double dmin = 1e9;
            for (size_t i = 0; i < P.size(); ++i)
                if ((int) i != best && std::abs (P[i] - std::conj (P[(size_t) best])) < dmin) { dmin = std::abs (P[i] - std::conj (P[(size_t) best])); partner = (int) i; }
            const double sg = mag / (2.0 * q2), w = std::sqrt (std::max (mag * mag - sg * sg, 0.0));
            P[(size_t) best] = cd (-sg, w);
            if (partner >= 0) P[(size_t) partner] = cd (-sg, -w);
        }
    }
    return P;
}


// ---------------------------------------------------------------------------
// "WhiteNoise" character: laws measured on a reference mastering EQ (black-box input/output measurements,
// see Sonde/modele_weiss_eq1). Bells: RBJ Q = displayed Q * 10^(-|G|/40), so the displayed Q is the Q of the
// poles on a boost and of the zeros on a cut (a cut is the exact inverse of the boost). Shelves: the displayed
// frequency is the pole (boost) / zero (cut) corner, RBJ Q = h(displayed Q) * k(|G|). Everything is bilinear,
// prewarped at the corner, at twice the host rate below 88.2 kHz (the host rate above).
inline double weissRateFor (double hostFs) { return hostFs < 88200.0 ? 2.0 * hostFs : hostFs; }

inline double weissShelfQ (double qDisplay, double absGainDb)
{
    static const double qd[] = { 0.2, 0.3, 0.5, 0.7, 1.0, 1.4, 2.0, 3.0, 5.0, 8.0, 15.0 };
    static const double qh[] = { 0.2414, 0.3508, 0.5506, 0.7283, 0.9609, 1.2208, 1.5316, 1.9096, 2.3794, 2.7617, 3.1560 };
    constexpr int n = 11;
    const double lq = std::log (std::max (qDisplay, 0.01));
    int i = 0;
    while (i < n - 2 && lq > std::log (qd[i + 1])) ++i;
    const double t = (lq - std::log (qd[i])) / (std::log (qd[i + 1]) - std::log (qd[i]));   // log-log interpolation, extrapolated at the ends
    const double h = std::exp (std::log (qh[i]) + t * (std::log (qh[i + 1]) - std::log (qh[i])));
    const double g = absGainDb;
    const double k = std::pow (10.0, 7.293e-5 * g * g + 0.0147956 * g - 0.0912382);
    return h * k;
}

// Magnitude (dB) of the reference EQ's x2 decimation filter (linear phase half-band), at f for a host rate fs < 88.2 kHz
inline double weissDecimationDb (double f, double hostFs)
{
    if (hostFs >= 88200.0) return 0.0;
    static const double x[] = { 0.90, 0.92, 0.93, 0.94, 0.95, 0.96, 0.97, 0.98, 0.99, 1.00, 1.05, 1.10 };
    static const double d[] = { 0.0, -0.03, -0.10, -0.29, -0.71, -1.46, -2.60, -4.07, -5.43, -6.02, -30.0, -100.0 };
    const double r = f / (hostFs * 0.5);
    if (r <= x[0]) return 0.0;
    if (r >= x[11]) return d[11];
    int i = 0;
    while (r > x[i + 1]) ++i;
    return d[i] + (d[i + 1] - d[i]) * (r - x[i]) / (x[i + 1] - x[i]);
}

// ---------------------------------------------------------------------------
// Complex analog response of one band at frequency f
inline cd bandResponse (const Band& b, double f)
{
    if (! b.on) return cd (1.0, 0.0);
    double x = f / b.freq;
    double q = std::max (b.q, 0.05);
    const double A = std::pow (10.0, b.gainDb / 40.0);
    if (b.weissRate > 0.0)   // "WhiteNoise": bilinear warping at weissRate + measured Q laws
    {
        const double R = b.weissRate;
        x = std::tan (kPi * std::min (f, 0.4999 * R) / R) / std::tan (kPi * std::min (b.freq, 0.4999 * R) / R);
        const double absA = std::pow (10.0, std::abs (b.gainDb) / 40.0);
        if (b.weissLaws)
        {
            if (b.type == BandType::Bell) q = std::max (b.q * std::pow (10.0, -std::abs (b.gainDb) / 40.0), 0.01);
            if (b.type == BandType::LowShelf)  { q = weissShelfQ (b.q, std::abs (b.gainDb)); x /= std::sqrt (absA); }
            if (b.type == BandType::HighShelf) { q = weissShelfQ (b.q, std::abs (b.gainDb)); x *= std::sqrt (absA); }
        }
    }
    else if (b.weissAnalog)   // same laws, exact analog prototype (x = f / f0, no warping)
    {
        const double g = std::abs (b.gainDb);
        const double absA = std::pow (10.0, g / 40.0);
        if (b.type == BandType::Bell) q = std::max (b.q * b.qScale * std::pow (10.0, -b.qLaw * g / 40.0), 0.01);
        if (b.type == BandType::LowShelf || b.type == BandType::HighShelf)
        {
            const double k0 = weissShelfQ (b.q, 0.0);
            q = std::max (b.qScale * k0 * std::pow (weissShelfQ (b.q, g) / k0, b.qLaw), 0.01);
            if (b.type == BandType::LowShelf) x /= std::sqrt (absA); else x *= std::sqrt (absA);
        }
    }
    else if (b.maatLaw && b.type == BandType::Bell)
        // "Perspective 03" (measured on MAAT thEQred, black-box impulse responses, Sonde/maat_red/lois): exact analog bell,
        // the displayed Q equals the RBJ Q at |G| = 3 dB and widens/narrows by 10^((3-|G|)/40). Shelves (S = analog Q, half-gain
        // corner) and 12 dB/oct / Butterworth cuts are already identical to the Normal character.
        q = std::max (b.q * std::pow (10.0, (3.0 - std::abs (b.gainDb)) / 40.0), 0.01);
    const double x2 = x * x;

    switch (b.type)
    {
        case BandType::Bell:
        {
            const cd num (1.0 - x2, x * A / q), den (1.0 - x2, x / (A * q));
            return num / den;
        }
        case BandType::LowShelf:
        {
            const double r = std::sqrt (A) / q;
            const cd num (A - x2, x * r), den (1.0 - A * x2, x * r);
            return A * num / den;
        }
        case BandType::HighShelf:
        {
            const double r = std::sqrt (A) / q;
            const cd num (1.0 - A * x2, x * r), den (A - x2, x * r);
            return A * num / den;
        }
        case BandType::Notch:
        {
            const cd num (1.0 - x2, 0.0), den (1.0 - x2, x / q);
            return num / den;
        }
        case BandType::HighPass:
        case BandType::LowPass:
        {
            const int n = std::max (1, b.slopeDbOct / 6);          // order
            const double qr = std::abs (b.q - 0.71) < 0.006 ? 1.0 : b.q / 0.70710678;
            const auto& P = passPoles (b.family, n, qr);
            const cd s (0.0, x);
            double g = 1.0;
            if (b.family == 3 && n % 2 == 0) g = 1.0 / std::sqrt (std::pow (10.0, 0.1));   // Chebyshev, even order: ripple below unity
            if (b.type == BandType::LowPass)
            {
                cd K (g, 0.0), B (1.0, 0.0);
                for (const auto& p : P) { K *= -p; B *= (s - p); }
                return K / B;
            }
            cd sn (g, 0.0), B (1.0, 0.0);
            for (const auto& p : P) { sn *= s; B *= (s - 1.0 / p); }
            return sn / B;
        }
        case BandType::BandPass:
        {
            const cd num (0.0, x / q), den (1.0 - x2, x / q);
            return num / den;
        }
        case BandType::AllPass:
        {
            const cd num (1.0 - x2, -x / q), den (1.0 - x2, x / q);
            return num / den;
        }
    }
    return cd (1.0, 0.0);
}

inline double bandMagnitudeDb (const Band& b, double f)
{
    if (! b.on) return 0.0;
    return 20.0 * std::log10 (std::max (std::abs (bandResponse (b, f)), 1e-12));
}

inline bool bandHitsGroup (const Band& b, Channel group)
{
    return (b.ch == Channel::Stereo && (group == Channel::Left || group == Channel::Right)) || b.ch == group;
}

// Sum of all enabled bands (+ tilt on the L/R stage) acting on a channel group (dB)
inline double totalMagnitudeDb (const Band* bands, int n, Channel group, double f, const Tilt* tilt = nullptr)
{
    double db = 0.0;
    for (int i = 0; i < n; ++i)
        if (bands[i].on && bandHitsGroup (bands[i], group)) db += bandMagnitudeDb (bands[i], f);
    if (tilt != nullptr && (group == Channel::Left || group == Channel::Right)) db += tiltDb (*tilt, f);
    return db;
}

// ---------------------------------------------------------------------------
// Minimal radix-2 FFT (in place). inverse = false forward, true inverse (unscaled)
class Fft
{
public:
    explicit Fft (size_t n) : N (n), tw (n / 2), rev (n)
    {
        for (size_t i = 0; i < N / 2; ++i)
            tw[i] = std::polar (1.0, -2.0 * kPi * (double) i / (double) N);
        size_t bits = 0;
        while ((size_t (1) << bits) < N) ++bits;
        for (size_t i = 0; i < N; ++i)
        {
            size_t r = 0;
            for (size_t b = 0; b < bits; ++b)
                if (i & (size_t (1) << b)) r |= size_t (1) << (bits - 1 - b);
            rev[i] = r;
        }
    }

    void transform (std::vector<cd>& a, bool inverse) const
    {
        for (size_t i = 0; i < N; ++i)
            if (i < rev[i]) std::swap (a[i], a[rev[i]]);
        for (size_t len = 2; len <= N; len <<= 1)
        {
            const size_t half = len / 2, step = N / len;
            for (size_t i = 0; i < N; i += len)
                for (size_t j = 0; j < half; ++j)
                {
                    const cd w = inverse ? std::conj (tw[j * step]) : tw[j * step];
                    const cd u = a[i + j], v = a[i + j + half] * w;
                    a[i + j] = u + v;
                    a[i + j + half] = u - v;
                }
        }
    }

private:
    size_t N;
    std::vector<cd> tw;
    std::vector<size_t> rev;
};

// ---------------------------------------------------------------------------
struct DesignResult
{
    std::vector<float> ll, lr, rl, rr;   // each of length irLength
    std::vector<double> lld, lrd, rld, rrd;   // same, double precision (what the convolution uses)
    bool crossActive = false;            // lr / rl are non-zero
    int irLength = 0;
    int latencySamples = 0;              // inherent delay of the filter (L/2 in Linear mode, else 0)
};

// Filter duration in seconds for each resolution setting
inline double durationFor (int quality)
{
    static const double d[5] = { 0.35, 0.7, 1.4, 2.8, 5.6 };
    return d[std::clamp (quality, 0, 4)];
}

inline int irLengthFor (double fs, int quality)
{
    const double target = durationFor (quality) * fs;
    const int p = (int) std::lround (std::log2 (std::max (target, 256.0)));
    return 1 << p;
}

// Latency of the Hybrid mode: the linear part only exists above hybridFc, where pre-ringing is short.
// 30 ms for a 300 Hz crossover, scaled as 1 / fc.
inline int hybridLatency (double fs, double fc) { return (int) std::lround (fs * 0.030 * 300.0 / std::clamp (fc, 50.0, 2000.0)); }

// Builds the four impulse responses.
inline DesignResult design (const Band* bands, int numBands, const Tilt& tilt, double fs, int quality, PhaseMode mode,
                            double weissHostFs = 0.0,   // > 0: add the WhiteNoise x2 decimation filter
                            double hybridFc = 300.0,    // Hybrid mode crossover (Hz)
                            bool wnDecimation = true,   // false: bilinear bands at the host rate, no x2 chain ("Classique pur")
                            double preRing = 1.0)       // Linear only: 1 = pure linear phase, 0 = minimum phase, between: part of the
                                                        // pre-ringing moved behind the peak (partial cepstrum folding, exact magnitude)
{
    const int L = irLengthFor (fs, quality);
    const size_t N = (size_t) L * 4;
    const size_t half = N / 2;
    Fft fft (N);

    DesignResult res;
    res.irLength = L;
    auto anyMode = [&] (PhaseMode m)   // is some part of the filter designed in mode m ?
    {
        if (mode == m) return true;
        for (int i = 0; i < numBands; ++i) if (bands[i].on && effectiveMode (bands[i], mode) == m) return true;
        return false;
    };
    // Perspective 01 (WhiteNoise): Naturelle = the exact EQ1 response, its own phase included; the other modes take its
    // magnitude (bilinear bands x x2 chain) and give it linear, minimum or hybrid phase like the Normal character.
    const bool wnExact = weissHostFs > 0.0 && mode == PhaseMode::Natural;
    res.latencySamples = wnExact ? (wnDecimation && weissHostFs < 88200.0 ? kWnDecLatency : 0)
                                 : weissHostFs > 0.0 ? (mode == PhaseMode::Linear ? L / 2 : mode == PhaseMode::Hybrid ? hybridLatency (fs, hybridFc) : 0)
                                            : anyMode (PhaseMode::Linear) ? L / 2
                                            : anyMode (PhaseMode::Hybrid) ? hybridLatency (fs, hybridFc) : 0;
    // Pre-ringing blend (Normal character, something linear): the delay shrinks to preRing * L/2
    preRing = std::clamp (preRing, 0.0, 1.0);
    const bool partial = weissHostFs <= 0.0 && preRing < 0.999 && res.latencySamples == L / 2;
    if (partial)
        res.latencySamples = std::max ((int) std::lround (preRing * (double) (L / 2)), anyMode (PhaseMode::Hybrid) ? hybridLatency (fs, hybridFc) : 0);
    const int hybD = res.latencySamples;
    for (auto* v : { &res.ll, &res.lr, &res.rl, &res.rr }) v->assign ((size_t) L, 0.0f);

    for (int i = 0; i < numBands; ++i)
        if (bands[i].on && (bands[i].ch == Channel::Mid || bands[i].ch == Channel::Side))
            res.crossActive = true;

    // complex log of the minimum-phase spectrum (real part = ln|H|, imaginary part = continuous phase)
    auto minPhaseLog = [&] (const std::vector<double>& lnMag)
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
        return folded;
    };

    // minimum-phase spectrum from a log-magnitude array (symmetric, length N)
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

    const double fNyq = fs / 2.0;
    auto naturalWeight = [&] (double f)           // 1 below 0.45 Nyquist, 0 above 0.95 Nyquist
    {
        const double x = f / fNyq;
        if (x <= 0.45) return 1.0;
        if (x >= 0.95) return 0.0;
        return 0.5 * (1.0 + std::cos (kPi * (x - 0.45) / 0.5));
    };

    // minimum-phase spectrum of the tilt alone (Natural mode needs it once)
    std::vector<cd> tiltMin;
    if (mode == PhaseMode::Natural && tilt.on && std::abs (tilt.db) > 1e-9)
    {
        std::vector<double> ln (N);
        for (size_t k = 0; k <= half; ++k)
        {
            const double db = tiltDb (tilt, fs * (double) k / (double) N);
            ln[k] = db / 20.0 * std::log (10.0);
            if (k > 0 && k < half) ln[N - k] = ln[k];
        }
        tiltMin = minPhase (ln);
    }

    // zero-delay spectrum of the bands selected by inSet (+ the tilt if withTilt), designed in phase mode m
    auto subsetSpectrum = [&] (Channel g, PhaseMode m, const std::function<bool (const Band&)>& inSet, bool withTilt)
    {
        std::vector<double> lnMag (N);
        // Minimum phase: the zeros at DC of the high-pass bands (order nz) are taken out of the magnitude and put back
        // exactly as (1 - z^-1)^nz, so the cepstrum never sees the -inf of log|H| at DC. Without this the -100 dB floor
        // bent the phase of the low cuts (up to 90 degrees in the pass band for 48 dB/oct).
        int nz = 0;
        if (m != PhaseMode::Linear)
            for (int i = 0; i < numBands; ++i)
                if (inSet (bands[i]) && bands[i].type == BandType::HighPass)
                    nz += std::max (1, bands[i].slopeDbOct / 6);
        auto lnZ = [&] (double f) { return (double) nz * std::log (std::max (2.0 * std::sin (kPi * f / fs), 1e-300)); };
        for (size_t k = 0; k <= half; ++k)
        {
            const double f = fs * (double) k / (double) N;
            const double ff = std::max (f, (k == 0 && m != PhaseMode::Linear) ? fs / (double) N : 1e-3);   // DC bin: value of bin 1 (the remainder is smooth there)
            double ln = 0.0;
            for (int i = 0; i < numBands; ++i)
                if (inSet (bands[i])) ln += std::log (std::max (std::abs (bandResponse (bands[i], ff)), 1e-300));
            if (withTilt) ln += tiltDb (tilt, ff) / 20.0 * std::log (10.0);
            if (m == PhaseMode::Linear) ln = std::max (ln, std::log (kLinearFloor));   // linear phase: stop-band floor
            else                        ln = std::max (ln - lnZ (ff), std::log (1e-15));
            lnMag[k] = ln;
            if (k > 0 && k < half) lnMag[N - k] = lnMag[k];
        }

        if (m == PhaseMode::Linear)
        {
            std::vector<cd> H (N);
            if (partial)
            {
                // phase = (1 - preRing) x minimum phase: the cepstrum is folded only partly, no unwrapping needed
                std::vector<cd> c (N);
                for (size_t k = 0; k < N; ++k) c[k] = cd (lnMag[k], 0.0);
                fft.transform (c, true);
                for (auto& v : c) v /= (double) N;
                std::vector<cd> folded (N, cd (0.0, 0.0));
                const double a = 1.0 - preRing;
                folded[0] = c[0].real();
                for (size_t n = 1; n < half; ++n) { folded[n] = (1.0 + a) * c[n].real(); folded[N - n] = (1.0 - a) * c[n].real(); }
                folded[half] = c[half].real();
                fft.transform (folded, false);
                for (size_t k = 0; k < N; ++k) H[k] = std::exp (folded[k]);
                return H;
            }
            for (size_t k = 0; k < N; ++k) H[k] = cd (std::exp (lnMag[k]), 0.0);
            return H;
        }

        if (m == PhaseMode::Hybrid)
        {
            const auto C = minPhaseLog (lnMag);
            std::vector<cd> H (N);
            const double l2 = std::log2 (std::max (hybridFc, 1.0));
            for (size_t k = 0; k <= half; ++k)
            {
                const double f = fs * (double) k / (double) N;
                const double w = 2.0 * kPi * (double) k / (double) N;
                double lnm = C[k].real(), ph = C[k].imag();
                if (nz > 0)
                {
                    if (k == 0) { H[0] = cd (0.0, 0.0); continue; }
                    lnm += (double) nz * std::log (2.0 * std::sin (0.5 * w));
                    ph  += (double) nz * (0.5 * kPi - 0.5 * w);
                }
                const double x = (k == 0) ? 0.0 : std::clamp (std::log2 (f) - l2, 0.0, 1.0);   // 0 below fc, 1 above 2 fc
                const double blend = 0.5 * (1.0 + std::cos (kPi * x));                            // share of minimum phase
                const double phase = (k == 0 || k == half) ? 0.0 : blend * ph;
                H[k] = std::polar (std::exp (lnm), phase);
                if (k > 0 && k < half) H[N - k] = std::conj (H[k]);
            }
            return H;
        }

        auto H = minPhase (lnMag);
        if (nz > 0)
            for (size_t k = 0; k < N; ++k)
                H[k] *= std::pow (cd (1.0, 0.0) - std::polar (1.0, -2.0 * kPi * (double) k / (double) N), nz);

        if (m == PhaseMode::Natural)
        {
            // pull the phase towards that of the equivalent analog filters (below ~0.45 Nyquist)
            for (size_t k = 1; k < half; ++k)
            {
                const double f = fs * (double) k / (double) N;
                const double w = naturalWeight (f);
                if (w <= 0.0) { H[N - k] = std::conj (H[k]); continue; }
                cd A (1.0, 0.0);
                for (int i = 0; i < numBands; ++i)
                    if (inSet (bands[i])) A *= bandResponse (bands[i], f);
                if (withTilt && ! tiltMin.empty()) A *= tiltMin[k];
                const double am = std::abs (A), hm = std::abs (H[k]);
                if (am > 1e-9 && hm > 1e-9)
                {
                    const cd ratio = (A / am) * std::conj (H[k] / hm);
                    H[k] *= std::polar (1.0, std::arg (ratio) * w);
                }
                H[N - k] = std::conj (H[k]);
            }
        }
        return H;
    };

    // frequency response (complex) of each channel group on bins 0..N-1
    auto groupSpectrum = [&] (Channel g, bool withDelay)
    {
        if (weissHostFs > 0.0)   // "WhiteNoise": exact complex response of the bilinear bands x the measured x2 resampling chain
        {
            const bool lrStage = (g == Channel::Left || g == Channel::Right);
            const bool dec = lrStage && wnDecimation && weissHostFs < 88200.0;
            std::vector<cd> H (N);
            for (size_t k = 0; k <= half; ++k)
            {
                const double f = fs * (double) k / (double) N;
                auto chain = [&] (double ff)
                {
                    cd A (1.0, 0.0);
                    for (int i = 0; i < numBands; ++i)
                        if (bands[i].on && bandHitsGroup (bands[i], g)) A *= bandResponse (bands[i], ff);
                    return A;
                };
                cd A = chain (f);
                if (lrStage && ! tiltMin.empty()) A *= tiltMin[k];
                if (dec)
                {
                    // The x2 chain is time-varying: the output at f is the band response at f through the
                    // pass band of the half-band filter G, plus the image at fs - f folded back through its
                    // transition band. The flat measurement D0 = G^2 + (1-G)^2 gives G (zero phase).
                    cd D (0.0, 0.0);
                    const double w = 2.0 * kPi * (double) k / (double) N;
                    for (int n = 0; n < kWnDecLength; ++n) D += kWnDec[n] * std::polar (1.0, -w * (double) (n - kWnDecLatency));
                    const double Gp = 0.5 * (1.0 + std::sqrt (std::max (2.0 * D.real() - 1.0, 0.0)));
                    const double Gs = 1.0 - Gp;
                    A = Gp * Gp * A + Gs * Gs * std::conj (chain (fs - f));
                    A *= std::polar (1.0, -w * (double) kWnDecLatency);
                }
                H[k] = (k == 0 || k == half) ? cd (A.real(), 0.0) : A;
                if (k > 0 && k < half) H[N - k] = std::conj (H[k]);
            }
            if (wnExact) return H;
            // magnitude only, then the chosen phase (the decimation delay is not carried: it is part of the phase)
            if (dec)
                for (size_t k = 0; k < N; ++k)
                {
                    const double kk = (k <= half) ? (double) k : (double) k - (double) N;
                    H[k] *= std::polar (1.0, 2.0 * kPi * kk * (double) kWnDecLatency / (double) N);
                }
            int nz = 0;
            if (mode != PhaseMode::Linear)
                for (int i = 0; i < numBands; ++i)
                    if (bands[i].on && bandHitsGroup (bands[i], g) && bands[i].type == BandType::HighPass)
                        nz += std::max (1, bands[i].slopeDbOct / 6);
            std::vector<double> lnMag (N);
            for (size_t k = 0; k <= half; ++k)
            {
                const double w = 2.0 * kPi * (double) std::max (k, (size_t) 1) / (double) N;
                double ln = std::log (std::max (std::abs (H[std::max (k, (size_t) (mode != PhaseMode::Linear ? 1 : 0))]), 1e-300));
                if (mode == PhaseMode::Linear) ln = std::max (ln, std::log (kLinearFloor));
                else ln = std::max (ln - (double) nz * std::log (std::max (2.0 * std::sin (0.5 * w), 1e-300)), std::log (1e-15));
                lnMag[k] = ln;
                if (k > 0 && k < half) lnMag[N - k] = ln;
            }
            std::vector<cd> Ho (N);
            if (mode == PhaseMode::Linear)
                for (size_t k = 0; k < N; ++k) Ho[k] = cd (std::exp (lnMag[k]), 0.0);
            else if (mode == PhaseMode::Hybrid)
            {
                const auto C = minPhaseLog (lnMag);
                const double l2 = std::log2 (std::max (hybridFc, 1.0));
                for (size_t k = 0; k <= half; ++k)
                {
                    const double f = fs * (double) k / (double) N, w = 2.0 * kPi * (double) k / (double) N;
                    double lnm = C[k].real(), ph = C[k].imag();
                    if (nz > 0)
                    {
                        if (k == 0) { Ho[0] = cd (0.0, 0.0); continue; }
                        lnm += (double) nz * std::log (2.0 * std::sin (0.5 * w));
                        ph  += (double) nz * (0.5 * kPi - 0.5 * w);
                    }
                    const double x = (k == 0) ? 0.0 : std::clamp (std::log2 (f) - l2, 0.0, 1.0);
                    const double blend = 0.5 * (1.0 + std::cos (kPi * x));
                    Ho[k] = std::polar (std::exp (lnm), (k == 0 || k == half) ? 0.0 : blend * ph);
                    if (k > 0 && k < half) Ho[N - k] = std::conj (Ho[k]);
                }
            }
            else
            {
                Ho = minPhase (lnMag);
                if (nz > 0)
                    for (size_t k = 0; k < N; ++k)
                        Ho[k] *= std::pow (cd (1.0, 0.0) - std::polar (1.0, -2.0 * kPi * (double) k / (double) N), nz);
            }
            if (withDelay && res.latencySamples > 0)
                for (size_t k = 0; k < N; ++k)
                {
                    const double kk = (k <= half) ? (double) k : (double) k - (double) N;
                    Ho[k] *= std::polar (1.0, -2.0 * kPi * kk * (double) res.latencySamples / (double) N);
                }
            return Ho;
        }
        // Each band may carry its own phase mode (Band::phase); the others follow the global mode. Every subset of
        // bands sharing a mode gets its zero-delay spectrum, the subsets are multiplied, and the common delay of the
        // whole filter (L/2 if anything is linear, the Hybrid latency if anything is hybrid) is applied once.
        const bool lr = (g == Channel::Left || g == Channel::Right);
        std::vector<cd> Htot (N, cd (1.0, 0.0));
        for (int mi = 0; mi < 4; ++mi)
        {
            const auto m = (PhaseMode) mi;
            auto inSet = [&] (const Band& b) { return b.on && bandHitsGroup (b, g) && effectiveMode (b, mode) == m; };
            const bool withTilt = lr && m == mode && tilt.on && std::abs (tilt.db) > 1e-12;
            bool any = withTilt;
            for (int i = 0; i < numBands; ++i) any = any || inSet (bands[i]);
            if (! any) continue;
            const auto Hs = subsetSpectrum (g, m, inSet, withTilt);
            for (size_t k = 0; k < N; ++k) Htot[k] *= Hs[k];
        }
        if (withDelay && res.latencySamples > 0)
            for (size_t k = 0; k < N; ++k)
            {
                const double kk = (k <= half) ? (double) k : (double) k - (double) N;
                Htot[k] *= std::polar (1.0, -2.0 * kPi * kk * (double) res.latencySamples / (double) N);
            }
        return Htot;
    };

    // In Linear (and Hybrid) mode the delay is carried by the L/R stage, or by the M/S stage when it is active.
    const auto HL = groupSpectrum (Channel::Left,  ! res.crossActive);
    const auto HR = groupSpectrum (Channel::Right, ! res.crossActive);
    std::vector<cd> HM, HS;
    if (res.crossActive) { HM = groupSpectrum (Channel::Mid, true); HS = groupSpectrum (Channel::Side, true); }

    // taper window applied to the time-domain result
    auto taper = [&] (size_t n)
    {
        const double pos = (double) n / (double) (L - 1);
        if (partial)                                  // pre-ringing blend: never fade the main lobe (it sits at hybD)
        {
            const double edge = 0.2, leftEdge = std::min (edge, 0.5 * (double) hybD / (double) L);
            if (leftEdge > 1e-6 && pos < leftEdge) { const double t = pos / leftEdge; return 0.5 - 0.5 * std::cos (kPi * t); }
            if (pos > 1.0 - edge) { const double t = (1.0 - pos) / edge; return 0.5 - 0.5 * std::cos (kPi * t); }
            return 1.0;
        }
        if (! wnExact && hybD == L / 2)               // linear: centred IR, fade both ends (WhiteNoise IRs start at once: tail only)
        {
            const double edge = 0.2;
            if (pos < edge)       { const double t = pos / edge;          return 0.5 - 0.5 * std::cos (kPi * t); }
            if (pos > 1.0 - edge) { const double t = (1.0 - pos) / edge;  return 0.5 - 0.5 * std::cos (kPi * t); }
            return 1.0;
        }
        if (! wnExact && hybD > 0)                                // short latency (Hybrid): fade in over half of it, out at the tail
        {
            const double nn = (double) n, ramp = 0.5 * (double) std::max (hybD, 2);
            if (nn < ramp) return 0.5 - 0.5 * std::cos (kPi * nn / ramp);
            if (pos > 0.85) { const double t = (pos - 0.85) / 0.15; return 0.5 + 0.5 * std::cos (kPi * t); }
            return 1.0;
        }
        const double start = 0.85;                                          // minimum phase: fade only the tail
        if (pos > start) { const double t = (pos - start) / (1.0 - start); return 0.5 + 0.5 * std::cos (kPi * t); }
        return 1.0;
    };

    auto emit = [&] (const std::vector<cd>& Hin, std::vector<float>& out)
    {
        std::vector<cd> t = Hin;
        fft.transform (t, true);
        std::vector<double>& od = &out == &res.ll ? res.lld : &out == &res.lr ? res.lrd : &out == &res.rl ? res.rld : res.rrd;
        od.assign ((size_t) L, 0.0);
        for (size_t n = 0; n < (size_t) L; ++n)
        {
            od[n] = t[n].real() / (double) N * taper (n);
            out[n] = (float) od[n];
        }
    };

    if (! res.crossActive)
    {
        emit (HL, res.ll);
        emit (HR, res.rr);
        return res;
    }

    // 2x2 matrix  T^-1 * diag(HM,HS) * T * diag(HL,HR)
    std::vector<cd> LLs (N), LRs (N), RLs (N), RRs (N);
    for (size_t k = 0; k < N; ++k)
    {
        const cd sum  = 0.5 * (HM[k] + HS[k]);
        const cd diff = 0.5 * (HM[k] - HS[k]);
        LLs[k] = sum * HL[k];   LRs[k] = diff * HR[k];
        RLs[k] = diff * HL[k];  RRs[k] = sum * HR[k];
    }
    emit (LLs, res.ll);  emit (LRs, res.lr);
    emit (RLs, res.rl);  emit (RRs, res.rr);
    return res;
}

} // namespace eqd
