// Delta Comp: mastering dynamics chain, no JUCE dependency (tested on its own in tests/dsp_tests.cpp).
//
// Chain (all in double, mono or stereo):
//
//   in ── T transients (round off / accentuate) ─┬─ A upward low level ── B downward low level ── C downward double threshold (RMS / opto)
//       │      ── D downward peak (threshold = C threshold 1 + crest) ──┐
//       │                                                               ├─ + ── auto makeup ── mix ── out gain ── E limiter ── out
//       └─ Density: heavily compressed parallel path (lifts low level) ─┘
//                                                       (dry for the mix is the input itself)
//   M/S end section (before the limiter): side width, and a discreet internal tail reverb on Mid, Side
//   or both, sent mostly when the level is low (follows stage A's detector) to lengthen the tails.
//   Ambiance (ambient retrieval, K-Stereo inspired): the side signal is extracted, pre-delayed past the
//   early reflections, decorrelated, and added back to the side by an upward expander: the lower the
//   level under its threshold, the more the tails come up. Mid is untouched, so it stays mono compatible.
//   Auto mode estimates where the early reflections end (after each clear onset) and sets the pre-delay.
//
// Detection of A, B, C: K-weighted (BS.1770) RMS, in LUFS, thresholds relative to the target loudness.
// D: peak envelope in dBFS. E: look-ahead limiter, optionally oversampled 2/4/8x, true-peak or
// sample-peak detection, channel link for transients and for release separately.
// Latency: the dynamics core (gain FIRs, transient look-ahead, 5 ms max limiter look-ahead, oversampling filters)
// is ~20 ms at 48 kHz. Three long linear-phase stages add to it: the M/S FIR EQ (65536 taps, 704 ms), the tilt FIR
// (16384 taps, 176 ms) and the spectral upward STFT (4096, 85 ms). Params::latMode: 1 = FIXE, they are always in the
// chain (pure delays when unused) and the latency never changes (~990 ms); 0 = AUTO, each is in the chain only while
// switched on, so the latency is only what the engaged stages need (it changes, with a muted crossfade, when one of
// them is switched).
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <chrono>
#include <vector>
#include <complex>

namespace dcomp
{
constexpr int kMaxCh = 2;
constexpr double kPi = 3.14159265358979323846;

inline double dbToLin (double db) { return std::pow (10.0, db / 20.0); }
inline double linToDb (double x)  { return 20.0 * std::log10 (std::max (x, 1e-12)); }
inline double powToLufs (double p) { return -0.691 + 10.0 * std::log10 (std::max (p, 1e-20)); }
inline double lufsToPow (double l) { return std::pow (10.0, (l + 0.691) / 10.0); }

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    double process (double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    void reset() { z1 = z2 = 0; }
    void highpass (double fs, double f, double q = 0.7071)
    {
        const double w = 2 * kPi * f / fs, al = std::sin (w) / (2 * q), cw = std::cos (w), a0 = 1 + al;
        b0 = (1 + cw) / 2 / a0; b1 = -(1 + cw) / a0; b2 = b0; a1 = -2 * cw / a0; a2 = (1 - al) / a0;
    }
    // RBJ cookbook: type 1 = low shelf, 2 = high shelf, 3 = bell
    void eq (int type, double fs, double f, double gainDb, double q)
    {
        const double A = std::pow (10.0, gainDb / 40.0), w = 2 * kPi * f / fs, cw = std::cos (w), sw = std::sin (w);
        double B0, B1, B2, A0, A1, A2;
        if (type == 3)
        {
            const double al = sw / (2 * q);
            B0 = 1 + al * A; B1 = -2 * cw; B2 = 1 - al * A; A0 = 1 + al / A; A1 = -2 * cw; A2 = 1 - al / A;
        }
        else
        {
            const double al = sw / 2 * std::sqrt (2.0), sa = 2 * std::sqrt (A) * al;
            if (type == 1) { B0 = A * ((A + 1) - (A - 1) * cw + sa); B1 = 2 * A * ((A - 1) - (A + 1) * cw); B2 = A * ((A + 1) - (A - 1) * cw - sa);
                             A0 = (A + 1) + (A - 1) * cw + sa; A1 = -2 * ((A - 1) + (A + 1) * cw); A2 = (A + 1) + (A - 1) * cw - sa; }
            else           { B0 = A * ((A + 1) + (A - 1) * cw + sa); B1 = -2 * A * ((A - 1) + (A + 1) * cw); B2 = A * ((A + 1) + (A - 1) * cw - sa);
                             A0 = (A + 1) - (A - 1) * cw + sa; A1 = 2 * ((A - 1) - (A + 1) * cw); A2 = (A + 1) - (A - 1) * cw - sa; }
        }
        b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
    }
    void onePoleHighpass (double fs, double f)
    {
        const double k = std::tan (kPi * f / fs);
        b0 = 1 / (1 + k); b1 = -b0; b2 = 0; a1 = (k - 1) / (k + 1); a2 = 0;
    }
};

// Normalised low-pass prototype poles (left half plane) of the cut-filter families, as in Dune:
// 0 Butterworth, 1 Linkwitz-Riley (two Butterworth of half the order, even orders), 2 critically damped
// (all poles real and equal, -3 dB at the cutoff), 3 Chebyshev 1 dB ripple. A high-pass uses s -> 1/s.
struct Poles   // fixed size: designed on the audio thread when a sidechain setting moves, never allocates
{
    std::array<std::complex<double>, 16> v {}; int n = 0;
    void push_back (std::complex<double> c) { if (n < 16) v[(size_t) n++] = c; }
    const std::complex<double>* begin() const { return v.data(); }
    const std::complex<double>* end() const { return v.data() + n; }
};
inline Poles passPoles (int family, int n)
{
    Poles P; n = std::clamp (n, 1, 16);
    auto butter = [&] (int m) { for (int k = 1; k <= m; ++k) P.push_back (std::polar (1.0, kPi * (double) (2 * k + m - 1) / (double) (2 * m))); };
    if (family == 1 && n >= 2 && n % 2 == 0) { butter (n / 2); butter (n / 2); }
    else if (family == 2)
    {
        const double a = 1.0 / std::sqrt (std::pow (2.0, 1.0 / (double) n) - 1.0);
        for (int k = 0; k < n; ++k) P.push_back ({ -a, 0.0 });
    }
    else if (family == 3)
    {
        const double eps = std::sqrt (std::pow (10.0, 0.1) - 1.0), mu = std::asinh (1.0 / eps) / (double) n;
        for (int k = 1; k <= n; ++k)
        {
            const double th = kPi * (double) (2 * k - 1) / (double) (2 * n);
            P.push_back ({ -std::sinh (mu) * std::sin (th), std::cosh (mu) * std::cos (th) });
        }
    }
    else butter (n);
    return P;
}
// gain of the family at the pass band (Chebyshev of even order: the ripple sits below unity)
inline double passGain (int family, int n) { return family == 3 && n % 2 == 0 ? 1.0 / std::sqrt (std::pow (10.0, 0.1)) : 1.0; }
// natural log of the analog magnitude of a cut filter at x = f / fc (no underflow down to DC)
inline double cutLnMag (int family, int n, bool hp, double x)
{
    const auto P = passPoles (family, n);
    const std::complex<double> s (0.0, std::max (x, 1e-300));
    double ln = std::log (passGain (family, n));
    for (const auto& p : P)
        ln += hp ? std::log (std::abs (s)) - std::log (std::abs (s - 1.0 / p)) : std::log (std::abs (p)) - std::log (std::abs (s - p));
    return ln;
}
inline std::complex<double> cutResp (int family, int n, bool hp, double x)
{
    const auto P = passPoles (family, n);
    const std::complex<double> s (0.0, x);
    std::complex<double> h (passGain (family, n), 0.0);
    for (const auto& p : P) h *= hp ? s / (s - 1.0 / p) : -p / (s - p);
    return h;
}

// Sidechain filter: high-pass and low-pass of any order (6..96 dB/oct) and family (Butterworth, Linkwitz-Riley,
// critically damped, Chebyshev 1 dB), each 2nd-order section matched to the analog magnitude (Vicanek, "Matched
// Second Order Digital Filters", 2016), 1st-order sections matched at DC and at their cutoff. Zero latency: it only
// feeds the detectors, the audio never goes through it.
struct ScFilter
{
    std::array<Biquad, 34> sec; int ns = 0;
    double fHp = -1, fLp = -1; int ord = -1, fam = -1;
    static void matched2 (Biquad& b, double fs, double f, double q, bool hp)
    {
        const double w0 = 2 * kPi * f / fs, z = 1 / (2 * q);
        const double e = std::exp (-z * w0);
        b.a1 = z <= 1 ? -2 * e * std::cos (std::sqrt (1 - z * z) * w0) : -2 * e * std::cosh (std::sqrt (z * z - 1) * w0);
        b.a2 = std::exp (-2 * z * w0);
        const double A0 = (1 + b.a1 + b.a2) * (1 + b.a1 + b.a2), A1 = (1 - b.a1 + b.a2) * (1 - b.a1 + b.a2), A2 = -4 * b.a2;
        const double s2 = std::sin (w0 / 2) * std::sin (w0 / 2), p0 = 1 - s2, p1 = s2, p2 = 4 * p0 * p1;
        if (hp)
        {
            b.b0 = std::sqrt (std::max (0.0, A0 * p0 + A1 * p1 + A2 * p2)) * q / (4 * p1); b.b1 = -2 * b.b0; b.b2 = b.b0;
        }
        else
        {
            const double R1 = (A0 * p0 + A1 * p1 + A2 * p2) * q * q, B0 = A0, B1 = std::max (0.0, (R1 - B0 * p0) / p1);
            b.b0 = 0.5 * (std::sqrt (B0) + std::sqrt (B1)); b.b1 = std::sqrt (B0) - b.b0; b.b2 = 0;
        }
    }
    // one pole matched (impulse invariant), zeros chosen so the magnitude is exact at DC and at the cutoff (-3 dB)
    static void matched1 (Biquad& b, double fs, double f, bool hp)
    {
        const double w0 = 2 * kPi * f / fs, p = std::exp (-w0), ph = std::sin (w0 / 2) * std::sin (w0 / 2);
        const double A2 = (1 - p) * (1 - p) + 4 * p * ph;   // |1 - p e^-jw0|^2
        b.a1 = -p; b.a2 = 0; b.b2 = 0;
        if (hp) { b.b0 = std::sqrt (0.5 * A2 / (4 * ph)); b.b1 = -b.b0; return; }
        const double S = 1 - p, Pr = (S * S - 0.5 * A2) / (4 * ph), d = S * S - 4 * Pr;
        if (d >= 0 && f < 0.45 * fs) { b.b0 = 0.5 * (S + std::sqrt (d)); b.b1 = S - b.b0; }   // past 0.45 fs: exact at DC and Nyquist instead
        else { const double r = 0.5 * fs / f, hn = 1.0 / std::sqrt (1 + r * r), n = (1 + p) * hn; b.b0 = 0.5 * (S + n); b.b1 = 0.5 * (S - n); }
    }
    void design (double fs, double hpF, double lpF, int order, int family = 0)
    {
        order = std::clamp (order, 1, 16); family = std::clamp (family, 0, 3);
        if (hpF == fHp && lpF == fLp && order == ord && family == fam) return;
        const bool topo = (hpF > 0) != (fHp > 0) || (lpF > 0) != (fLp > 0) || order != ord || family != fam;
        fHp = hpF; fLp = lpF; ord = order; fam = family; ns = 0;
        auto add = [&] (double f, bool hp)
        {
            if (f <= 0) return;
            const auto P = passPoles (family, order);
            const int first = ns;
            std::array<double, 16> real {}; size_t nr = 0;
            for (const auto& p : P)
            {
                const double m = std::abs (p), fp = hp ? f / m : f * m;   // section frequency
                if (p.imag() > 1e-9) matched2 (sec[(size_t) ns++], fs, std::min (fp, 0.49 * fs), m / (2 * std::abs (p.real())), hp);
                else if (std::abs (p.imag()) <= 1e-9) real[nr++] = fp;
            }
            // real poles: pairs become one critically damped section (Q 0.5), the last odd one a 1st-order section
            // (a 1st-order section stays exact at DC and Nyquist even with its pole above Nyquist: not clamped)
            size_t i = 0;
            for (; i + 1 < nr; i += 2)
                if (std::abs (real[i] - real[i + 1]) < 1e-9 * real[i] && real[i] < 0.45 * fs) matched2 (sec[(size_t) ns++], fs, real[i], 0.5, hp);
                else { matched1 (sec[(size_t) ns++], fs, real[i], hp); matched1 (sec[(size_t) ns++], fs, real[i + 1], hp); }
            if (i < nr) matched1 (sec[(size_t) ns++], fs, real[i], hp);
            const double g = passGain (family, order);
            if (g != 1.0 && ns > first) { auto& b = sec[(size_t) first]; b.b0 *= g; b.b1 *= g; b.b2 *= g; }
        };
        add (std::min (hpF, 0.45 * fs), true); add (std::min (lpF, 0.49 * fs), false);
        if (topo) for (auto& b : sec) b.reset();
    }
    double process (double x) { for (int i = 0; i < ns; ++i) x = sec[(size_t) i].process (x); return x; }
    void reset() { for (auto& b : sec) b.reset(); }
};

// BS.1770 K-weighting (high shelf + RLB high-pass) for any sample rate. The norm gives the coefficients at 48 kHz;
// re-deriving them by the bilinear transform at another rate moves the response a little (0.03 dB on a 1 kHz
// threshold between 44.1 and 352.8 kHz). Here the prototype parameters are refitted at each rate so the magnitude
// equals the 48 kHz reference from 10 Hz to 20 kHz (within 0.001 dB); at 48 kHz the coefficients are the norm's.
struct KWeighting
{
    Biquad shelf, hp, corr;   // corr: a bell that absorbs what the bilinear warping of the shelf changed (flat at 48 kHz)
    static constexpr int kNP = 9;
    using Vec = std::array<double, kNP>;
    static constexpr double kRef[6] { 1681.974450955533, 3.999843853973347, 0.7071752369554196, 0.4996667741545416, 38.13547087602444, 0.5003270373238773 };
    static void make (const Vec& v, double fs, Biquad& sh, Biquad& h, Biquad& cb)
    {
        const double f0s = kRef[0] * std::exp (v[0]), G = kRef[1] * std::exp (v[1]), Q = kRef[2] * std::exp (v[2]), vbe = kRef[3] * std::exp (v[3]);
        const double f0h = kRef[4] * std::exp (v[4]), Qh = kRef[5] * std::exp (v[5]);
        double K = std::tan (kPi * f0s / fs), Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, vbe);
        double a0 = 1.0 + K / Q + K * K;
        sh.b0 = (Vh + Vb * K / Q + K * K) / a0; sh.b1 = 2.0 * (K * K - Vh) / a0; sh.b2 = (Vh - Vb * K / Q + K * K) / a0;
        sh.a1 = 2.0 * (K * K - 1.0) / a0;        sh.a2 = (1.0 - K / Q + K * K) / a0;
        K = std::tan (kPi * f0h / fs); a0 = 1.0 + K / Qh + K * K;
        h.b0 = 1; h.b1 = -2; h.b2 = 1;
        h.a1 = 2.0 * (K * K - 1.0) / a0; h.a2 = (1.0 - K / Qh + K * K) / a0;
        // correction bell: v[6] gain dB, centre 12 kHz x e^v[7], Q 0.7 x e^v[8]
        if (v[6] == 0.0) { cb = Biquad(); return; }
        cb.eq (3, fs, std::min (12000.0 * std::exp (v[7]), 0.45 * fs), v[6], 0.7 * std::exp (v[8]));
    }
    static double magDb (const Biquad& x, const Biquad& y, const Biquad& w, double f, double fs)
    {
        const std::complex<double> z1 = std::polar (1.0, -2 * kPi * f / fs), z2 = z1 * z1;
        auto r = [&] (const Biquad& b) { return (b.b0 + b.b1 * z1 + b.b2 * z2) / (1.0 + b.a1 * z1 + b.a2 * z2); };
        return 20 * std::log10 (std::abs (r (x) * r (y) * r (w)));
    }
    static Vec fit (double fs)
    {
        if (std::abs (fs - 48000.0) < 1e-6) return {};
        static std::mutex m; static std::vector<std::pair<double, Vec>> cache;
        { std::lock_guard<std::mutex> l (m); for (auto& c : cache) if (c.first == fs) return c.second; }
        constexpr int nF = 160;
        std::array<double, nF> fr {}, tg {};
        Biquad rs, rh, rc; make ({}, 48000.0, rs, rh, rc);
        for (int i = 0; i < nF; ++i) { fr[(size_t) i] = 10.0 * std::pow (2000.0, i / (nF - 1.0)); tg[(size_t) i] = magDb (rs, rh, rc, fr[(size_t) i], 48000.0); }
        auto cost = [&] (const Vec& v)
        {
            Biquad a, b, c; make (v, fs, a, b, c); double e = 0;
            for (int i = 0; i < nF; ++i) { const double d = magDb (a, b, c, fr[(size_t) i], fs) - tg[(size_t) i]; e += d * d; }
            return e;
        };
        // Nelder-Mead, restarted from its best point (deterministic)
        Vec best {}; best[6] = 1e-9; double cb = cost (best);
        for (int round = 0; round < 6; ++round)
        {
            std::array<Vec, kNP + 1> x {}; std::array<double, kNP + 1> c {};
            for (int i = 0; i <= kNP; ++i) { x[(size_t) i] = best; if (i > 0) x[(size_t) i][(size_t) (i - 1)] += (i == 7 ? 0.05 : 0.03); c[(size_t) i] = cost (x[(size_t) i]); }
            for (int it = 0; it < 4000; ++it)
            {
                std::array<int, kNP + 1> o {}; for (int i = 0; i <= kNP; ++i) o[(size_t) i] = i;
                std::sort (o.begin(), o.end(), [&] (int p, int q) { return c[(size_t) p] < c[(size_t) q]; });
                const int bi = o[0], wo = o[kNP], se = o[kNP - 1];
                if (c[(size_t) wo] - c[(size_t) bi] < 1e-24) break;
                Vec cen {};
                for (int i = 0; i < kNP; ++i) for (int k = 0; k < kNP; ++k) cen[(size_t) k] += x[(size_t) o[(size_t) i]][(size_t) k] / kNP;
                auto along = [&] (double t) { Vec r {}; for (int k = 0; k < kNP; ++k) r[(size_t) k] = cen[(size_t) k] + t * (x[(size_t) wo][(size_t) k] - cen[(size_t) k]); return r; };
                auto xr = along (-1.0); const double cr = cost (xr);
                if (cr < c[(size_t) bi]) { auto xe = along (-2.0); const double ce = cost (xe); if (ce < cr) { x[(size_t) wo] = xe; c[(size_t) wo] = ce; } else { x[(size_t) wo] = xr; c[(size_t) wo] = cr; } }
                else if (cr < c[(size_t) se]) { x[(size_t) wo] = xr; c[(size_t) wo] = cr; }
                else
                {
                    auto xc = along (cr < c[(size_t) wo] ? -0.5 : 0.5); const double cc = cost (xc);
                    if (cc < std::min (cr, c[(size_t) wo])) { x[(size_t) wo] = xc; c[(size_t) wo] = cc; }
                    else for (int i = 1; i <= kNP; ++i) { const int j = o[(size_t) i]; for (int k = 0; k < kNP; ++k) x[(size_t) j][(size_t) k] = x[(size_t) bi][(size_t) k] + 0.5 * (x[(size_t) j][(size_t) k] - x[(size_t) bi][(size_t) k]); c[(size_t) j] = cost (x[(size_t) j]); }
                }
            }
            for (int i = 0; i <= kNP; ++i) if (c[(size_t) i] < cb) { cb = c[(size_t) i]; best = x[(size_t) i]; }
        }
        if (! (cb < cost ({}))) best = {};
        { std::lock_guard<std::mutex> l (m); cache.push_back ({ fs, best }); }
        return best;
    }
    void prepare (double fs) { make (fit (fs), fs, shelf, hp, corr); }
    double process (double x) { return corr.process (hp.process (shelf.process (x))); }
    void reset() { shelf.reset(); hp.reset(); corr.reset(); }
};

// 4x interpolated peak estimator (BS.1770-4 annex 2 style), delayed by kDelay base samples.
struct TruePeak
{
    static constexpr int kTaps = 48, kPhase = 4, kPerPhase = kTaps / kPhase;
    static constexpr int kDelay = 6;  // (kTaps - 1) / 2 / 4 = 5.875
    std::array<std::array<double, kPerPhase>, kPhase> h {};
    std::array<double, kPerPhase> hist {};   // hist[k] = x[n - k]
    TruePeak()
    {
        for (int p = 0; p < kPhase; ++p)
        {
            double sum = 0;
            for (int k = 0; k < kPerPhase; ++k)
            {
                const int i = k * kPhase + p;
                const double t = (i - (kTaps - 1) * 0.5) / kPhase;
                const double sinc = std::abs (t) < 1e-12 ? 1.0 : std::sin (kPi * t) / (kPi * t);
                const double w = 0.42 - 0.5 * std::cos (2 * kPi * (i + 0.5) / kTaps) + 0.08 * std::cos (4 * kPi * (i + 0.5) / kTaps);
                h[(size_t) p][(size_t) k] = sinc * w; sum += sinc * w;
            }
            for (auto& c : h[(size_t) p]) c /= sum;
        }
    }
    void reset() { hist.fill (0); }
    double process (double x)
    {
        for (int k = kPerPhase - 1; k > 0; --k) hist[(size_t) k] = hist[(size_t) (k - 1)];
        hist[0] = x;
        double m = 0;
        for (int p = 0; p < kPhase; ++p)
        {
            double acc = 0;
            for (int k = 0; k < kPerPhase; ++k) acc += h[(size_t) p][(size_t) k] * hist[(size_t) k];
            m = std::max (m, std::abs (acc));
        }
        return m;
    }
};

// Fixed-capacity building blocks: allocate in reserve(), change length without allocating.
struct Delay
{
    std::vector<double> buf; int pos = 0, len = 0;
    void reserve (int cap) { buf.assign ((size_t) std::max (1, cap), 0.0); }
    void setLength (int l) { len = std::clamp (l, 0, (int) buf.size()); reset(); }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0); pos = 0; }
    void fill (double v) { std::fill (buf.begin(), buf.end(), v); }
    double process (double x) { if (len == 0) return x; const double y = buf[(size_t) pos]; buf[(size_t) pos] = x; pos = (pos + 1) % len; return y; }
};

struct MinHold   // sliding minimum over the last len samples (monotonic queue)
{
    std::vector<double> val; std::vector<long long> at; int head = 0, tail = 0, cap = 3, len = 1; long long n = 0;
    void reserve (int maxLen) { cap = maxLen + 2; val.assign ((size_t) cap, 1.0); at.assign ((size_t) cap, 0); }
    void setLength (int l) { len = std::clamp (l, 1, cap - 2); reset(); }
    void reset() { head = tail = 0; n = 0; }
    double process (double x)
    {
        while (tail != head && val[(size_t) ((tail - 1 + cap) % cap)] >= x) tail = (tail - 1 + cap) % cap;
        val[(size_t) tail] = x; at[(size_t) tail] = n; tail = (tail + 1) % cap;
        while (at[(size_t) head] <= n - len) head = (head + 1) % cap;
        ++n;
        return val[(size_t) head];
    }
};

struct Box       // moving average over len samples
{
    std::vector<double> buf; int pos = 0, len = 1, sinceExact = 0; double sum = 1;
    void reserve (int maxLen) { buf.assign ((size_t) std::max (1, maxLen), 1.0); }
    void setLength (int l) { len = std::clamp (l, 1, (int) buf.size()); reset(); }
    void reset() { std::fill (buf.begin(), buf.end(), 1.0); sum = len; pos = 0; }
    double process (double x)
    {
        sum += x - buf[(size_t) pos]; buf[(size_t) pos] = x; pos = (pos + 1) % len;
        if (++sinceExact > 8192) { sinceExact = 0; sum = 0; for (int i = 0; i < len; ++i) sum += buf[(size_t) i]; }
        return sum / len;
    }
};

// Linear-phase polyphase oversampler, factor 1/2/4/8. Filter length 16F+1, so up + down = exactly 16 base samples.
// in-place radix-2 complex FFT (inverse scaled by 1/n)
inline void fftInPlace (std::complex<double>* a, int n, bool inv)
{
    for (int i = 1, j = 0; i < n; ++i) { int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) std::swap (a[i], a[j]); }
    for (int len = 2; len <= n; len <<= 1)
    {
        const double ang = (inv ? 2.0 : -2.0) * kPi / len; const std::complex<double> wl (std::cos (ang), std::sin (ang));
        for (int i = 0; i < n; i += len) { std::complex<double> w (1); for (int j = 0; j < len / 2; ++j) { const auto u = a[i + j], v = a[i + j + len / 2] * w; a[i + j] = u + v; a[i + j + len / 2] = u - v; w *= wl; } }
    }
    if (inv) for (int i = 0; i < n; ++i) a[i] /= (double) n;
}

struct PolyStage
{
    // Polyphase interpolator / decimator (Kaiser, 120 dB). P taps per phase are fixed per sample rate, so the round
    // trip up + down is always P base samples (constant latency). Inside that length the filter is set by hand:
    // cutoff (-6 dB point), steepness (transition width) and pre-ringing, from linear phase (symmetric ringing) to
    // minimum phase (no pre-ringing, all of it after), always placed at the same centre.
    static constexpr int kMaxF = 40, kMaxP = 128;
    using cd = std::complex<double>;
    int F = 1, P = 16, N = 1, lo = 0, hi = 1;
    std::vector<double> h, ring; int rpos = 0;
    // transition width range for a given P (Kaiser 120 dB needs 7.8 fs / tw taps per phase)
    static double twMin (double fs, int P) { return 7.8 * fs / (P - 1) * 1.02; }
    static double twMax (double fs, int P) { return std::max (twMin (fs, P), 0.46 * fs); }
    static double tw (double fs, int P, double steep) { return twMax (fs, P) * std::pow (twMin (fs, P) / twMax (fs, P), std::clamp (steep, 0.0, 1.0)); }
    // the high-rate impulse (N = P F + 1 taps, centre P F / 2), normalised to unity DC gain; lo / hi = useful span
    static void design (int F, int P, double fs, double cutHz, double steep, double pre, std::vector<double>& out, int& lo, int& hi, std::vector<cd>& work)
    {
        const int N = P * F + 1, c = P * F / 2; const double Fh = F * fs;
        out.assign ((size_t) N, 0.0);
        if (F <= 1) { out.assign (1, 1.0); lo = 0; hi = 1; return; }
        const double fc = std::min (cutHz, 0.5 * fs) / Fh, w = Fh > 0 ? tw (fs, P, steep) / Fh : 0.1;
        int L = (int) std::ceil (112.0 / (2.285 * 2 * kPi * w)) + 1; L = std::min (L | 1, N);   // N is odd (P even)
        const int hl = (L - 1) / 2; const double beta = 0.1102 * (120.0 - 8.7);
        auto i0 = [] (double x) { double sum = 1, t = 1; for (int k = 1; k < 80; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); sum += t; if (t < 1e-18 * sum) break; } return sum; };
        const double ib = i0 (beta);
        auto proto = [&] (int n) { const double r = (double) n / (hl + 1), sn = n == 0 ? 2 * fc : std::sin (2 * kPi * fc * n) / (kPi * n);
                                   return sn * i0 (beta * std::sqrt (std::max (0.0, 1 - r * r))) / ib; };
        pre = std::clamp (pre, 0.0, 1.0);
        if (pre >= 0.999)
            for (int n = -hl; n <= hl; ++n) out[(size_t) (c + n)] = proto (n);
        else
        {
            int M = 1; while (M < 2 * N) M <<= 1;
            work.assign ((size_t) M, cd (0));
            for (int n = -hl; n <= hl; ++n) work[(size_t) ((n + M) % M)] = proto (n);
            fftInPlace (work.data(), M, false);
            std::vector<double>& lm = logScratch (); lm.resize ((size_t) M);
            for (int k = 0; k < M; ++k) lm[(size_t) k] = std::log (std::max (std::abs (work[(size_t) k]), 1e-9));
            // minimum-phase share a of the magnitude (|H|^a, real cepstrum folded), linear-phase share |H|^(1-a)
            const double a = 1.0 - pre;
            for (int k = 0; k < M; ++k) work[(size_t) k] = a * lm[(size_t) k];
            fftInPlace (work.data(), M, true);
            for (int n = 1; n < M / 2; ++n) work[(size_t) n] *= 2.0;
            for (int n = M / 2 + 1; n < M; ++n) work[(size_t) n] = 0.0;
            fftInPlace (work.data(), M, false);
            for (int k = 0; k < M; ++k) work[(size_t) k] = std::exp (work[(size_t) k] + (1.0 - a) * lm[(size_t) k]);
            fftInPlace (work.data(), M, true);
            const int left = c, right = N - 1 - c;
            for (int n = -left; n <= right; ++n)
            {   // short raised-cosine fades at both ends of the window (truncation of long minimum-phase tails)
                const int fa = std::max (1, left / 8), fb = std::max (1, right / 4);
                const double fl = n < -left + fa ? 0.5 - 0.5 * std::cos (kPi * (n + left) / fa) : 1.0;
                const double fr = n > right - fb ? 0.5 - 0.5 * std::cos (kPi * (right - n) / fb) : 1.0;
                out[(size_t) (c + n)] = work[(size_t) ((n + M) % M)].real() * fl * fr;
            }
        }
        double sum = 0, mx = 0; for (double v : out) { sum += v; mx = std::max (mx, std::abs (v)); }
        for (auto& v : out) v /= sum;
        lo = 0; hi = N; while (lo < N - 1 && std::abs (out[(size_t) lo]) < 1e-11 * mx / std::abs (sum)) ++lo;
        while (hi > lo + 1 && std::abs (out[(size_t) (hi - 1)]) < 1e-11 * mx / std::abs (sum)) --hi;
    }
    static std::vector<double>& logScratch() { static thread_local std::vector<double> v; return v; }
    // runtime: polyphase taps stored per phase, histories in doubled rings written backwards (contiguous dot products)
    std::vector<double> hp; std::array<int, kMaxF> k0 {}, k1 {};
    std::vector<double> xr; int xpos = 0;
    void setTaps (int f, int p, const std::vector<double>& taps, int l, int hgh)
    {
        const bool same = f == F && p == P && ! ring.empty();
        F = std::clamp (f, 1, kMaxF); P = p; N = (int) taps.size(); lo = l; hi = hgh;
        h.assign (taps.begin(), taps.end());
        hp.assign ((size_t) (F * (P + 1)), 0.0);
        for (int ph = 0; ph < F; ++ph)
        {
            k0[(size_t) ph] = std::max (0, (lo - ph + F - 1) / F); k1[(size_t) ph] = std::min (P, (hi - 1 - ph) / F);
            for (int k = 0; k <= P; ++k) if (k * F + ph < N) hp[(size_t) (ph * (P + 1) + k)] = h[(size_t) (k * F + ph)] * F;
        }
        if (! same) { xr.assign ((size_t) (2 * (P + 1)), 0.0); xpos = 0; ring.assign ((size_t) (2 * (P * F + 2 * F)), 0.0); rpos = 0; }
    }
    void reserve (int maxR, int maxP) { h.reserve ((size_t) (maxP * maxR + 1)); hp.reserve ((size_t) (maxR * (maxP + 1))); xr.reserve ((size_t) (2 * (maxP + 1)));
                                        ring.reserve ((size_t) (2 * (maxP * maxR + 2 * maxR))); }   // never allocates afterwards
    void reset() { std::fill (xr.begin(), xr.end(), 0.0); std::fill (ring.begin(), ring.end(), 0.0); xpos = 0; rpos = 0; }
    // four independent accumulators: the multiply-adds overlap instead of waiting on each other
    static double dot (const double* a, const double* b, int from, int to)
    {
        double s0 = 0, s1 = 0, s2 = 0, s3 = 0; int j = from;
        for (; j + 3 < to; j += 4) { s0 += a[j] * b[j]; s1 += a[j + 1] * b[j + 1]; s2 += a[j + 2] * b[j + 2]; s3 += a[j + 3] * b[j + 3]; }
        for (; j < to; ++j) s0 += a[j] * b[j];
        return (s0 + s1) + (s2 + s3);
    }
    void up (double x, double* out)
    {
        const int L = P + 1;
        xpos = (xpos - 1 + L) % L; xr[(size_t) xpos] = xr[(size_t) (xpos + L)] = x;   // xr[xpos + k] = x[i - k]
        const double* xs = xr.data() + xpos;
        for (int ph = 0; ph < F; ++ph)
        {
            const double* hk = hp.data() + ph * L;
            out[ph] = dot (hk, xs, k0[(size_t) ph], k1[(size_t) ph] + 1);
        }
    }
    double down (const double* v)   // v: the F high-rate samples of this base period
    {
        const int L = (int) ring.size() / 2;
        for (int ph = 0; ph < F; ++ph) { rpos = (rpos - 1 + L) % L; ring[(size_t) rpos] = ring[(size_t) (rpos + L)] = v[ph]; }   // ring[rpos + j] = y[n - j]
        // output aligned on the first high-rate sample of the period: newest - (F - 1)
        const double* ys = ring.data() + rpos + (F - 1);
        return dot (h.data(), ys, lo, hi);
    }
};

// Two-stage oversampler: stage A goes to 2x with the filter set by hand (cutoff, slope, pre-ringing: that is the
// one that shapes the sound), stage B goes from 2x to F x with a short fixed filter (flat to 0.55 fs, images
// rejected 120 dB from 1.45 fs). Same result as one long filter at F x, a fraction of the cost. Round trip:
// P (stage A) + kDB base samples, whatever the factor.
struct Oversampler
{
    static constexpr int kMaxF = 40, kMaxP = 128, kDB = 10;
    static constexpr int kNumF = 7; static constexpr int kFactors[kNumF] = { 1, 2, 4, 8, 16, 32, 40 };
    static int index (int f) { for (int i = kNumF - 1; i > 0; --i) if (f >= kFactors[i]) return i; return 0; }
    using cd = std::complex<double>;
    static double tw (double fs, int P, double steep) { return PolyStage::tw (fs, P, steep); }
    static void design (int F, int P, double fs, double cutHz, double steep, double pre, std::vector<double>& out, int& lo, int& hi, std::vector<cd>& work)
    { PolyStage::design (F, P, fs, cutHz, steep, pre, out, lo, hi, work); }
    // stage B: R = F / 2 from 2 fs, N = 2 kDB R + 1 taps (R = 1: a pure delay of kDB / 2 base samples)
    static void designB (int R, double fs, std::vector<double>& out, int& lo, int& hi)
    {
        const int N = 2 * kDB * R + 1, c = kDB * R; out.assign ((size_t) N, 0.0); lo = 0; hi = N;
        if (R <= 1) { out[(size_t) c] = 1.0; lo = c; hi = c + 1; return; }
        const double Fh = 2.0 * fs * R, fc = fs / Fh, beta = 0.1102 * (120.0 - 8.7);
        auto i0 = [] (double x) { double sum = 1, t = 1; for (int k = 1; k < 80; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); sum += t; if (t < 1e-18 * sum) break; } return sum; };
        double sum = 0;
        for (int n = -c; n <= c; ++n)
        {
            const double r = (double) n / (c + 1), sn = n == 0 ? 2 * fc : std::sin (2 * kPi * fc * n) / (kPi * n);
            out[(size_t) (n + c)] = sn * i0 (beta * std::sqrt (std::max (0.0, 1 - r * r))) / i0 (beta); sum += out[(size_t) (n + c)];
        }
        for (auto& v : out) v /= sum;
    }
    PolyStage a, b; int F = 1, R = 1;
    void reserve() { a.reserve (2, kMaxP); b.reserve (kMaxF / 2, 2 * kDB); }
    void setTaps (int f, int p, const std::vector<double>& tapsA, int loA, int hiA, const std::vector<double>& tapsB, int loB, int hiB)
    {
        F = std::max (2, f); R = F / 2;
        a.setTaps (2, p, tapsA, loA, hiA);
        b.setTaps (R, 2 * kDB, tapsB, loB, hiB);
    }
    void reset() { a.reset(); b.reset(); }
    void up (double x, double* out)
    {
        double t[2]; a.up (x, t);
        b.up (t[0], out); b.up (t[1], out + R);
    }
    double down (const double* v)
    {
        double t[2] = { b.down (v), b.down (v + R) };
        return a.down (t);
    }
};

// A base-rate gain stream brought to F x fs: linear interpolation then the band-limiting gain FIR, folded into one
// polyphase kernel of a few taps per phase (same result, far cheaper than filtering at the high rate).
struct GainUp
{
    int F = 1, E = 1; std::vector<double> kq; std::array<double, 2 * 72> hist {}; int pos = 0;
    void prepare (int f, const std::vector<double>& hfir, double init)
    {
        F = f; const int T = (int) hfir.size();   // G[m] = sum_j r[j] K[m - (j + 1) F], K[u] = sum_t h[t] tri ((u - t) / F)
        E = (T + 2 * F) / F + 2; E = std::min (E, 72);
        kq.assign ((size_t) (F * E), 0.0);
        for (int q = 0; q < F; ++q)
            for (int e = 0; e < E; ++e)
            {
                const int u = (e - 1) * F + q; double k = 0;
                for (int t = std::max (0, u - F + 1); t <= std::min (T - 1, u + F - 1); ++t) k += hfir[(size_t) t] * (1.0 - std::abs ((double) (u - t)) / F);
                kq[(size_t) (q * E + e)] = k;
            }
        hist.fill (init); pos = 0;
    }
    // r: this base sample's gain; out: the F high-rate gains of this period
    void process (double r, double* out)
    {
        pos = (pos - 1 + E) % E; hist[(size_t) pos] = hist[(size_t) (pos + E)] = r;   // hist[pos + e] = r[i - e]
        const double* hs = hist.data() + pos;
        for (int q = 0; q < F; ++q)
        {
            const double* k = kq.data() + q * E; double acc = 0;
            for (int e = 0; e < E; ++e) acc += k[e] * hs[e];
            out[q] = acc;
        }
    }
};

// Ambiance side extraction: high-pass, pre-delay (past the early reflections), two allpasses.
struct AmbExtract;
// Small 4-line feedback delay network for discreet tails.
struct TailVerb
{
    std::array<std::vector<double>, 4> line; std::array<int, 4> len {}, pos {}; std::array<double, 4> g {}, lp {};
    std::vector<double> pre; int preW = 0; double preD = 0, damp = 0.5;
    double fs = 48000;
    void prepare (double sampleRate)
    {
        fs = sampleRate;
        const double ms[4] = { 29.7, 37.1, 41.1, 43.7 };
        for (size_t i = 0; i < 4; ++i) { len[i] = (int) std::lround (ms[i] * 0.001 * fs); line[i].assign ((size_t) len[i], 0.0); }
        pre.assign ((size_t) (0.1 * fs) + 2, 0.0);
        damp = std::exp (-2 * kPi * 6000.0 / fs);
        reset();
    }
    void reset() { for (auto& l : line) std::fill (l.begin(), l.end(), 0.0); pos.fill (0); lp.fill (0); std::fill (pre.begin(), pre.end(), 0.0); preW = 0; }
    void setDecay (double t60) { for (size_t i = 0; i < 4; ++i) g[i] = std::pow (10.0, -3.0 * len[i] / (std::max (0.1, t60) * fs)); }
    void setPreDelay (double ms)    // glides one sample at a time
    {
        const double want = std::clamp (ms * 0.001 * fs, 0.0, (double) pre.size() - 2);
        if (std::abs (want - preD) >= 1.0) preD += want > preD ? 1.0 : -1.0;
    }
    void process (double in, double& outA, double& outB)
    {
        const size_t P = pre.size();
        pre[(size_t) preW] = in;
        const double x = pre[((size_t) preW + P - (size_t) preD) % P];
        preW = (int) (((size_t) preW + 1) % P);
        double o[4];
        for (size_t i = 0; i < 4; ++i) { o[i] = line[i][(size_t) pos[i]]; lp[i] = o[i] + damp * (lp[i] - o[i]); }
        // Hadamard mix
        const double a = lp[0] + lp[1], b = lp[0] - lp[1], c = lp[2] + lp[3], d = lp[2] - lp[3];
        const double m[4] = { 0.5 * (a + c), 0.5 * (b + d), 0.5 * (a - c), 0.5 * (b - d) };
        for (size_t i = 0; i < 4; ++i) { line[i][(size_t) pos[i]] = x + g[i] * m[i]; pos[i] = (pos[i] + 1) % len[i]; }
        outA = 0.5 * (o[0] + o[1] - o[2] + o[3]);
        outB = 0.5 * (o[0] - o[1] + o[2] + o[3]);
    }
};

// Linear-phase Kaiser low-pass applied to gain signals (anti-aliasing of the gain modulation):
// stopband at (Nyquist - 20 kHz), -140 dB, so a gain change can never fold anything below 20 kHz.
struct GainFir
{
    std::vector<double> h; int N = 1, half = 0;
    static double i0 (double x) { double s = 1, t = 1; for (int k = 1; k < 60; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; if (t < 1e-18 * s) break; } return s; }
    // Kaiser linear-phase low-pass, 140 dB stopband from fsb, passband to fsb / 4, unity DC gain.
    // half is rounded up to a multiple of 'mult' (oversampled use needs a whole number of base samples).
    void design (double fs, double fsb, int mult = 1)
    {
        const double fp = fsb * 0.25, A = 140.0;
        const double dw = 2 * kPi * (fsb - fp) / fs, beta = 0.1102 * (A - 8.7);
        half = (int) std::ceil ((A - 8.0) / (2.285 * dw) * 0.5);
        half = ((half + mult - 1) / mult) * mult; N = 2 * half + 1;
        h.assign ((size_t) N, 0.0);
        const double fc = 0.5 * (fp + fsb) / fs; double sum = 0;
        for (int i = 0; i < N; ++i)
        {
            const double t = i - half, r = (double) t / half;
            const double sinc = t == 0 ? 2 * fc : std::sin (2 * kPi * fc * t) / (kPi * t);
            h[(size_t) i] = sinc * i0 (beta * std::sqrt (std::max (0.0, 1 - r * r))) / i0 (beta); sum += h[(size_t) i];
        }
        for (auto& v : h) v /= sum;
    }
};
struct FirLine   // one gain stream through a GainFir (doubled ring buffer, contiguous dot product)
{
    std::vector<double> ring; int pos = 0, N = 1;
    void prepare (int n, double init) { N = n; ring.assign ((size_t) (2 * N), init); pos = 0; }
    void reserve (int n) { ring.reserve ((size_t) (2 * n)); }   // then prepare (m <= n) never allocates
    void reset (double init) { std::fill (ring.begin(), ring.end(), init); pos = 0; }
    double process (double x, const std::vector<double>& h)
    {
        ring[(size_t) pos] = ring[(size_t) (pos + N)] = x; pos = (pos + 1) % N;
        const double* w = &ring[(size_t) pos];   // oldest .. newest
        const double* k = h.data();
        double a0 = 0, a1 = 0, a2 = 0, a3 = 0; int i = 0;
        for (; i + 3 < N; i += 4) { a0 += k[i] * w[i]; a1 += k[i + 1] * w[i + 1]; a2 += k[i + 2] * w[i + 2]; a3 += k[i + 3] * w[i + 3]; }
        for (; i < N; ++i) a0 += k[i] * w[i];
        return (a0 + a1) + (a2 + a3);
    }
};

// Schroeder allpass for the ambiance decorrelator.
struct Allpass
{
    std::vector<double> buf; int pos = 0, len = 1; double g = 0.5;
    void prepare (int l, double gain) { len = std::max (1, l); buf.assign ((size_t) len, 0.0); pos = 0; g = gain; }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0); pos = 0; }
    double process (double x) { const double d = buf[(size_t) pos]; const double y = -g * x + d; buf[(size_t) pos] = x + g * y; pos = (pos + 1) % len; return y; }
};

// running maximum over the last n samples (monotonic queue, no allocation once sized)
struct SlidingMax
{
    std::vector<double> v; std::vector<long long> t; int head = 0, tail = 0, cap = 1; long long now = 0; int n = 1;
    void prepare (int len) { n = std::max (1, len); cap = n + 2; v.assign ((size_t) cap, 0.0); t.assign ((size_t) cap, 0); head = tail = 0; now = 0; }
    double process (double x)
    {
        while (tail != head && v[(size_t) ((tail - 1 + cap) % cap)] <= x) tail = (tail - 1 + cap) % cap;
        v[(size_t) tail] = x; t[(size_t) tail] = now; tail = (tail + 1) % cap;
        while (t[(size_t) head] <= now - n) head = (head + 1) % cap;
        ++now;
        return v[(size_t) head];
    }
};

// AMBIENCE RECOVERY (K-STEREO, dec. 2026, v2). Ambience is what the two channels do NOT share: per frequency bin, the
// inter-channel coherence of the smoothed cross-spectrum (Avendano & Jot, "Ambience extraction and synthesis from
// stereo signals", 2002) tells direct sound (coherent, c ~ 1) from room and reverb (diffuse, c low).
// v2: the diffuse part goes back into the SIDE only (the centre, the direct sound, is never touched), weighted towards
// the decays (a bin whose energy rises fast = an attack is left alone, so the room grows behind the notes and the
// transients stay focused), and the result is power matched to the input over ~1 s (equal loudness, no peak jump).
// STFT 2048 points (4096 above 64 kHz), hop 1/4, sqrt-Hann in and out: constant latency of one frame, also when off.
struct AmbienceRecovery
{
    using cd = std::complex<double>;
    int N = 2048, H = 512; double alpha = 0.8, aPow = 0.99;
    std::vector<double> win, inL, inR, accS, outS, dL, dR; int inPos = 0, outPos = 0, dPos = 0;
    std::vector<cd> XL, XR, sLR; std::vector<double> sLL, sRR, sSlow, mask, maskS;
    double pIn = 0, pOut = 0, gain = 1;
    void prepare (double fs)
    {
        N = fs > 64000 ? (fs > 128000 ? 8192 : 4096) : 2048; H = N / 4;
        alpha = std::exp (-(double) H / (0.060 * fs));          // 60 ms smoothing of the spectra
        aPow = std::exp (-1.0 / (1.0 * fs));                    // 1 s power matching
        win.resize ((size_t) N); for (int i = 0; i < N; ++i) win[(size_t) i] = std::sqrt (0.5 - 0.5 * std::cos (2.0 * kPi * i / N));
        for (auto* v : { &inL, &inR, &accS, &dL, &dR }) v->assign ((size_t) N, 0.0);
        outS.assign ((size_t) H, 0.0);
        XL.assign ((size_t) N, cd()); XR.assign ((size_t) N, cd()); sLR.assign ((size_t) N / 2 + 1, cd());
        for (auto* v : { &sLL, &sRR, &sSlow, &mask, &maskS }) v->assign ((size_t) N / 2 + 1, 0.0);
        reset();
    }
    void reset()
    {
        for (auto* v : { &inL, &inR, &accS, &outS, &dL, &dR, &sLL, &sRR, &sSlow, &mask, &maskS }) std::fill (v->begin(), v->end(), 0.0);
        std::fill (sLR.begin(), sLR.end(), cd()); inPos = outPos = dPos = 0; pIn = pOut = 0; gain = 1;
    }
    int latency() const { return N; }
    // one stereo sample in place: output = input delayed by N, plus amount x diffuse side, power matched (amount 0: exact delay)
    void process (double& l, double& r, double amount)
    {
        inL[(size_t) inPos] = l; inR[(size_t) inPos] = r; inPos = (inPos + 1) % N;
        const double dl = dL[(size_t) dPos], dr = dR[(size_t) dPos]; dL[(size_t) dPos] = l; dR[(size_t) dPos] = r; dPos = (dPos + 1) % N;
        const double as = outS[(size_t) outPos];
        if (++outPos == H) { outPos = 0; frame(); }
        if (amount <= 0 && std::abs (gain - 1.0) < 1e-12) { l = dl; r = dr; pIn = pOut = 0; gain = 1; return; }
        const double add = amount * as, ol = dl + add, orr = dr - add;
        pIn  = aPow * pIn  + (1 - aPow) * (dl * dl + dr * dr);
        pOut = aPow * pOut + (1 - aPow) * (ol * ol + orr * orr);
        const double gt = pOut > 1e-24 ? std::sqrt (pIn / pOut) : 1.0;
        gain = std::clamp (gt, 0.25, 1.0);
        l = ol * gain; r = orr * gain;
    }
private:
    void frame()
    {
        for (int i = 0; i < N; ++i) { const size_t k = (size_t) ((inPos + i) % N); XL[(size_t) i] = cd (inL[k] * win[(size_t) i], 0); XR[(size_t) i] = cd (inR[k] * win[(size_t) i], 0); }
        fftInPlace (XL.data(), N, false); fftInPlace (XR.data(), N, false);
        const int K = N / 2;
        for (int k = 0; k <= K; ++k)
        {
            const cd a = XL[(size_t) k], b = XR[(size_t) k];
            const double now = std::norm (a) + std::norm (b);
            sLR[(size_t) k] = alpha * sLR[(size_t) k] + (1 - alpha) * a * std::conj (b);
            sLL[(size_t) k] = alpha * sLL[(size_t) k] + (1 - alpha) * std::norm (a);
            sRR[(size_t) k] = alpha * sRR[(size_t) k] + (1 - alpha) * std::norm (b);
            const double c = std::abs (sLR[(size_t) k]) / std::sqrt (sLL[(size_t) k] * sRR[(size_t) k] + 1e-30);
            // decay weight: 1 while the bin holds or falls, down to 0.25 when it jumps (attack) above its 60 ms average
            const double tail = std::clamp (std::sqrt ((sSlow[(size_t) k] + 1e-30) / (now + 1e-30)), 0.25, 1.0);
            sSlow[(size_t) k] = alpha * sSlow[(size_t) k] + (1 - alpha) * now;
            // mono guard: where the bin is already as wide as it is centred (L/R correlation -> 0), nothing more is added,
            // so the output correlation stays at or above ~0 (mono fold-down safe on very wide recordings)
            const double rho = 2.0 * sLR[(size_t) k].real() / (sLL[(size_t) k] + sRR[(size_t) k] + 1e-30);
            const double guard = std::clamp (rho / 0.25, 0.0, 1.0);
            mask[(size_t) k] = std::clamp (1.0 - c, 0.0, 1.0) * tail * guard;   // 0 for direct sound, towards 1 for diffuse decays
        }
        for (int k = 0; k <= K; ++k)   // smoothed over ~1/6 octave-ish neighbours (no isolated bins = no musical noise)
        {
            const int w = std::max (1, k / 24); double sum = 0; int n = 0;
            for (int j = std::max (0, k - w); j <= std::min (K, k + w); ++j) { sum += mask[(size_t) j]; ++n; }
            maskS[(size_t) k] = sum / n;
        }
        for (int k = 0; k <= K; ++k)   // diffuse side: 0.5 (L - R) x mask, into XL
        {
            XL[(size_t) k] = 0.5 * (XL[(size_t) k] - XR[(size_t) k]) * maskS[(size_t) k];
            if (k > 0 && k < K) XL[(size_t) (N - k)] = std::conj (XL[(size_t) k]);
        }
        XL[0] = XL[0].real(); XL[(size_t) K] = XL[(size_t) K].real();
        fftInPlace (XL.data(), N, true);
        // overlap-add (sqrt-Hann twice at hop N/4 sums to 2), the first H samples are complete
        for (int i = 0; i < N; ++i) accS[(size_t) i] += 0.5 * XL[(size_t) i].real() * win[(size_t) i];
        for (int i = 0; i < H; ++i) outS[(size_t) i] = accS[(size_t) i];
        std::copy (accS.begin() + H, accS.end(), accS.begin()); std::fill (accS.end() - H, accS.end(), 0.0);
    }
};

struct Params
{
    // global
    double target = -14.0;     // LUFS, thresholds of A, B, C are relative to it (LU)
    bool autoGain = false;     // slow automatic makeup towards the target
    double windowMs = 300.0;   // RMS window of A, B, C
    double link = 1.0;         // stereo link of the compressors 0..1
    double knee = 6.0;         // dB
    double density = 0.0;      // 0..1 parallel low-level lift
    double mix = 1.0;          // dry / wet
    double outGainDb = 0.0;    // before the limiter
    // Ambiance (ambient retrieval), placed after stage 1 = A, 2 = B, 3 = C, 4 = D
    bool ambOn = false; double ambiance = 0.5;   // amount 0..1
    double ambThr = -20, ambRatio = 2, ambAtt = 20, ambRel = 400, ambPreMs = 20;
    bool ambAuto = true; int ambStage = 3; double ambTr = 0.5; double kStereo = 0.3; bool kstOn = true;   // kStereo: constant ambience extraction 0..1
    bool trOn = true, msOn = true, tiltOn = true; double tilt = 0.0, tiltPivot = 1000.0; int tiltPos = 1, tiltTarget = 0; bool tiltMin = false;   // tiltPos 0 after the dynamics, 1 after the insert, 2 after the limiter   // tilt dB/oct   // ambTr: transients removed from the lifted ambiance, 0..1

    // T transient shaper (Bittersweet spirit): -1 rounds the attacks off, +1 accentuates them
    double transient = 0.0; double trDurMs = 30.0; int trTarget = 0;   // 0 stereo, 1 mid, 2 side
    // A upward low level
    bool upOn = true;  bool upSpectral = false;  bool upAbs = false;   // upAbs: threshold = upThr as a level, not target + upThr
     double upThr = -14, upRatio = 1.5, upRange = 4, upAtt = 50, upRel = 600;
    // B downward low level (gentle, capped by range)
    bool llOn = false; double llThr = -24, llRatio = 1.5, llRange = 3, llAtt = 30, llRel = 400;
    // C downward, double threshold
    bool dnOn = true;  bool opto = false, variMu = false;
    double thr1 = 0, ratio1 = 1.5, att1 = 30, rel1 = 300;
    double thr2 = 4, ratio2 = 4,   att2 = 10, rel2 = 150;
    bool feedback = false;     // mp mf detector reads the stage OUTPUT (feedback) instead of its input
    int relCurve = 0;          // mp mf release shape: 0 = log (exponential, fast then slow), 1 = linear (constant dB/s), 2 = inverse log (slow then fast)
    bool pkFeedback = false;   // same two choices for the f ff (peak) stage
    int pkRelCurve = 0;
    double character = 0;      // COMP/LIM on the double threshold: 0 = compressor .. 1 = limiter (ratio to infinity, hard knee, faster attack)
    bool scOn = false; double scHp = 80, scLp = 20000; int scSlope = 12;   // sidechain filters on every detector (zero latency, matched)
    double hyst = 0;           // dB: release only starts when the gain has more than this to recover (C and D)
    // D downward peak
    bool pkOn = true;  double crest = 12, pkRatio = 4, pkAtt = 0.5, pkRel = 80, pkThr = -3; bool pkCrest = false;   // threshold dBFS, or seuil 1 + crest
    // M/S end section
    double widthDb = 0.0;          // side gain
    double centreDb = 0.0;         // centre (mid) level, 0.1 dB steps
    int centreFilter = 0;          // 0 = broadband, 1 = low shelf, 2 = high shelf, 3 = bell
    double centreFreq = 1000.0, centreQ = 0.71;
    double sideLowCut = 0.0;       // Hz, 0 = off: the side is high-passed (bass in mono)
    int sideSlope = 12;            // 6 .. 48 dB/oct (Butterworth, exact analog magnitude)
    bool msMin = false;            // M/S filters: linear phase, or minimum phase (one common phase for Mid and Side)
    // Dune options for the filters (defaults = the original behaviour)
    int msPhase = -1;              // M/S: 0 linear, 1 minimum (shared), 2 natural, 3 hybrid; -1 = from msMin
    double msHybFc = 300;          // hybrid crossover
    int sideFamily = 0;            // low cut side: 0 Butterworth, 1 Linkwitz-Riley, 2 critically damped, 3 Chebyshev 1 dB
    int scFamily = 0;              // sidechain filters, same families
    int tiltPhase = -1;            // tilt: 0 linear, 1 minimum, 3 hybrid; -1 = from tiltMin
    double tiltHybFc = 300;
    int tiltShape = 0;             // 0 straight (dB/oct), 1 smooth (Dune)
    int msRes = 2, tiltRes = 0;    // resolution 0..4 (0.35 .. 5.5 s at the M/S standard), read at prepare()
    bool revOn = false; int revTarget = 1;   // 0 = Mid, 1 = Side, 2 = both
    double revSendDb = -24, revDecay = 1.8, revPreMs = 20; bool revPreAuto = true;
    double revDyn = 1.0;           // 0 = constant send, 1 = send only when the level is low (under stage A threshold)
    // E limiter
    bool limOn = true; double ceiling = -1, limRel = 60, lookMs = 2; int os = 1; bool truePeak = true;
    double osCut = 96000, osSteep = 0.85, osPre = 1.0;   // oversampling filter: -6 dB point Hz, steepness 0..1, pre-ringing 1 = linear phase .. 0 = minimum phase
    double linkT = 1.0, linkR = 1.0;
    // latency: 0 = AUTO (long linear-phase stages only in the chain while switched on), 1 = FIXE (always, constant)
    int latMode = 1;
};

struct OutputMeter   // accumulated by the audio thread, taken by the editor
{
    double peak[kMaxCh] {}, tp[kMaxCh] {}, sumSq[kMaxCh] {};
    double inPeak[kMaxCh] {}, inSumSq[kMaxCh] {};
    int n = 0;
};


// What a FirEq does: magnitude per channel (0 = Mid, 1 = Side) as exact analog responses, no cramping up to Nyquist.
// Phase (options as in Dune): 0 linear, 1 minimum (one phase shared by Mid and Side, the stereo image never moves),
// 2 natural (each channel the phase of its analog filter, as an analog M/S EQ), 3 hybrid (shared minimum phase below
// hybFc, linear above 2 x hybFc, raised cosine in log f between: short pre-ringing, exact magnitude).
struct EqSpec
{
    int kind = 0;                                   // 0 = tilt (same on Mid and Side), 1 = M/S end (centre EQ on Mid, low cut on Side)
    double slope = 0, pivot = 1000;                 // tilt, dB/oct through the pivot (flat beyond 20 Hz / 20 kHz)
    int tiltShape = 0;                              // 0 straight line (dB/oct), 1 smooth (Dune: tanh, the ends level off)
    int cType = 0; double cFreq = 1000, cDb = 0, cQ = 0.71;   // centre: 0 none, 1 low shelf, 2 high shelf, 3 bell
    double hpFreq = 0; int hpOrder = 2;             // Side low cut (order x 6 dB/oct), 0 = off
    int hpFamily = 0;                               // 0 Butterworth, 1 Linkwitz-Riley, 2 critically damped, 3 Chebyshev 1 dB
    bool minPhase = false;                          // used when phase < 0 (older callers): false linear, true minimum
    int phase = -1;                                 // 0 linear, 1 minimum, 2 natural, 3 hybrid (-1: from minPhase)
    double hybFc = 300;                             // hybrid crossover, Hz
    int mode() const { return phase >= 0 ? std::clamp (phase, 0, 3) : (minPhase ? 1 : 0); }
    bool operator== (const EqSpec& o) const
    {
        return kind == o.kind && slope == o.slope && pivot == o.pivot && tiltShape == o.tiltShape && cType == o.cType && cFreq == o.cFreq && cDb == o.cDb && cQ == o.cQ
            && hpFreq == o.hpFreq && hpOrder == o.hpOrder && hpFamily == o.hpFamily && mode() == o.mode() && (mode() != 3 || hybFc == o.hybFc);
    }
    bool operator!= (const EqSpec& o) const { return ! (*this == o); }
    static double sq (double x) { return x * x; }
    double tiltDb (double f) const
    {
        if (tiltShape == 1) return slope * 0.5 * std::log2 (1000.0) * std::tanh (std::log2 (std::max (f, 1e-3) / pivot) / 2.2);
        return slope * std::log2 (std::clamp (f, 20.0, 20000.0) / pivot);
    }
    // number of zeros at DC (the low cut), taken out of the magnitude for the minimum-phase designs
    int dcZeros (int ch) const { return kind == 1 && ch == 1 && hpFreq > 0 ? hpOrder : 0; }
    // natural log of the magnitude, no floor (the low cut goes to -inf at DC)
    double lnMag (int ch, double f) const
    {
        const double l10 = std::log (10.0) / 20.0;
        if (kind == 0) return l10 * tiltDb (f);
        if (ch == 0)
        {
            if (cType < 1 || cType > 3 || cDb == 0) return 0;
            const double A = std::pow (10.0, cDb / 40.0), W = std::max (f, 1e-6) / cFreq, W2 = W * W;
            if (cType == 3)
            {   // analog bell (s^2 + s A/Q + 1) / (s^2 + s /(A Q) + 1)
                const double q = cQ;
                return 0.5 * std::log ((sq (1 - W2) + sq (W * A / q)) / (sq (1 - W2) + sq (W / (A * q))));
            }
            const double k = std::sqrt (A) / cQ;
            const double lo = sq (A - W2) + sq (k * W), hi = sq (1 - A * W2) + sq (k * W);
            return 0.5 * std::log (A * A * (cType == 1 ? lo / hi : hi / lo));   // analog RBJ shelves
        }
        if (hpFreq <= 0) return 0;
        if (hpFamily == 0)
        {   // Butterworth in closed form (as before)
            const double x = std::max (f, 1e-300) / hpFreq, ln2n = 2.0 * hpOrder * std::log (x);
            return 0.5 * (ln2n - (ln2n > 0 ? ln2n + std::log1p (std::exp (-ln2n)) : std::log1p (std::exp (ln2n))));
        }
        return cutLnMag (hpFamily, hpOrder, true, f / hpFreq);
    }
    double magDb (int ch, double f) const { return std::max (-240.0, lnMag (ch, f) * 20.0 / std::log (10.0)); }
    // complex analog response (natural phase); the tilt has no analog model: its minimum phase is used
    std::complex<double> resp (int ch, double f) const
    {
        using cd = std::complex<double>;
        if (kind == 0) return 1.0;
        if (ch == 0)
        {
            if (cType < 1 || cType > 3 || cDb == 0) return 1.0;
            const double A = std::pow (10.0, cDb / 40.0), x = f / cFreq, x2 = x * x, q = std::max (cQ, 0.05);
            if (cType == 3) return cd (1.0 - x2, x * A / q) / cd (1.0 - x2, x / (A * q));
            const double r = std::sqrt (A) / q;
            if (cType == 1) return A * cd (A - x2, x * r) / cd (1.0 - A * x2, x * r);
            return A * cd (1.0 - A * x2, x * r) / cd (A - x2, x * r);
        }
        if (hpFreq <= 0) return 1.0;
        return cutResp (hpFamily, hpOrder, true, f / hpFreq);
    }
};

// Long FIR EQ on Mid and Side, built from the exact target magnitude on a dense grid (4N, or 2N past 2^20 taps), run
// as a uniformly partitioned overlap-save convolution in double. Phase: linear (Kaiser window, stop band floor
// -150 dB), minimum (Mid and Side share the minimum phase of their geometric mean, each keeps its exact magnitude, so
// the stereo image never moves; the zeros at DC of the low cut are factored out of the cepstrum and put back exactly,
// as in Dune), natural (each channel its own analog phase), or hybrid (minimum phase in the bass, linear above).
// Constant latency whatever the phase (the minimum-phase responses start at the centre tap); changes crossfade over
// a block, and during playback the design runs on a worker thread (never on the audio thread).
struct FirEq
{
    // block B, P partitions, N = B x P taps (centre (N - 2) / 2); partitions scale with the rate when asked, so the
    // frequency resolution (and the accuracy of a steep low cut) stays the same at 96 / 192 kHz
    int B = 256, P = 64, N = B * P, F = 2 * B, baseP = 64; bool scaleP = false;
    explicit FirEq (int block = 256, int partitions = 64, bool scaleWithRate = false) : B (block), P (partitions), N (block * partitions), F (2 * block), baseP (partitions), scaleP (scaleWithRate) {}
    // explicit size (resolution option), takes effect at the next prepare()
    void configure (int block, int partitions) { B = block; baseP = P = partitions; N = B * P; F = 2 * B; scaleP = false; }
    static int partitionsFor (int base, double rate) { int p = base; while (p * 48000.0 < base * rate * 0.75) p *= 2; return p; }
    // block and partitions for N48 taps at 48 kHz (scaled by the same power of two as the rate), at least `block`
    // samples per partition and at most maxP partitions: the CPU per sample stays bounded at 352.8 kHz
    static void sizeFor (int n48, int block, int maxP, double rate, int& B, int& P)
    {
        const long long n = (long long) n48 * (partitionsFor (64, rate) / 64);
        B = block; while ((long long) B * maxP < n) B *= 2;
        P = (int) std::max (1LL, n / B);
    }
    using cd = std::complex<double>;
    // radix-2 FFT in double; twiddles re-anchored on exact values every 16 steps (error stays at a few ulp at 2^23)
    static void fft (cd* a, int n, bool inv)
    {
        for (int i = 1, j = 0; i < n; ++i) { int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) std::swap (a[i], a[j]); }
        for (int len = 2; len <= n; len <<= 1)
        {
            const double ang = (inv ? 2.0 : -2.0) * kPi / len; const cd wl (std::cos (ang), std::sin (ang));
            const int h = len / 2;
            for (int j0 = 0; j0 < h; j0 += 16)
            {
                const cd w0 (std::cos (ang * j0), std::sin (ang * j0));
                const int j1 = std::min (h, j0 + 16);
                for (int i = 0; i < n; i += len)
                {
                    cd w = w0;
                    for (int j = j0; j < j1; ++j) { const cd u = a[i + j], v = a[i + j + h] * w; a[i + j] = u + v; a[i + j + h] = u - v; w *= wl; }
                }
            }
        }
        if (inv) for (int i = 0; i < n; ++i) a[i] /= (double) n;
    }
    int latency() const { return B + (N - 2) / 2; }
    static int latencyFor (int block, int partitions, double rate, bool scale) { const int p = scale ? partitionsFor (partitions, rate) : partitions; return block + (block * p - 2) / 2; }
    static double targetDb (double f, double slope, double pivot) { EqSpec s; s.slope = slope; s.pivot = pivot; return s.magDb (0, f); }
    // hybrid: pre-ringing span kept before the centre (30 ms for a 300 Hz crossover, scaled as 1 / fc, as in Dune)
    static int hybridPre (double fs, double fc) { return (int) std::lround (fs * 0.030 * 300.0 / std::clamp (fc, 50.0, 2000.0)); }

    struct Scratch { std::vector<cd> big, big2, work; std::vector<double> magM, magS, tapsM, tapsS; };
    double fs = 48000;
    int pos = 0, fdlIdx = 0; bool fading = false;
    std::vector<cd> H[2][2];              // [channel][0 current, 1 next]: P partitions x F bins
    std::vector<cd> fdl[2];               // per channel: P input spectra
    std::vector<double> inPrev[2], inCur[2], outCur[2], outNew[2];
    std::vector<cd> work;                 // audio thread
    Scratch sA;                           // synchronous design
    EqSpec want, cur, next;
    double wantM = 1, wantS = 1, mixM = 1, mixS = 1;
    bool valid[2] { true, true };         // outCur holds the filtered signal (not skipped)
    std::array<std::vector<double>, 2> dly; int dpos = 0;

    void prepare (double sampleRate)
    {
        const bool wasAsync = async; stopWorker(); async = false;   // the worker reads the sizes: never while they change
        fs = sampleRate;
        P = scaleP ? partitionsFor (baseP, fs) : baseP; N = B * P; F = 2 * B;
        for (int k = 0; k < 2; ++k)
        {
            for (int j = 0; j < 2; ++j) { H[k][j].assign ((size_t) (P * F), cd (0)); H[k][j].shrink_to_fit(); }
            fdl[k].assign ((size_t) (P * F), cd (0)); fdl[k].shrink_to_fit();
            inPrev[k].assign ((size_t) B, 0.0); inCur[k].assign ((size_t) B, 0.0); outCur[k].assign ((size_t) B, 0.0); outNew[k].assign ((size_t) B, 0.0);
        }
        work.assign ((size_t) F, cd (0));
        EqSpec flat; flat.kind = want.kind; flat.minPhase = false;
        design (flat, H[0][0], H[1][0], sA); cur = flat; next = flat;
        postSpec = cur;
        { std::lock_guard<std::mutex> lk (mtx); reqPending = false; }
        ready.store (false); readyM.clear(); readyS.clear(); wkM.clear(); wkS.clear();
        sA = Scratch(); sW = Scratch();
        for (auto& d : dly) d.assign ((size_t) latency() + 1, 0.0);
        reset();
        if (wasAsync) setAsync (true);
    }
    void restart() { reset(); mixM = mixS = 0; }   // back in the chain after being skipped: empty, filter fades in
    void reset()
    {
        for (int k = 0; k < 2; ++k)
        {
            std::fill (fdl[k].begin(), fdl[k].end(), cd (0)); std::fill (inPrev[k].begin(), inPrev[k].end(), 0.0);
            std::fill (inCur[k].begin(), inCur[k].end(), 0.0); std::fill (outCur[k].begin(), outCur[k].end(), 0.0);
        }
        pos = 0; fdlIdx = 0; fading = false; dpos = 0;
        for (auto& d : dly) std::fill (d.begin(), d.end(), 0.0);
    }
    void design (const EqSpec& s, std::vector<cd>& HM, std::vector<cd>& HS, Scratch& z) const
    {
        const int M = N <= (1 << 20) ? 4 * N : 2 * N, half = (N - 2) / 2; const double beta = 10.0;
        const int mode = s.mode();
        auto i0 = [] (double x) { double sum = 1, t = 1; for (int k = 1; k < 80; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); sum += t; if (t < 1e-18 * sum) break; } return sum; };
        z.big.resize ((size_t) M); z.big2.resize ((size_t) M); z.work.resize ((size_t) F);
        z.magM.resize ((size_t) (M / 2 + 1)); z.magS.resize ((size_t) (M / 2 + 1));
        HM.resize ((size_t) (P * F)); HS.resize ((size_t) (P * F));
        const bool same = s.kind == 0;
        const int nzM = mode == 0 ? 0 : s.dcZeros (0), nzS = mode == 0 ? 0 : s.dcZeros (1);
        const double lnFloorLin = std::log (3.1622776601683794e-8);   // -150 dB (Dune)
        const double lnFloorMin = std::log (1e-15);
        auto lnD = [&] (int k) { return std::log (std::max (2.0 * std::sin (kPi * k / M), 1e-300)); };   // ln |1 - z^-1| at bin k
        // ln magnitude per channel; for the minimum-phase designs the DC zeros are taken out (remainder is smooth)
        for (int k = 0; k <= M / 2; ++k)
        {
            const double f = k * fs / M, ff = (k == 0 && mode != 0) ? fs / M : std::max (f, 1e-3);
            const int kk = k == 0 ? 1 : k;
            double lm = s.lnMag (0, ff), ls = same ? lm : s.lnMag (1, ff);
            if (mode == 0) { lm = std::max (lm, lnFloorLin); ls = std::max (ls, lnFloorLin); }
            else { lm = std::max (lm - nzM * lnD (kk), lnFloorMin); ls = std::max (ls - nzS * lnD (kk), lnFloorMin); }
            z.magM[(size_t) k] = lm; z.magS[(size_t) k] = ls;
        }
        // complex log of the minimum phase of a log magnitude (real cepstrum, folded); result in z.big
        auto minLog = [&] (auto lnOf)
        {
            for (int k = 0; k <= M / 2; ++k) { const double v = lnOf (k); z.big[(size_t) k] = v; if (k > 0 && k < M / 2) z.big[(size_t) (M - k)] = v; }
            fft (z.big.data(), M, true);
            for (int n = 1; n < M / 2; ++n) z.big[(size_t) n] *= 2.0;
            for (int n = M / 2 + 1; n < M; ++n) z.big[(size_t) n] = 0.0;
            z.big[0] = z.big[0].real(); z.big[(size_t) (M / 2)] = z.big[(size_t) (M / 2)].real();
            fft (z.big.data(), M, false);   // imaginary part = minimum phase
        };
        const double l2fc = std::log2 (std::max (s.hybFc, 1.0));
        std::vector<double> phShared;
        if (mode == 1 || mode == 3)
        {
            minLog ([&] (int k) { return 0.5 * (z.magM[(size_t) k] + z.magS[(size_t) k]); });
            phShared.resize ((size_t) (M / 2 + 1));
            const double a = 0.5 * (nzM + nzS);
            for (int k = 0; k <= M / 2; ++k)
            {
                double ph = z.big[(size_t) k].imag();
                if (k > 0 && k < M / 2) ph += a * (0.5 * kPi - kPi * k / M);   // phase of (1 - z^-1)^a
                if (mode == 3)
                {
                    const double f = k * fs / M, x = k == 0 ? 0.0 : std::clamp (std::log2 (f) - l2fc, 0.0, 1.0);
                    ph *= 0.5 * (1.0 + std::cos (kPi * x));   // share of minimum phase: 1 below fc, 0 above 2 fc
                }
                phShared[(size_t) k] = (k == 0 || k == M / 2) ? 0.0 : ph;
            }
        }
        const double fNyq = fs * 0.5;
        auto natW = [&] (double f) { const double x = f / fNyq; return x <= 0.45 ? 1.0 : x >= 0.95 ? 0.0 : 0.5 * (1.0 + std::cos (kPi * (x - 0.45) / 0.5)); };
        // window: linear phase, Kaiser over the whole length (as before). The other designs keep the Kaiser before
        // the centre (a shared or natural phase is not exactly minimum: its small anticausal part stays), and after
        // it hold the response flat to 85 % of the half length, then fade (the long bass tails are not shortened)
        auto window = [&] (int n)   // n = tap - centre
        {
            const double r = (double) n / (half + 1);
            // linear phase: flat over 85 % of each half, raised-cosine fade at the ends (as Dune): the Kaiser over the
            // whole length shaved the tails of narrow bass bells (60 Hz Q7: 0.13 dB at 1.4 s), now exact
            if (mode == 0) { const double a = std::abs (r); return a < 0.85 ? 1.0 : 0.5 + 0.5 * std::cos (kPi * (a - 0.85) / 0.15); }
            if (n < 0) return i0 (beta * std::sqrt (std::max (0.0, 1 - r * r))) / i0 (beta);
            return r < 0.85 ? 1.0 : 0.5 + 0.5 * std::cos (kPi * (r - 0.85) / 0.15);
        };
        auto oneChannel = [&] (int ch, std::vector<double>& h, std::vector<cd>& Hd)
        {
            const std::vector<double>& mag = ch == 0 ? z.magM : z.magS;
            const int nz = ch == 0 ? nzM : nzS;
            if (mode == 2)
            {   // natural: own minimum phase, pulled to the analog phase below ~0.45 Nyquist
                minLog ([&] (int k) { return mag[(size_t) k]; });
                for (int k = 0; k <= M / 2; ++k)
                {
                    double ph = z.big[(size_t) k].imag();
                    if (k > 0 && k < M / 2) ph += nz * (0.5 * kPi - kPi * k / M);
                    const double f = k * fs / M, w = k == 0 ? 0.0 : natW (f);
                    if (w > 0 && ! same)
                    {
                        const cd A = s.resp (ch, f);
                        if (std::abs (A) > 1e-12) ph += w * std::remainder (std::arg (A) - ph, 2 * kPi);
                    }
                    z.big2[(size_t) k] = cd (0, (k == 0 || k == M / 2) ? 0.0 : ph);
                }
            }
            for (int k = 0; k <= M / 2; ++k)
            {
                double lnm = mag[(size_t) k], ph = 0;
                if (mode != 0)
                {
                    if (nz > 0 && k == 0) { z.big[0] = 0; continue; }
                    lnm += nz * lnD (k);
                    ph = mode == 2 ? z.big2[(size_t) k].imag() : phShared[(size_t) k];
                }
                z.big[(size_t) k] = std::polar (std::exp (lnm), ph);
            }
            for (int k = 1; k < M / 2; ++k) z.big[(size_t) (M - k)] = std::conj (z.big[(size_t) k]);
            z.big[0] = z.big[0].real(); z.big[(size_t) (M / 2)] = z.big[(size_t) (M / 2)].real();
            fft (z.big.data(), M, true);   // impulse (zero phase, or starting at 0 for the minimum-phase designs)
            h.assign ((size_t) N, 0.0);
            for (int n = -half; n <= half; ++n) h[(size_t) (n + half)] = z.big[(size_t) ((n + M) % M)].real() * window (n);
            for (int part = 0; part < P; ++part)
            {
                for (int i = 0; i < F; ++i) z.work[(size_t) i] = i < B ? h[(size_t) (part * B + i)] : 0.0;
                fft (z.work.data(), F, false);
                std::copy (z.work.begin(), z.work.end(), Hd.begin() + part * F);
            }
        };
        if (same) { oneChannel (0, z.tapsM, HM); HS = HM; z.tapsS = z.tapsM; }
        else
        {
            // natural reuses z.big for each channel: Mid first, then Side
            oneChannel (0, z.tapsM, HM);
            oneChannel (1, z.tapsS, HS);
        }
    }
    // tests: design a tilt into the "next" slot and read its taps
    void design (std::vector<cd>& Hd, double slope, double pivot, bool minPhase)
    { EqSpec s; s.slope = slope; s.pivot = pivot; s.minPhase = minPhase; design (s, Hd, H[1][1], sA); }
    const std::vector<double>& lastTaps (int ch = 0) const { return ch == 0 ? sA.tapsM : sA.tapsS; }

    // target 0 = stereo, 1 = Mid only, 2 = Side only (the other part only delayed)
    void setTarget (double slope, double pivot, bool minPhase = false, int target = 0)
    {
        want.kind = 0; want.slope = slope; want.pivot = pivot; want.minPhase = minPhase; want.phase = -1;
        wantM = target != 2 && slope != 0 ? 1.0 : 0.0; wantS = target != 1 && slope != 0 ? 1.0 : 0.0;
    }
    // M/S end: centre EQ on Mid, low cut on Side; an inactive part is only delayed (no convolution)
    void setMS (int cType, double cFreq, double cDb, double cQ, double hpFreq, int hpOrder, bool minPhase)
    {
        want.kind = 1; want.cType = cType; want.cFreq = cFreq; want.cDb = cDb; want.cQ = cQ; want.hpFreq = hpFreq; want.hpOrder = hpOrder; want.minPhase = minPhase; want.phase = -1;
        wantM = cType >= 1 && cType <= 3 && cDb != 0 ? 1.0 : 0.0; wantS = hpFreq > 0 ? 1.0 : 0.0;
    }
    // Dune options, after setTarget / setMS: phase 0..3 (-1 keeps the minPhase choice), hybrid crossover,
    // low cut family, tilt shape
    void setOptions (int phase, double hybFc, int hpFamily = 0, int tiltShape = 0)
    {
        want.phase = phase; want.hybFc = hybFc; want.hpFamily = hpFamily; want.tiltShape = tiltShape;
    }
    void convolve (int c, const std::vector<cd>& Hd, std::vector<double>& out)
    {
        std::fill (work.begin(), work.end(), cd (0));
        for (int part = 0; part < P; ++part)
        {
            const cd* X = &fdl[c][(size_t) (((fdlIdx - part + P) % P) * F)];
            const cd* Hp = &Hd[(size_t) (part * F)];
            for (int i = 0; i < F; ++i) work[(size_t) i] += X[i] * Hp[i];
        }
        fft (work.data(), F, true);
        for (int i = 0; i < B; ++i) out[(size_t) i] = work[(size_t) (B + i)].real();
    }
    void block (int C)
    {
        fdlIdx = (fdlIdx + 1) % P;
        for (int c = 0; c < C; ++c)
        {
            for (int i = 0; i < B; ++i) { work[(size_t) i] = inPrev[c][(size_t) i]; work[(size_t) (B + i)] = inCur[c][(size_t) i]; }
            fft (work.data(), F, false);
            std::copy (work.begin(), work.end(), fdl[c].begin() + fdlIdx * F);
            inPrev[c] = inCur[c];
        }
        const bool anyOn = wantM > 0 || wantS > 0 || mixM > 1e-6 || mixS > 1e-6;
        if (want != cur && anyOn && ! fading)
        {
            if (! async) { design (want, H[0][1], H[1][1], sA); next = want; fading = true; }
            else
            {
                if (ready.load (std::memory_order_acquire))
                {
                    std::swap (H[0][1], readyM); std::swap (H[1][1], readyS); next = rdSpec;
                    ready.store (false, std::memory_order_release); fading = true;
                }
                if (! fading && want != postSpec && mtx.try_lock())
                {
                    rqSpec = want; reqPending = true; postSpec = want;
                    mtx.unlock(); cv.notify_one();
                }
            }
        }
        for (int c = 0; c < C; ++c)
        {
            const bool need = c == 0 ? (wantM > 0 || mixM > 1e-6) : (wantS > 0 || mixS > 1e-6);
            valid[c] = need;
            if (! need) continue;
            convolve (c, H[c][0], outCur[c]);
            if (fading)
            {
                convolve (c, H[c][1], outNew[c]);
                for (int i = 0; i < B; ++i) { const double r = (i + 0.5) / B; outCur[c][(size_t) i] = (1 - r) * outCur[c][(size_t) i] + r * outNew[c][(size_t) i]; }
            }
        }
        if (fading) { std::swap (H[0][0], H[0][1]); std::swap (H[1][0], H[1][1]); cur = next; fading = false; }
    }
    // one sample per channel in, one out (latency() samples later); works on Mid and Side
    void process (double* v, int C)
    {
        double x[2] = { v[0], 0.0 };
        if (C == 2) { x[0] = 0.5 * (v[0] + v[1]); x[1] = 0.5 * (v[0] - v[1]); }
        const int L = (int) dly[0].size();
        double y[2];
        for (int c = 0; c < C; ++c)
        {
            inCur[c][(size_t) pos] = x[c];
            const double dl = dly[(size_t) c][(size_t) ((dpos + 1) % L)];   // input from latency() samples ago
            dly[(size_t) c][(size_t) dpos] = x[c];
            const double mix = c == 0 ? mixM : mixS;
            y[c] = valid[c] && mix > 0 ? dl + mix * (outCur[c][(size_t) pos] - dl) : dl;   // skipped part: exactly the delay
        }
        dpos = (dpos + 1) % L;
        // the mix only rises once the convolution output is there (it is skipped while a part is off)
        if (valid[0] || wantM == 0) mixM = wantM + 0.9995 * (mixM - wantM);
        if (valid[1] || wantS == 0) mixS = wantS + 0.9995 * (mixS - wantS);
        if ((mixM < 1e-7 || ! valid[0]) && wantM == 0) mixM = 0;
        if ((mixS < 1e-7 || ! valid[1]) && wantS == 0) mixS = 0;
        if (C == 2) { v[0] = y[0] + y[1]; v[1] = y[0] - y[1]; } else v[0] = y[0];
        if (++pos == B) { pos = 0; block (C); }
    }

    // ---- background design (realtime playback) ----
    bool async = false;
    std::thread th; std::mutex mtx; std::condition_variable cv; bool quit = false, reqPending = false;
    EqSpec rqSpec, postSpec, rdSpec;
    std::vector<cd> readyM, readyS, wkM, wkS; Scratch sW;
    std::atomic<bool> ready { false };
    void setAsync (bool on)
    {
        if (on == async) return;
        if (on && ! th.joinable())
        {
            quit = false;
            th = std::thread ([this]
            {
                for (;;)
                {
                    EqSpec s;
                    {
                        std::unique_lock<std::mutex> lk (mtx);
                        cv.wait (lk, [this] { return quit || reqPending; });
                        if (quit) return;
                        s = rqSpec; reqPending = false;
                    }
                    design (s, wkM, wkS, sW);
                    while (ready.load (std::memory_order_acquire))   // previous result not yet taken
                    {
                        { std::lock_guard<std::mutex> lk (mtx); if (quit) return; }
                        std::this_thread::sleep_for (std::chrono::milliseconds (1));
                    }
                    std::swap (readyM, wkM); std::swap (readyS, wkS); rdSpec = s;
                    ready.store (true, std::memory_order_release);
                }
            });
        }
        postSpec = cur;
        async = on;
    }
    FirEq (const FirEq&) = delete;
    FirEq& operator= (const FirEq&) = delete;
    void stopWorker()
    {
        if (th.joinable()) { { std::lock_guard<std::mutex> lk (mtx); quit = true; } cv.notify_one(); th.join(); }
        quit = false;
    }
    ~FirEq() { stopWorker(); }
};
using TiltEq = FirEq;

// Spectral upward (pp): the signal is split in 30 third-octave bands (25 Hz .. 20 kHz) by an STFT (sqrt-Hann,
// 75 % overlap, N = 4096 at 48 kHz, scaled with the rate). Each band has its own level detector, so a quiet
// instrument (cellos under the brass) is lifted even while the overall RMS stays high. Gains are linked L/R,
// smoothed in time (attack/release) and interpolated in log-frequency across bins, so the filter stays short
// and smooth (no ringing, no smearing). With all gains at 0 dB it is an exact delay of N samples.
struct SpectralUp
{
    using cd = std::complex<double>;
    static constexpr int kBands = 30;
    int N = 4096, hop = 1024, pos = 0, ip = 0;
    double fs = 48000;
    std::vector<double> win, inRing[2], outBuf[2], acc[2];
    std::vector<cd> z;
    std::vector<int> binLo; std::vector<double> binFr;      // per bin: lower band index + fraction (log f)
    std::vector<int> bandOf;                                // per bin: detector band (-1 = none)
    std::array<double, kBands> gDb {}, lvl {}; std::array<int, kBands> used {};
    std::vector<double> gLin;
    double maxGain = 0;
    static int sizeFor (double rate) { int n = 4096; while (n * 48000.0 < rate * 4096.0 * 0.75 && n < 65536) n *= 2; return n; }
    int latency() const { return N; }
    void prepare (double rate)
    {
        fs = rate; N = sizeFor (fs); hop = N / 4;
        win.resize ((size_t) N);
        for (int n = 0; n < N; ++n) win[(size_t) n] = std::sqrt (0.5 - 0.5 * std::cos (2.0 * kPi * n / N));
        for (int c = 0; c < 2; ++c) { inRing[c].assign ((size_t) N, 0.0); outBuf[c].assign ((size_t) hop, 0.0); acc[c].assign ((size_t) N, 0.0); }
        z.assign ((size_t) N, cd (0)); gLin.assign ((size_t) (N / 2 + 1), 1.0);
        bandOf.assign ((size_t) (N / 2 + 1), -1); used.fill (0);
        for (int k = 1; k < N / 2; ++k)
        {
            const double f = k * fs / N;
            if (f < 22.0 || f > 22400.0) continue;
            const int b = std::clamp ((int) std::floor (3.0 * std::log2 (f / 25.0) + 0.5), 0, kBands - 1);
            bandOf[(size_t) k] = b; used[(size_t) b]++;
        }
        // interpolation between populated band centres, in log-frequency
        std::vector<int> pop; for (int b = 0; b < kBands; ++b) if (used[(size_t) b]) pop.push_back (b);
        binLo.assign ((size_t) (N / 2 + 1), 0); hiOf.assign ((size_t) (N / 2 + 1), 0); binFr.assign ((size_t) (N / 2 + 1), 0.0);
        for (int k = 0; k <= N / 2; ++k)
        {
            const double pb = k == 0 ? -10.0 : 3.0 * std::log2 (std::max (k * fs / N, 1.0) / 25.0);   // band position
            int lo = pop.front(), hi = pop.front(); double fr = 0;
            if (pb >= pop.back()) { lo = hi = pop.back(); }
            else if (pb > pop.front())
                for (size_t i = 0; i + 1 < pop.size(); ++i)
                    if (pb <= pop[i + 1]) { lo = pop[i]; hi = pop[i + 1]; fr = (pb - lo) / (double) (hi - lo); break; }
            // flat over the middle of each band, smooth (raised cosine) across the band edges only
            const double t = std::clamp ((fr - 0.25) / 0.5, 0.0, 1.0);
            binLo[(size_t) k] = lo; binFr[(size_t) k] = hi == lo ? 0.0 : t * t * (3.0 - 2.0 * t);
            hiOf[(size_t) k] = hi;
        }
        reset();
    }
    std::vector<int> hiOf;
    void reset()
    {
        for (int c = 0; c < 2; ++c) { std::fill (inRing[c].begin(), inRing[c].end(), 0.0); std::fill (outBuf[c].begin(), outBuf[c].end(), 0.0); std::fill (acc[c].begin(), acc[c].end(), 0.0); }
        gDb.fill (0); lvl.fill (-200); pos = 0; ip = 0; maxGain = 0;
    }
    // curve: band level (LUFS-like) -> wanted gain dB. mix: 0 = dry .. 1 = full effect
    template <typename Curve>
    void frame (int C, Curve&& curve, double att, double rel, double mix)
    {
        for (int n = 0; n < N; ++n)
        {
            const size_t r = (size_t) ((ip + n) % N);   // oldest first
            z[(size_t) n] = cd (inRing[0][r] * win[(size_t) n], C == 2 ? inRing[1][r] * win[(size_t) n] : 0.0);
        }
        TiltEq::fft (z.data(), N, false);
        std::array<double, kBands> pw {};
        const double norm = (C == 1 ? 4.0 : 2.0) / ((double) N * (N * 0.5));     // one-sided, Parseval, window power N/2 (mono counted twice, as LUFS)
        for (int k = 1; k < N / 2; ++k)
        {
            const int b = bandOf[(size_t) k]; if (b < 0) continue;
            const double e = 0.5 * (std::norm (z[(size_t) k]) + std::norm (z[(size_t) (N - k)]));   // |X|^2 + |Y|^2
            pw[(size_t) b] += e * norm;
        }
        const double ca = std::exp (-hop / (std::max (att, 0.1) * 0.001 * fs)), cr = std::exp (-hop / (std::max (rel, 1.0) * 0.001 * fs));
        maxGain = 0;
        for (int b = 0; b < kBands; ++b)
        {
            if (! used[(size_t) b]) continue;
            lvl[(size_t) b] = -0.691 + 10.0 * std::log10 (pw[(size_t) b] + 1e-30);
            const double gt = curve (lvl[(size_t) b]);
            gDb[(size_t) b] = gt + (gt < gDb[(size_t) b] ? ca : cr) * (gDb[(size_t) b] - gt);
            maxGain = std::max (maxGain, gDb[(size_t) b]);
        }
        for (int k = 0; k <= N / 2; ++k)
        {
            const double fr = binFr[(size_t) k];
            const double g = (1.0 - fr) * gDb[(size_t) binLo[(size_t) k]] + fr * gDb[(size_t) hiOf[(size_t) k]];
            gLin[(size_t) k] = 1.0 + mix * (std::pow (10.0, g / 20.0) - 1.0);
        }
        for (int k = 0; k < N; ++k) z[(size_t) k] *= gLin[(size_t) (k <= N / 2 ? k : N - k)];
        TiltEq::fft (z.data(), N, true);
        for (int c = 0; c < C; ++c)
        {
            auto& a = acc[c];
            for (int n = 0; n < N; ++n) a[(size_t) n] += 0.5 * win[(size_t) n] * (c == 0 ? z[(size_t) n].real() : z[(size_t) n].imag());
            std::copy (a.begin(), a.begin() + hop, outBuf[c].begin());
            std::copy (a.begin() + hop, a.end(), a.begin()); std::fill (a.end() - hop, a.end(), 0.0);
        }
    }
    // one sample per channel in, out N samples later. Returns true when a frame is due (call frame()).
    void push (double* v, int C)
    {
        for (int c = 0; c < C; ++c) { inRing[c][(size_t) ip] = v[c]; v[c] = outBuf[c][(size_t) pos]; }
        ip = (ip + 1) % N;
    }
    bool due() { if (++pos == hop) { pos = 0; return true; } return false; }
};

class Engine
{
public:
    static constexpr double kMaxLookMs = 5.0;
    static constexpr double kSilenceLufs = -100.0;   // upward gain fades out between -90 and -100 LUFS

    // realtime playback: heavy filter redesigns (tilt) run on a worker thread; offline/tests stay synchronous
    void setRealtime (bool on) { tiltEq.setAsync (on); msEq.setAsync (on); }
    // filter resolution (0..4), applied by the next prepare()
    void setResolution (int ms, int tilt) { resMs = ms; resTilt = tilt; }
    int resMs = 2, resTilt = 0;
    void prepare (double sampleRate, int numChannels)
    {
        fs = sampleRate; nch = std::clamp (numChannels, 1, kMaxCh);
        lookMax = std::max (1, (int) std::lround (kMaxLookMs * 0.001 * fs));
        // Alias-free budget: a gain with bandwidth B shifts the audio by at most B. Up to three gain
        // modulations follow each other on the way out (dynamics, reverb send, 1x limiter), so each one is
        // band-limited to a third of (fs/2 - 20 kHz): nothing can fold back below 20 kHz.
        gfir.design (fs, std::clamp ((fs * 0.5 - 20000.0) / 3.0, 300.0, 8000.0));
        const int hf = gfir.half;
        // oversampled limiter: its gain only has to stay below (F - 1) fs / 2 (the rest is removed when coming down)
        for (auto& o : os) o.reserve();
        for (auto& o : dynOs) o.reserve();
        dynOsE.reserve();
        osTaps.reserve ((size_t) (2 * Oversampler::kMaxP + 1)); osTapsB.reserve ((size_t) (Oversampler::kDB * Oversampler::kMaxF + 1)); osWork.reserve (16384);
        int tailOs = 0, nMax = gfir.N, hoMax = 0, hlMax = 0;
        for (int k = 1; k < Oversampler::kNumF; ++k)
        {
            const int F = Oversampler::kFactors[k];
            gfirOs[(size_t) k].design (F * fs, (F - 1) * fs * 0.5, F);
            hlMax = std::max (hlMax, gfirOs[(size_t) k].half / F);
            nMax = std::max (nMax, gfirOs[(size_t) k].N); hoMax = std::max (hoMax, 2 * gfirOs[(size_t) k].half);
        }
        // oversampling filter taps per phase: as long as allowed (128), but the oversampled dynamics path must fit
        // inside the 1x gain FIR delay (hf), so the latency never depends on the factor
        osP = std::clamp (hf - 2 - hlMax - Oversampler::kDB, 8, Oversampler::kMaxP); osP -= osP & 1;
        osDelay = osP + Oversampler::kDB;
        for (int k = 1; k < Oversampler::kNumF; ++k) tailOs = std::max (tailOs, osDelay + 2 * gfirOs[(size_t) k].half / Oversampler::kFactors[k]);
        limTail = std::max (TruePeak::kDelay + 2 * hf, tailOs);
        specUp.prepare (fs);
        ambRec.prepare (fs);
        latCore = hf + (hf + (int) std::round (0.003 * fs)) + lookMax + limTail + ambRec.latency();   // transient look-ahead 3 ms (was 1 ms)
        {   // resolution (Dune): taps at 48 kHz 16384 x 2^r, scaled with the rate so the precision is the same up to
            // 352.8 kHz; M/S standard (r = 2) = 65536 taps, tilt default (r = 0) = 16384 taps, as before at 48 kHz
            int b, pp;
            FirEq::sizeFor (16384 << std::clamp (resMs, 0, 4), 1024, 128, fs, b, pp); msEq.configure (b, pp);
            FirEq::sizeFor (16384 << std::clamp (resTilt, 0, 4), 256, 64, fs, b, pp); tiltEq.configure (b, pp);
        }
        tiltEq.prepare (fs); msEq.prepare (fs); trEndFir.prepare (gfir.N, 0.0); trMax.prepare ((int) std::lround (0.012 * fs));
        latTilt = tiltEq.latency(); latMs = msEq.latency(); latSpec = specUp.latency();
        latencySamples = latCore + latTilt + latMs + latSpec;   // the most it can be (FIXE)
        for (int c = 0; c < kMaxCh; ++c)
        {
            for (auto& k : kw[(size_t) c]) k.prepare (fs);
            wetKw[(size_t) c].prepare (fs); outKw[(size_t) c].prepare (fs); inKw[(size_t) c].prepare (fs);
            limDelay[(size_t) c].reserve ((lookMax + 1) * Oversampler::kMaxF + 2 * hf + hoMax + 16);
            xDelay[(size_t) c].reserve (hf + 1); xDelay[(size_t) c].setLength (hf);
            dynXDelay[(size_t) c].reserve (hf + 1); dynGDelay[(size_t) c].reserve (hf + 16); dynTDelay[(size_t) c].reserve (hf + 16); dynADelay[(size_t) c].reserve (hf + 16);
            for (auto* g : { &dynGm[(size_t) c], &dynGt[(size_t) c], &dynGa[(size_t) c] }) g->kq.reserve (72 * Oversampler::kMaxF);
           
            firMain[(size_t) c].prepare (gfir.N, 1.0); firAmbC[(size_t) c].prepare (gfir.N, 0.0); firTr[(size_t) c].prepare (gfir.N, 0.0);
            trLook = (int) std::round (0.003 * fs); trEndDelay[(size_t) c].reserve (hf + trLook + 1); trEndDelay[(size_t) c].setLength (hf + trLook);
            limFir[(size_t) c].reserve (nMax); limFir[(size_t) c].prepare (gfir.N, 1.0);
            spDelay[(size_t) c].reserve (TruePeak::kDelay + 1); spDelay[(size_t) c].setLength (TruePeak::kDelay);
            hold[(size_t) c].reserve ((lookMax + 2) * Oversampler::kMaxF + 2 * hf + hoMax);
            box[(size_t) c].reserve ((lookMax + 2) * Oversampler::kMaxF);
            pad[(size_t) c].reserve (latencySamples + 2);
        }
        firRev.prepare (gfir.N, 0.0);
        ambHp.highpass (fs, 150.0); ambHpA.highpass (fs, 150.0); kstHp.highpass (fs, 150.0);
        ambRingA.assign ((size_t) (0.1 * fs) + 4, 0.0); ambRingG.assign (ambRingA.size(), 1.0); ambRingT.assign (ambRingA.size(), 0.0);
        insRing[0].assign ((size_t) (2 * fs) + 8, 0.0); insRing[1].assign (insRing[0].size(), 0.0); insW = 0;
        laAmb = std::round (0.002 * fs); cAmbDuck = std::exp (-1.0 / (0.06 * fs));
        ap1A.prepare ((int) std::lround (0.0053 * fs), 0.6); ap2A.prepare ((int) std::lround (0.0079 * fs), 0.55);
        ambRing.assign ((size_t) (0.1 * fs) + 4, 0.0); ambW = 0; ambD = (double) std::lround (0.02 * fs);
        ambKw.prepare (fs); verb.prepare (fs);
        frameLen = std::max (1, (int) std::lround (0.001 * fs));
        ap1.prepare ((int) std::lround (0.0053 * fs), 0.6); ap2.prepare ((int) std::lround (0.0079 * fs), 0.55);
        blockLen = std::max (1, (int) std::lround (0.1 * fs));
        curOs = -1; curLook = -1; rcState = 0; rcGain = 1.0; rcStep = 1.0 / std::max (1.0, 0.01 * fs);
        setParams (p);
        reset();
    }

    void reset()
    {
        erMs = 20; meterEr.store (20); backAvg = -100; sinceOnset = 100000; recLeft = 0; frameAcc = 0; frameCount = 0;
        pkRms = 0; pkRmsDb = -100; specUp.reset(); msEq.reset();
        rcState = 0; rcGain = 1.0; if (curOs >= 0) { configureLimiter(); curTiltPos = p.tiltPos; }
        applyStages (wantStages);
        for (size_t c = 0; c < (size_t) kMaxCh; ++c)
        {
            for (auto& k : kw[c]) k.reset();
            wetKw[c].reset(); outKw[c].reset(); inKw[c].reset(); spDelay[c].reset(); tpLim[c].reset(); tpMeter[c].reset(); pad[c].reset();
            os[c].reset(); limDelay[c].reset(); hold[c].reset(); box[c].reset(); limEnv[c] = 1;
            for (auto& r : rms[c]) r = 1e-10;
            pkEnv[c] = 0; pkRms = 0;
            gA[c] = gB[c] = gC1[c] = gC2[c] = gD[c] = gDen[c] = 0; relC1[c] = relC2[c] = relD[c] = false; optoMem[c] = 0;
        }
        trEndFir.reset (0.0);
        for (size_t c = 0; c < (size_t) kMaxCh; ++c) { xDelay[c].reset(); trEndDelay[c].reset(); firMain[c].reset (1.0); firAmbC[c].reset (0.0); firTr[c].reset (0.0); limFir[c].reset (1.0); }
        firRev.reset (0.0); ambHpA.reset(); ap1A.reset(); ap2A.reset(); std::fill (ambRingA.begin(), ambRingA.end(), 0.0); std::fill (ambRingG.begin(), ambRingG.end(), 1.0); std::fill (ambRingT.begin(), ambRingT.end(), 0.0); for (auto& v : insRing) std::fill (v.begin(), v.end(), 0.0); ambDuck = 0; ambWA = 0;
        ambHp.reset(); kstHp.reset(); ambRec.reset(); std::fill (ambRing.begin(), ambRing.end(), 0.0); ap1.reset(); ap2.reset(); ambKw.reset(); verb.reset(); lvlA = -100;
        ambRms = 1e-10; gAmb = 0; frameAcc = 0; frameCount = 0; frameIdx = 0; recLeft = 0; sinceOnset = 100000;
        frames.fill (-120); erMs = 20; meterEr.store ((float) erMs);
        wetLoud = lufsToPow (p.target); makeupDb = 0;
        mixS = std::clamp (p.mix, 0.0, 1.0); outS = dbToLin (p.outGainDb); denS = p.density; ambS = p.ambiance; kstS = p.kstOn ? p.kStereo : 0.0; trS = p.trOn ? p.transient : 0.0; trFast = trSlow = 0; trG = 0; eFast = eSlow = 0; eG = 0; eG1 = 0;
        acc = {};
        resetLoudness();
    }

    void resetLoudness()
    {
        hopAcc = 0; hopCount = 0; hopIdx = 0; hopFill = 0; hops.fill (0);
        histPow.fill (0); histN.fill (0);
        meterM.store (-100); meterS.store (-100); meterI.store (-100);
    }

    void setParams (const Params& np)
    {
        p = np;
        auto co = [this] (double ms) { return std::exp (-1.0 / (std::max (ms, 0.01) * 0.001 * fs)); };
        cWin = co (p.windowMs); cPkRms = co (300.0);
        cAa = co (p.upAtt); cAr = co (p.upRel); cBa = co (p.llAtt); cBr = co (p.llRel);
        cC1a = co (p.att1 * (1.0 - 0.9 * charK())); cC1r = co (p.rel1); cC2a = co (p.att2 * (1.0 - 0.9 * charK())); cC2r = co (p.rel2);
        {   // sidechain filters (Butterworth, magnitude matched to the analog response: no cramping near Nyquist)
            const int ord = std::clamp (p.scSlope / 6, 1, 16);
            for (auto& f : scFilt) { f.design (fs, p.scOn && p.scHp > 0 ? p.scHp : 0.0, p.scOn && p.scLp < 0.45 * fs && p.scLp < 20000 ? p.scLp : 0.0, ord, p.scFamily); }
        }
        cDa = co (p.pkAtt); cDr = co (p.pkRel); cPkDet = co (5.0);
        cDenA = co (3.0); cDenR = co (120.0);
        cOptoUp = co (400.0); cOptoDn = co (3000.0);
        cTrFa = co (1.0); cTrFr = co (p.trDurMs); cTrSa = co (p.trDurMs * 1.2); cTrSr = 0; cTrG = co (2.0);
        cEFa = co (1.0); cEFr = co (p.trDurMs); cESa = co (2.0 * p.trDurMs); cEG = co (1.0);
        cRevSend = co (150.0); cFast = co (50.0);
        cAmbA = co (p.ambAtt); cAmbR = co (p.ambRel); cAmbWin = co (50.0);
        verb.setDecay (p.revDecay);
        // M/S filters: exact analog magnitude FIR (as Dune), only active parts are convolved
        {
            const bool fOn = p.msOn && p.centreFilter >= 1 && p.centreFilter <= 3;
            msEq.setMS (fOn ? p.centreFilter : 0, std::clamp (p.centreFreq, 10.0, 0.49 * fs), p.centreDb, std::clamp (p.centreQ, 0.1, 20.0),
                        p.msOn && p.sideLowCut > 0 ? std::clamp (p.sideLowCut, 5.0, 0.45 * fs) : 0.0, std::clamp (p.sideSlope / 6, 1, 16), p.msMin);
            msEq.setOptions (p.msPhase, p.msHybFc, p.sideFamily, 0);
        }
        cLoud = co (8000.0); cMakeup = co (1500.0); cSmooth = co (20.0);
        // oversampling factor, kept under ~2 MHz (40x at 48 kHz, 16x at 96 kHz, 4x at 384 kHz)
        int f = Oversampler::kFactors[Oversampler::index (p.os)];
        while (f > 1 && f * fs > 1.93e6) f = Oversampler::kFactors[Oversampler::index (f) - 1];
        cLimRel = std::exp (-1.0 / (std::max (p.limRel, 0.1) * 0.001 * fs * f));
        ceiling = dbToLin (std::min (0.0, p.ceiling));
        wantOs = f;
        wantLook = std::clamp ((int) std::lround (p.lookMs * 0.001 * fs), 1, lookMax);
        wantStages = stagesFor (p);
    }

    // long linear-phase stages in the chain: all of them in FIXE, only the switched-on ones in AUTO
    enum { kStSpec = 1, kStMs = 2, kStTilt = 4, kStAll = 7 };
    static int stagesFor (const Params& q)
    {
        if (q.latMode != 0) return kStAll;
        int m = 0;
        if (q.upOn && q.upSpectral) m |= kStSpec;
        if (q.msOn && ((q.centreFilter >= 1 && q.centreFilter <= 3) || q.sideLowCut > 0)) m |= kStMs;
        if (q.tiltOn) m |= kStTilt;
        return m;
    }
    int stages() const { return curStages; }

    int latency() const { return latencySamples; }
    const Params& params() const { return p; }

    // ---- static curves (dB), exposed for tests and the display
    double shape (double over, double kneeScale = 1.0) const
    {
        const double k = std::max (0.0, kneeScale * p.knee * (p.opto ? 1.5 : p.variMu ? 2.0 : 1.0));
        if (k <= 0) return std::max (0.0, over);
        if (over <= -k * 0.5) return 0.0;
        if (over >= k * 0.5) return over;
        const double t = over + k * 0.5; return t * t / (2 * k);
    }
    double upThrAbs() const { return p.upAbs ? p.upThr : p.target + p.upThr; }
    double curveA (double L) const
    {
        if (p.upSpectral || ! p.upOn || p.upRange <= 0 || p.upRatio <= 1) return 0;
        double up = (1.0 - 1.0 / p.upRatio) * shape (upThrAbs() - L);
        up = p.upRange * std::tanh (up / p.upRange);
        return up * std::clamp ((L - kSilenceLufs) / 10.0, 0.0, 1.0);
    }
    // spectral pp: one third-octave band level -> lift (the band threshold is the broadband one minus 10 log 30)
    double curveBand (double Lb) const
    {
        if (! p.upOn || p.upRange <= 0 || p.upRatio <= 1) return 0;
        const double off = 10.0 * std::log10 ((double) SpectralUp::kBands);
        double up = (1.0 - 1.0 / p.upRatio) * shape (upThrAbs() - off - Lb);
        up = p.upRange * std::tanh (up / p.upRange);
        return up * std::clamp ((Lb - (kSilenceLufs - off)) / 10.0, 0.0, 1.0);
    }
    double curveB (double L) const
    {
        if (! p.llOn || p.llRange <= 0 || p.llRatio <= 1) return 0;
        const double dn = (1.0 - 1.0 / p.llRatio) * shape (L - (p.target + p.llThr));
        return -p.llRange * std::tanh (dn / p.llRange);
    }
    // vari-mu: the ratio grows with the depth of compression (gentle at first, the set ratio further over)
    double shapeC (double over) const { const double s = shape (over, 1.0 - charK()); return p.variMu ? s * s / (s + 8.0) : s; }
    // COMP/LIM: the slope above the threshold goes from 1/ratio to (almost) flat, the knee closes
    double charK() const { return std::clamp (p.character, 0.0, 1.0); }
    double invRatio (double r) const { return std::max (0.0, (1.0 - charK()) / std::max (1.0, r)); }
    double curveC1 (double L) const { return p.dnOn ? -(1.0 - invRatio (p.ratio1)) * shapeC (L - thr1Abs()) : 0; }
    double curveC2 (double L) const
    {
        if (! p.dnOn) return 0;
        const double extra = std::max (0.0, invRatio (p.ratio1) - invRatio (p.ratio2));
        return -extra * shapeC (L - thr2Abs());
    }
    double curveD (double peakDb) const { return p.pkOn ? -(1.0 - 1.0 / std::max (1.0, p.pkRatio)) * shape (peakDb - peakThr()) : 0; }
    double thr1Abs() const { return p.target + p.thr1; }
    double thr2Abs() const { return std::max (thr1Abs(), p.target + p.thr2); }
    // CREST: the peak threshold follows the music, crest dB above its running RMS (300 ms, unweighted) at the
    // input of the peak stage, so only peaks that stick out of the RMS by more than the crest are reduced.
    double peakThr() const { return p.pkCrest ? std::min (0.0, pkRmsDb + p.crest) : p.pkThr; }   // dBFS
    double pkRmsDb = -100;

    template <typename T>
    void process (T* const* io, int numCh, int n)
    {
        const int C = std::min (numCh, nch);
        const double cs = (double) C;
        // switching the oversampling factor, the lookahead or the tilt position rebuilds delay lines: the output
        // fades out (4 ms), the change is made at the next block, then it stays muted while the lines refill and fades in
        if (curOs < 0) { configureLimiter(); curTiltPos = p.tiltPos; }
        const bool limChange = wantOs != curOs || wantLook != curLook, tiltChange = p.tiltPos != curTiltPos || wantStages != curStages;
        if ((limChange || tiltChange) && rcState == 0) rcState = 1;
        if (rcState == 1 && rcGain <= 0.0)
        {
            if (limChange) configureLimiter();
            curTiltPos = p.tiltPos;
            if (wantStages != curStages) applyStages (wantStages);   // new latency (the host is told by the processor)
            // every line downstream of the change still holds the old topology's signal: stay muted for the whole
            // latency, so the fade-in starts on audio that went through the new chain only (no jump, no crack)
            tiltEq.reset();
            rcHold = latencySamples; rcState = 2;
        }
        if (rcState != 0) {}
        else if (curOs > 1 && (p.osCut != curCut || p.osSteep != curSteep || p.osPre != curPre))
        {   // filter knobs moved: redesign at most every 80 ms
            if (osWait <= 0) { designOs(); osWait = (int) (0.08 * fs); }
        }
        osWait -= n;
        const double mixT = std::clamp (p.mix, 0.0, 1.0), outT = dbToLin (p.outGainDb);
        double mRev = 0, mT = 0, mA = 0, mB = 0, mC = 0, mD = 0, mL = 1, mDen = 0, mAmb = 0, lvlC = -100;
        const int F = curOs;
        for (int i0 = 0; i0 < n; i0 += kChunk)
        {
        const int nb = std::min (kChunk, n - i0);
        for (int i = i0; i < i0 + nb; ++i)
        {
            mixS = mixT + cSmooth * (mixS - mixT); outS = outT + cSmooth * (outS - outT);
            { const double tt = p.trOn ? p.transient : 0.0; trS = tt + cSmooth * (trS - tt); }
            {   // M/S: everything glides, including the lever (no jump when a value comes back to 0 or the section is switched)
                const double wt = p.msOn ? dbToLin (p.widthDb) : 1.0, ct = p.msOn ? dbToLin (p.centreDb) : 1.0;
                widthS = wt + cSmooth * (widthS - wt); centreS = ct + cSmooth * (centreS - ct);
                const double mt = p.msOn ? 1.0 : 0.0; msMix = mt + cSmooth * (msMix - mt);
            }
            denS = p.density + cSmooth * (denS - p.density); ambS = p.ambiance + cSmooth * (ambS - p.ambiance);
            { const double kt = p.kstOn ? p.kStereo : 0.0; kstS = kt + cSmooth * (kstS - kt); }
            double x[kMaxCh] {}, s[kMaxCh] {}, gPre[kMaxCh] { 1, 1 }, gPost[kMaxCh] { 1, 1 }, dk[kMaxCh] {};
            bool afterAmb = false; ambUsed = false; ambK = 0;
            auto mulGain = [&] (int c, double gl) { if (afterAmb) gPost[c] *= gl; else gPre[c] *= gl; };
            for (int c = 0; c < C; ++c) s[c] = x[c] = (double) io[c][i];
            {   // A (spectral pp): constant latency in FIXE, in the chain only while selected in AUTO
                if (curStages & kStSpec)
                {
                    specUp.push (x, C);
                    if (specUp.due()) specUp.frame (C, [this] (double Lb) { return p.upSpectral ? curveBand (Lb) : 0.0; }, p.upAtt, p.upRel, mixS);
                    if (p.upSpectral) mA = std::max (mA, specUp.maxGain);
                }
                for (int c = 0; c < C; ++c) s[c] = scFilt[(size_t) c].process (x[c]);   // detectors hear the sidechain-filtered signal
            }
            {   // input metering (sand, crest, dynamic range)
                double ip = 0;
                for (int c = 0; c < C; ++c)
                {
                    const double k = inKw[(size_t) c].process (x[c]); ip += k * k;
                    acc.inPeak[c] = std::max (acc.inPeak[c], std::abs (x[c])); acc.inSumSq[c] += x[c] * x[c];
                }
                if (C == 1) ip *= 2;
                inFast = ip + cFast * (inFast - ip);
            }

            // transient level at the input (fast over slow envelope): used by the ambiance to keep attacks out of the
            // lifted tails. The transient SHAPER itself is at the end of the chain (after K-Stereo), see below.
            {
                double a = 0;
                for (int c = 0; c < C; ++c) a += s[c] * s[c];
                a /= cs;
                trFast = a > trFast ? a + cTrFa * (trFast - a) : a + cTrFr * (trFast - a);
                trSlow = trFast < trSlow ? trFast : trFast + cTrSa * (trSlow - trFast);
                trDb = std::clamp (10.0 * std::log10 ((trFast + 1e-18) / (trSlow + 1e-18)), 0.0, 24.0);
                kT = 0.0;
            }

            // A, B, C: RMS stages in series, each detects its own input
            auto rmsLevels = [&] (size_t st, const double* in, double* lc) {
                double sum = 0;
                for (int c = 0; c < C; ++c)
                {
                    auto& r = rms[(size_t) c][st];
                    const double k = kw[(size_t) c][st].process (in[c]);
                    r = k * k + cWin * (r - k * k);
                    sum += r;
                }
                const double linked = powToLufs (sum);
                for (int c = 0; c < C; ++c) lc[c] = p.link * linked + (1.0 - p.link) * powToLufs (rms[(size_t) c][st] * cs);
                return linked;
            };
            double L[kMaxCh] {};
            lvlA = rmsLevels (0, s, L);
            for (int c = 0; c < C; ++c) { auto& g = gA[(size_t) c]; smooth0 (g, curveA (L[c]), cAa, cAr); s[c] *= dbToLin (g); mulGain (c, dbToLin (g)); mA = std::max (mA, g); }
            if (p.ambStage == 1) { ambiance (s, C, mAmb); afterAmb = ambUsed; }
            rmsLevels (1, s, L);
            for (int c = 0; c < C; ++c) { auto& g = gB[(size_t) c]; smooth (g, curveB (L[c]), cBa, cBr, 0); s[c] *= dbToLin (g); mulGain (c, dbToLin (g)); mB = std::min (mB, g); }
            if (p.ambStage == 2) { ambiance (s, C, mAmb); afterAmb = ambUsed; }
            lvlC = rmsLevels (2, s, L);
            for (int c = 0; c < C; ++c)
            {
                const size_t u = (size_t) c;
                double r1 = cC1r, r2 = cC2r;
                if (p.opto || p.variMu)   // opto: the longer and deeper it compressed, the slower it lets go (vari-mu: milder)
                {
                    const double depth = std::min (1.0, -(gC1[u] + gC2[u]) / 6.0);
                    optoMem[u] = depth + (depth > optoMem[u] ? cOptoUp : cOptoDn) * (optoMem[u] - depth);
                    const double slow = 1.0 + (p.variMu ? 2.0 : 4.0) * optoMem[u];
                    r1 = std::pow (cC1r, 1.0 / slow); r2 = std::pow (cC2r, 1.0 / slow);
                }
                if (p.feedback)
                {
                    const double Lo = L[c] + gC1[u] + gC2[u];
                    smoothHyst (gC1[u], fbMul (invRatio (p.ratio1)) * curveC1 (Lo), cC1a, r1, relC1[u], p.relCurve);
                    smoothHyst (gC2[u], fbMul (invRatio (p.ratio2)) * curveC2 (Lo), cC2a, r2, relC2[u], p.relCurve);
                }
                else
                {
                    smoothHyst (gC1[u], curveC1 (L[c]), cC1a, r1, relC1[u], p.relCurve);
                    smoothHyst (gC2[u], curveC2 (L[c]), cC2a, r2, relC2[u], p.relCurve);
                }
                s[c] *= dbToLin (gC1[u] + gC2[u]); mulGain (c, dbToLin (gC1[u] + gC2[u])); mC = std::min (mC, gC1[u] + gC2[u]);
            }
            if (p.ambStage == 3) { ambiance (s, C, mAmb); afterAmb = ambUsed; }

            // D: peak
            {
                double e2 = 0; for (int c = 0; c < C; ++c) e2 += s[c] * s[c];
                pkRms = e2 / cs + cPkRms * (pkRms - e2 / cs);
                pkRmsDb = linToDb (std::sqrt (pkRms) + 1e-9);
            }
            double pk = 0, pkc[kMaxCh] {};
            for (int c = 0; c < C; ++c)
            {
                auto& e = pkEnv[(size_t) c];
                const double a = std::abs (s[c]);
                e = a > e ? a : a + cPkDet * (e - a);
                pkc[c] = e; pk = std::max (pk, e);
            }
            for (int c = 0; c < C; ++c)
            {
                const double lv = linToDb (p.link * pk + (1.0 - p.link) * pkc[c]);
                auto& g = gD[(size_t) c];
                smoothHyst (g, p.pkFeedback ? fbMul (1.0 / std::max (1.0, p.pkRatio)) * curveD (lv + g) : curveD (lv), cDa, cDr, relD[(size_t) c], p.pkRelCurve);
                s[c] *= dbToLin (g); mulGain (c, dbToLin (g)); mD = std::min (mD, g);
            }
            if (p.ambStage == 4) { ambiance (s, C, mAmb); afterAmb = ambUsed; }

            // Density: parallel, heavily compressed (thr target - 30 LU, 10:1), made up to the target level
            if (denS > 1e-4)
            {
                rmsLevels (3, x, L);
                const double thr = p.target - 30.0, makeup = 30.0 * (1.0 - 1.0 / 10.0);
                for (int c = 0; c < C; ++c)
                {
                    auto& g = gDen[(size_t) c];
                    smooth0 (g, -(1.0 - 1.0 / 10.0) * std::max (0.0, L[c] - thr), cDenA, cDenR);
                    dk[c] = 0.5 * denS * dbToLin (g + makeup) * std::clamp ((L[c] - kSilenceLufs) / 10.0, 0.0, 1.0);
                    s[c] += dk[c] * x[c];
                    mDen = std::min (mDen, g);
                }
            }

            // auto makeup (on the processed signal), mix, output gain
            double wetPow = 0;
            for (int c = 0; c < C; ++c) { const double k = wetKw[(size_t) c].process (s[c]); wetPow += k * k; }
            if (p.autoGain)
            {
                if (powToLufs (wetPow) > -60.0) wetLoud = wetPow + cLoud * (wetLoud - wetPow);
                const double want = std::clamp (p.target - powToLufs (wetLoud), -12.0, 24.0);
                makeupDb = want + cMakeup * (makeupDb - want);
            }
            else makeupDb *= cMakeup;
            const double mk = dbToLin (makeupDb);

            // audio path: the input delayed by the gain FIR, times ONE band-limited gain per channel that holds
            // every stage, the density, the makeup, the mix and the output gain (a product of separately filtered
            // gains would widen the band again). The ambiance is a second, additive band-limited term.
            double xd[kMaxCh] {}, y[kMaxCh] {};
            const bool same = C == 2 && p.link >= 1.0 && ! dynOn;
            // the gain streams (not yet band-limited): main, transients on Mid/Side, ambiance
            double rawM[kMaxCh] {}, rawT[kMaxCh] {}, rawA[kMaxCh] {};
            for (int c = 0; c < C; ++c)
            {
                rawM[c] = outS * ((1.0 - mixS) + mixS * mk * (gPre[c] * gPost[c] + dk[c]));
                rawT[c] = outS * mixS * mk * gPre[c] * gPost[c] * kT;
            }
            double xa[kMaxCh] {};
            for (int c = 0; c < C; ++c)
            {
                xd[c] = xDelay[(size_t) c].process (x[c]);
                if (dynOn) xa[c] = dynXDelay[(size_t) c].process (x[c]);
            }
            double e = 0;
            if (C == 2)
            {
                // decorrelated side of the (unprocessed) input, pre-delayed like the control path; the gain applied
                // before the ambiance on the control path is delayed by the same pre-delay. Oversampled: taken from
                // the earlier audio (xa) so it meets the oversampled gain.
                const size_t R = ambRingA.size();
                ambRingA[ambWA] = ambHpA.process (dynOn ? 0.5 * (xa[0] - xa[1]) : 0.5 * (xd[0] - xd[1]));
                ambRingG[ambWA] = 0.5 * (gPre[0] + gPre[1]);
                ambRingT[ambWA] = trDb;
                const double del = readFrac (ambRingA, ambWA, ambD), gDel = readFrac (ambRingG, ambWA, ambD);
                // transients out of the lifted ambiance: the transient measure, read 2 ms ahead of the pre-delayed
                // ambiance, holds a fast-attack / 60 ms release duck (smeared attacks of the decorrelator included)
                const double tAhead = ambRingT[(ambWA + R - (size_t) std::max (0.0, ambD - laAmb)) % R];
                ambDuck = tAhead > ambDuck ? tAhead : tAhead + cAmbDuck * (ambDuck - tAhead);
                const double kDuck = dbToLin (-p.ambTr * 2.5 * ambDuck);
                ambWA = (ambWA + 1) % R;
                e = ap2A.process (ap1A.process (del));
                for (int c = 0; c < 2; ++c) rawA[c] = outS * mixS * mk * gDel * ambK * kDuck * gPost[c];
            }

            if (dynOn)
            {   // OVERSAMPLING (compressor and limiter): every gain is band-limited at F x fs (up to fs/2 wide instead
                // of a few hundred Hz), so attacks are followed far more precisely in time; the products above fs/2
                // are removed on the way down. Audio and gains meet P/2 base samples after xa.
                const int F = curOs;
                double hiA[kMaxCh][Oversampler::kMaxF] {}, hiE[Oversampler::kMaxF] {};
                for (int c = 0; c < C; ++c) dynOs[(size_t) c].up (xa[c], hiA[c]);
                if (C == 2 && (rawA[0] != 0.0 || rawA[1] != 0.0 || dynZeroA[0] < dynGa[0].E + osDelay)) dynOsE.up (e, hiE);
                double r[3][kMaxCh] {};
                for (int c = 0; c < C; ++c)
                {
                    const size_t u = (size_t) c;
                    r[0][c] = dynGDelay[u].process (rawM[c]);
                    r[1][c] = dynTDelay[u].process (rawT[c]);
                    r[2][c] = dynADelay[u].process (rawA[c]);
                }
                const bool msT = C == 2 && p.trTarget > 0;
                double hiY[kMaxCh][Oversampler::kMaxF] {};
                for (int c = 0; c < C; ++c)
                {
                    const size_t u = (size_t) c;
                    double gm[Oversampler::kMaxF], gt[Oversampler::kMaxF], ga[Oversampler::kMaxF];
                    dynGm[u].process (r[0][c], gm);
                    // the Mid/Side transient and ambiance streams cost nothing while they stay at zero
                    const bool tOn = C == 2 && (r[1][c] != 0.0 || dynZeroT[u] < dynGt[u].E); dynZeroT[u] = r[1][c] != 0.0 ? 0 : dynZeroT[u] + 1;
                    const bool aOn = C == 2 && (r[2][c] != 0.0 || dynZeroA[u] < dynGa[u].E); dynZeroA[u] = r[2][c] != 0.0 ? 0 : dynZeroA[u] + 1;
                    if (tOn) dynGt[u].process (r[1][c], gt);
                    if (aOn) dynGa[u].process (r[2][c], ga);
                    for (int q = 0; q < F; ++q)
                    {
                        double v = hiA[c][q] * gm[q];
                        if (tOn && msT) v += gt[q] * (p.trTarget == 1 ? 0.5 * (hiA[0][q] + hiA[1][q]) : (c == 0 ? 0.5 : -0.5) * (hiA[0][q] - hiA[1][q]));
                        if (aOn) v += (c == 0 ? ga[q] : -ga[q]) * hiE[q];
                        hiY[c][q] = v;
                    }
                }
                for (int c = 0; c < C; ++c) y[c] = dynOs[(size_t) c].down (hiY[c]);
                // keep the 1x gain FIRs running, so going back to OFF is seamless
                for (int c = 0; c < C; ++c) { firMain[(size_t) c].process (rawM[c], gfir.h); if (C == 2) { firTr[(size_t) c].process (rawT[c], gfir.h); firAmbC[(size_t) c].process (rawA[c], gfir.h); } }
            }
            else
            {
                double G[kMaxCh] {};
                for (int c = 0; c < C; ++c)
                {
                    if (same && c == 1) { G[1] = G[0]; continue; }
                    G[c] = firMain[(size_t) c].process (rawM[c], gfir.h);
                }
                for (int c = 0; c < C; ++c) y[c] = xd[c] * G[c];
                if (C == 2)
                {   // transients on Mid / Side: y += fir (rest of the gain x (g - 1)) x M (or +-S)
                    double q[kMaxCh] {}, ka[kMaxCh] {};
                    for (int c = 0; c < 2; ++c)
                    {
                        if (same && c == 1) { q[1] = q[0]; ka[1] = ka[0]; continue; }
                        q[c] = firTr[(size_t) c].process (rawT[c], gfir.h);
                        ka[c] = firAmbC[(size_t) c].process (rawA[c], gfir.h);
                    }
                    const double um = 0.5 * (xd[0] + xd[1]), us = 0.5 * (xd[0] - xd[1]);
                    if (p.trTarget == 1) { y[0] += q[0] * um; y[1] += q[1] * um; }
                    else if (p.trTarget == 2) { y[0] += q[0] * us; y[1] -= q[1] * us; }
                    y[0] += ka[0] * e; y[1] -= ka[1] * e;   // ambiance
                }
            }

            // TRANSIENT SHAPER, at the end (after the dynamics and K-Stereo), on stereo, Mid or Side.
            // Fast envelope (0.2 ms attack) over a slow one (lags by DURÉE): the attack edge in dB. ROND takes the edge
            // off (up to -24 dB), ATT. pushes it (up to +12 dB). The gain is band-limited like every gain here (no
            // aliasing), the audio waits 1 ms more so the very first edge is caught.
            {
                const int tg = C == 2 ? p.trTarget : 0;
                const double m = 0.5 * (y[0] + (C == 2 ? y[1] : y[0])), sd = C == 2 ? 0.5 * (y[0] - y[1]) : 0.0;
                const double pw = tg == 1 ? m * m : tg == 2 ? sd * sd : (C == 2 ? 0.5 * (y[0] * y[0] + y[1] * y[1]) : y[0] * y[0]);
                // clean version (dec. 2026): amplitude envelopes, 1 ms attack instead of 0.2 ms, a 2 dB dead band so the
                // ripple of steady low notes is not taken for attacks, and the gain smoothed by two 2 ms poles
                const double amp = trMax.process (std::sqrt (pw));   // 12 ms running peak: a steady note >= 42 Hz gives a flat line
                eFast = amp > eFast ? amp + cEFa * (eFast - amp) : amp + cEFr * (eFast - amp);
                eSlow = eFast < eSlow ? eFast : eFast + cESa * (eSlow - eFast);
                const double tr = std::clamp (20.0 * std::log10 ((eFast + 1e-9) / (eSlow + 1e-9)) - kTrDeadDb, 0.0, 30.0);
                const double gt = trS < 0 ? -24.0 * std::tanh (2.0 * tr * -trS / 24.0) : 12.0 * std::tanh (1.6 * tr * trS / 12.0);
                eG1 = gt + cEG * (eG1 - gt);
                eG = eG1 + cEG * (eG - eG1);
                mT = std::abs (eG) > std::abs (mT) ? eG : mT;
                const double q = trEndFir.process (std::abs (eG) > 1e-9 ? dbToLin (eG) - 1.0 : 0.0, gfir.h);   // 0 when idle: exact delay
                double yd[kMaxCh] {};
                for (int c = 0; c < C; ++c) yd[c] = trEndDelay[(size_t) c].process (y[c]);
                if (tg == 0) for (int c = 0; c < C; ++c) y[c] = yd[c] * (1.0 + q);
                else
                {
                    double md = 0.5 * (yd[0] + yd[1]), sdd = 0.5 * (yd[0] - yd[1]);
                    if (tg == 1) md *= 1.0 + q; else sdd *= 1.0 + q;
                    y[0] = md + sdd; y[1] = md - sdd;
                }
            }

            // K-STEREO: ambience recovery (coherence mask, see AmbienceRecovery), always in the chain (constant latency)
            if (C == 2) ambRec.process (y[0], y[1], kstS);
            else { double r = y[0]; ambRec.process (y[0], r, 0.0); }

            // M/S end section: width, centre level / filter, side low cut
            if (C == 2 && (msMix > 1e-9 || std::abs (widthS - 1.0) > 1e-9 || std::abs (centreS - 1.0) > 1e-9))
            {
                double m = 0.5 * (y[0] + y[1]), sd = 0.5 * (y[0] - y[1]);
                sd *= widthS;
                if (p.centreFilter == 0) m *= centreS;
                y[0] = m + sd; y[1] = m - sd;
            }
            if (curStages & kStMs) msEq.process (y, C);   // centre EQ and side low cut (pure delay when off; skipped in AUTO)

            for (int c = 0; c < C; ++c) yBuf[(size_t) c][(size_t) (i - i0)] = y[c];
        }

        tiltEq.setTarget (p.tiltOn ? p.tilt : 0.0, p.tiltPivot, p.tiltMin, p.tiltTarget);
        tiltEq.setOptions (p.tiltPhase, p.tiltHybFc, 0, p.tiltShape);
        if (curTiltPos == 0 && (curStages & kStTilt))
            for (int j = 0; j < nb; ++j)
            {
                double y[kMaxCh] {}; for (int c = 0; c < C; ++c) y[c] = yBuf[(size_t) c][(size_t) j];
                tiltEq.process (y, C);
                for (int c = 0; c < C; ++c) yBuf[(size_t) c][(size_t) j] = y[c];
            }

        // insert (external plugin, e.g. a reverb) on Mid, Side or L/R, before the limiter. The part of M/S that does
        // not go through it is delayed by the plugin's latency, and so is everything while the insert is off.
        if (const int lat = insLat.load (std::memory_order_relaxed); lat > 0 || insertFn != nullptr)
        {
            const size_t R = insRing[0].size();
            const bool run = insertFn != nullptr && C == 2 && p.revOn;
            double dl[kChunk], dr[kChunk];
            for (int j = 0; j < nb; ++j)
            {
                insRing[0][insW] = yBuf[0][(size_t) j]; insRing[1][insW] = C == 2 ? yBuf[1][(size_t) j] : 0.0;
                const size_t rd = (insW + R - (size_t) std::min (lat, (int) R - 1)) % R;
                dl[j] = insRing[0][rd]; dr[j] = insRing[1][rd]; insW = (insW + 1) % R;
            }
            if (run)
            {
                auto& a = insA; auto& b = insB;
                for (int j = 0; j < nb; ++j)
                {
                    const double l = yBuf[0][(size_t) j], r = yBuf[1][(size_t) j], m = 0.5 * (l + r), sd = 0.5 * (l - r);
                    if (p.revTarget == 0) { a[(size_t) j] = m; b[(size_t) j] = m; }
                    else if (p.revTarget == 1) { a[(size_t) j] = sd; b[(size_t) j] = -sd; }
                    else { a[(size_t) j] = l; b[(size_t) j] = r; }
                }
                insertFn (insertCtx, a.data(), b.data(), nb);
                for (int j = 0; j < nb; ++j)
                {
                    double mo = 0.5 * (dl[j] + dr[j]), so = 0.5 * (dl[j] - dr[j]);   // delayed, untouched part
                    if (p.revTarget == 0) mo = 0.5 * (a[(size_t) j] + b[(size_t) j]);
                    else if (p.revTarget == 1) so = 0.5 * (a[(size_t) j] - b[(size_t) j]);
                    else { mo = 0.5 * (a[(size_t) j] + b[(size_t) j]); so = 0.5 * (a[(size_t) j] - b[(size_t) j]); }
                    yBuf[0][(size_t) j] = mo + so; yBuf[1][(size_t) j] = mo - so;
                }
            }
            else
                for (int j = 0; j < nb; ++j) { yBuf[0][(size_t) j] = dl[j]; if (C == 2) yBuf[1][(size_t) j] = dr[j]; }
        }

        for (int i = i0; i < i0 + nb; ++i)
        {
            double y[kMaxCh] {};
            for (int c = 0; c < C; ++c) y[c] = yBuf[(size_t) c][(size_t) (i - i0)];
            // tilt after the insert (always running at one of its three places: constant latency, crossfaded changes)
            if (curTiltPos == 1 && (curStages & kStTilt)) tiltEq.process (y, C);
            // E: limiter
            double o[kMaxCh] {};
            if (F > 1)
            {
                double up[kMaxCh][Oversampler::kMaxF] {}, dn[kMaxCh][Oversampler::kMaxF] {};
                for (int c = 0; c < C; ++c) os[(size_t) c].up (y[c], up[c]);
                for (int q = 0; q < F; ++q)
                {
                    double a[kMaxCh] {}, v[kMaxCh] {};
                    for (int c = 0; c < C; ++c) { a[c] = std::abs (up[c][q]); v[c] = up[c][q]; }
                    limitSample (a, v, C, mL);
                    for (int c = 0; c < C; ++c) dn[c][q] = v[c];
                }
                for (int c = 0; c < C; ++c) o[c] = os[(size_t) c].down (dn[c]);
            }
            else
            {
                double a[kMaxCh] {}, v[kMaxCh] {};
                for (int c = 0; c < C; ++c)
                {
                    const double tpv = tpLim[(size_t) c].process (y[c]), spv = std::abs (spDelay[(size_t) c].process (y[c]));
                    a[c] = p.truePeak ? tpv : spv; v[c] = y[c];
                }
                limitSample (a, v, C, mL);
                for (int c = 0; c < C; ++c) o[c] = v[c];
            }

            if (curTiltPos == 2 && (curStages & kStTilt)) tiltEq.process (o, C);   // after the limiter: the ceiling is no longer guaranteed
            if (rcState == 1) rcGain = std::max (0.0, rcGain - rcStep);
            else if (rcState == 2) { if (rcHold > 0) --rcHold; else { rcGain = std::min (1.0, rcGain + rcStep); if (rcGain >= 1.0) rcState = 0; } }
            // constant latency padding, write out, meter
            double op = 0;
            for (int c = 0; c < C; ++c)
            {
                const double out = pad[(size_t) c].process (o[c]) * (rcGain >= 1.0 ? 1.0 : 0.5 - 0.5 * std::cos (kPi * rcGain));   // raised-cosine fade
                io[c][i] = (T) out;
                const double ko = outKw[(size_t) c].process (out);
                op += ko * ko;
                acc.peak[c] = std::max (acc.peak[c], std::abs (out));
                acc.tp[c] = std::max (acc.tp[c], tpMeter[(size_t) c].process (out));
                acc.sumSq[c] += out * out;
            }
            ++acc.n;
            if (C == 1) { acc.peak[1] = acc.peak[0]; acc.tp[1] = acc.tp[0]; acc.sumSq[1] = acc.sumSq[0]; }
            outFast = (C == 1 ? 2 * op : op) + cFast * (outFast - (C == 1 ? 2 * op : op));
            if (C == 1) { acc.inPeak[1] = acc.inPeak[0]; acc.inSumSq[1] = acc.inSumSq[0]; }
            loudnessSample (op);
        }
        }
        if (resetIntegrated.exchange (false)) resetLoudness();
        meterLevel.store ((float) lvlC);
        meterIn.store ((float) powToLufs (inFast)); meterOut.store ((float) powToLufs (outFast));
        meterA.store ((float) mA); meterB.store ((float) mB); meterC.store ((float) mC); meterD.store ((float) mD);
        meterLim.store ((float) linToDb (mL)); meterMakeup.store ((float) makeupDb); meterDensity.store ((float) mDen); meterAmb.store ((float) mAmb); meterT.store ((float) mT); meterRev.store ((float) linToDb (mRev + 1e-9));
        if (meterLock.try_lock())
        {
            for (int c = 0; c < kMaxCh; ++c)
            {
                shared.peak[c] = std::max (shared.peak[c], acc.peak[c]); shared.tp[c] = std::max (shared.tp[c], acc.tp[c]);
                shared.sumSq[c] += acc.sumSq[c];
                shared.inPeak[c] = std::max (shared.inPeak[c], acc.inPeak[c]); shared.inSumSq[c] += acc.inSumSq[c];
            }
            shared.n += acc.n;
            meterLock.unlock();
            acc = {};
        }
    }

    OutputMeter takeMeter() { std::lock_guard<std::mutex> l (meterLock); auto m = shared; shared = {}; return m; }

    std::atomic<float> meterLevel { -100 }, meterA { 0 }, meterB { 0 }, meterC { 0 }, meterD { 0 }, meterLim { 0 },
                       meterMakeup { 0 }, meterDensity { 0 }, meterAmb { 0 }, meterEr { 20 }, meterT { 0 }, meterRev { -100 }, meterIn { -100 }, meterOut { -100 }, meterM { -100 }, meterS { -100 }, meterI { -100 };
    std::atomic<bool> resetIntegrated { false };

private:
    // release step with the chosen curve; all three have the same speed at 6 dB from the target
    static void relStep (double& g, double gt, double cr, int curve)
    {
        if (curve == 0) { g = gt + cr * (g - gt); return; }
        const double d = gt - g, a = std::abs (d), k = 1.0 - cr;
        const double step = curve == 1 ? 6.0 * k : k * 72.0 / (a + 6.0);
        g += std::copysign (std::min (a, step), d);
    }
    static void smooth0 (double& g, double gt, double ca, double cr) { g = gt + (gt < g ? ca : cr) * (g - gt); }
    static void smooth (double& g, double gt, double ca, double cr, int curve) { if (gt < g) g = gt + ca * (g - gt); else relStep (g, gt, cr, curve); }
    void smoothHyst (double& g, double gt, double ca, double cr, bool& releasing, int curve) const
    {
        if (gt < g) { g = gt + ca * (g - gt); releasing = false; return; }
        if (! releasing && gt - g > p.hyst) releasing = true;
        if (releasing) relStep (g, gt, cr, curve);
    }
    // feedback: the detector reads the stage output (level + its own gain), and the curve is steepened by the ratio so
    // the static ratio stays the one set (output above threshold rises 1/ratio as fast as the input); capped for stability
    static double fbMul (double invR) { return std::min (20.0, 1.0 / std::max (invR, 0.05)); }

public:
    double curveAmb (double L) const
    {
        if (p.ambRatio <= 1) return 0;
        const double up = (1.0 - 1.0 / p.ambRatio) * shape (p.target + p.ambThr - L);
        return 12.0 * std::tanh (up / 12.0) * std::clamp ((L - kSilenceLufs) / 10.0, 0.0, 1.0);
    }
private:
    // value d samples (fractional) before the one just written at w, linear interpolation
    static double readFrac (const std::vector<double>& v, size_t w, double d)
    {
        const size_t R = v.size(), i = (size_t) d; const double f = d - (double) i;
        const double a = v[(w + R - i) % R], b = v[(w + R - i - 1) % R];
        return a + f * (b - a);
    }
    void ambiance (double* s, int C, double& meter)
    {
        if (C < 2) return;
        const double m = 0.5 * (s[0] + s[1]), sd = 0.5 * (s[0] - s[1]);
        // level of the mid (K-weighted, 50 ms) drives the upward expander
        const double k = ambKw.process (m);
        ambRms = 2 * k * k + cAmbWin * (ambRms - 2 * k * k);
        const double L = powToLufs (ambRms);
        smooth0 (gAmb, p.ambOn ? curveAmb (L) : 0.0, cAmbA, cAmbR);
        meter = std::max (meter, gAmb);
        if (p.ambAuto) analyseReflections (m);
        // pre-delay glides slowly towards its target (5 % speed, read between samples): no click, no audible pitch
        // bend when AUTO moves it or the switch changes
        const double want = std::clamp ((p.ambAuto ? erMs : p.ambPreMs) * 0.001 * fs, 1.0, (double) ambRing.size() - 3);
        ambD += std::clamp (want - ambD, -0.05, 0.05);
        const size_t R = ambRing.size();
        ambRing[ambW] = ambHp.process (sd);
        const double delayed = readFrac (ambRing, ambW, ambD);
        ambW = (ambW + 1) % R;
        const double e = ap2.process (ap1.process (delayed));
        // K-Stereo: a constant amount of the decorrelated, pre-delayed ambience, plus the dynamic lift of the tails
        const double amt = p.ambOn ? ambS : 0.0;
        ambUsed = true; ambK = amt * (dbToLin (gAmb) - 1.0);   // K-Stereo is no longer here: clean side shelf at the end (dec. 2026)
        if (ambK == 0.0) return;
        const double s2 = sd + ambK * e;
        s[0] = m + s2; s[1] = m - s2;
    }

    // Early reflection estimate: after a clear onset, the 1 ms energy envelope (dB) of the mid is recorded for
    // 200 ms; the end of the early reflections is where the decay becomes a straight line in dB (diffuse tail):
    // the first time from which a 60 ms line fit deviates by less than 1 dB rms.
    void analyseReflections (double m)
    {
        frameAcc += m * m;
        if (++frameCount < frameLen) return;
        const double e = 10.0 * std::log10 (frameAcc / frameCount + 1e-14);
        frameAcc = 0; frameCount = 0;
        ++sinceOnset;
        if (recLeft > 0)
        {
            frames[(size_t) frameIdx++] = e;
            if (--recLeft == 0) estimateEr();
            return;
        }
        const bool onset = e > backAvg + 12.0 && e > -60.0 && sinceOnset > 300;
        backAvg = 0.995 * backAvg + 0.005 * e;   // ~200 ms background
        if (onset) { frameIdx = 0; frames[(size_t) frameIdx++] = e; recLeft = kFrames - 1; sinceOnset = 0; }
    }
    void estimateEr()
    {
        // pass 1: 3 ms smoothed envelope, fit within 1 dB (a clean room); pass 2, for dense music and hall echoes:
        // 5 ms smoothing, fit within 1.5 dB
        for (int pass = 0; pass < 2; ++pass)
        {
            const int hw = pass == 0 ? 1 : 2; const double tol = pass == 0 ? 1.0 : 1.5;
            std::array<double, kFrames> d {};
            for (int i = 0; i < kFrames; ++i)
            {
                double s = 0; int c = 0;
                for (int j = std::max (0, i - hw); j <= std::min (kFrames - 1, i + hw); ++j) { s += std::pow (10.0, frames[(size_t) j] / 10.0); ++c; }
                d[(size_t) i] = 10.0 * std::log10 (s / c + 1e-14);
            }
            int pk = 0;
            for (int i = 1; i < 10; ++i) if (d[(size_t) i] > d[(size_t) pk]) pk = i;
            const int W = 60;
            for (int t = pk + 3; t + W < kFrames; ++t)
            {
                double sx = 0, sy = 0, sxx = 0, sxy = 0;
                for (int j = 0; j < W; ++j) { const double y = d[(size_t) (t + j)]; sx += j; sy += y; sxx += j * j; sxy += j * y; }
                const double b = (W * sxy - sx * sy) / (W * sxx - sx * sx), a = (sy - b * sx) / W;
                double dev = 0;
                for (int j = 0; j < W; ++j) { const double r = d[(size_t) (t + j)] - (a + b * j); dev += r * r; }
                if (std::sqrt (dev / W) < tol)
                {
                    if (b * W > -0.6) break;   // flat: no decay after this onset, not usable in this pass
                    const double ms = std::clamp ((double) (t - pk), 5.0, 80.0);
                    erMs = 0.7 * erMs + 0.3 * ms;
                    meterEr.store ((float) erMs);
                    return;
                }
            }
        }
    }

    // oversampling filter (cutoff, steepness, pre-ringing), shared by every up / down sampler
    void designOs()
    {
        const int F = std::max (2, curOs);
        Oversampler::design (2, osP, fs, p.osCut, p.osSteep, p.osPre, osTaps, osLo, osHi, osWork);
        Oversampler::designB (F / 2, fs, osTapsB, osLoB, osHiB);
        for (auto& o : os) o.setTaps (F, osP, osTaps, osLo, osHi, osTapsB, osLoB, osHiB);
        for (auto& o : dynOs) o.setTaps (F, osP, osTaps, osLo, osHi, osTapsB, osLoB, osHiB);
        dynOsE.setTaps (F, osP, osTaps, osLo, osHi, osTapsB, osLoB, osHiB);
        curCut = p.osCut; curSteep = p.osSteep; curPre = p.osPre;
        if (osUiLock.try_lock())
        {
            osUiTaps.assign (osTaps.begin(), osTaps.end()); osUiF = curOs > 1 ? 2 : 1; osUiP = osP; osUiFs = fs; ++osUiVersion;
            osUiLock.unlock();
        }
    }
public:
    // a copy of the current oversampling filter for the display (message thread)
    bool osFilter (std::vector<double>& taps, int& F, int& P, double& rate, int& version)
    {
        std::lock_guard<std::mutex> l (osUiLock);
        if (version == osUiVersion) return false;
        taps = osUiTaps; F = osUiF; P = osUiP; rate = osUiFs; version = osUiVersion; return true;
    }
private:
    std::mutex osUiLock; std::vector<double> osUiTaps; int osUiF = 1, osUiP = 16, osUiVersion = 0; double osUiFs = 48000;
    std::vector<double> osTaps, osTapsB; std::vector<std::complex<double>> osWork; int osLo = 0, osHi = 1, osLoB = 0, osHiB = 1, osWait = 0;
    double curCut = -1, curSteep = -1, curPre = -1;

    void configureLimiter()
    {
        curOs = wantOs; curLook = wantLook;
        const int Lh = curLook * curOs;
        const int hf = gfir.half, tail = limTail;
        const GainFir& lf = curOs > 1 ? gfirOs[(size_t) Oversampler::index (curOs)] : gfir;
        const int hl = lf.half;   // limiter gain FIR half length, at the limiter's rate
        const int padLen = curOs > 1 ? lookMax - curLook + tail - osDelay - 2 * hl / curOs
                                     : lookMax - curLook + tail - TruePeak::kDelay - 2 * hf;
        designOs();
        for (size_t c = 0; c < (size_t) kMaxCh; ++c)
        {
            // the gain goes through a band-limiting FIR (window 2 * hl); at 1x detection is also TruePeak::kDelay late
            limDelay[c].setLength (curOs > 1 ? Lh + 2 * hl : curLook + TruePeak::kDelay + 2 * hl);
            hold[c].setLength ((curOs > 1 ? Lh : curLook) + 2 * hl + 1);
            limFir[c].prepare (lf.N, 1.0);
            box[c].setLength (curOs > 1 ? Lh : curLook);
            pad[c].setLength (padLen);
            limEnv[c] = 1; tpLim[c].reset(); spDelay[c].reset();
            // dynamics gain at the oversampled rate (see process): audio delayed hf - 16 then up / x gain / down,
            // gain delayed so both meet: D_a + P/2 = D_g + 1 + hl / F (up filter P/2, linear interpolation 1, gain FIR)
            dynOn = curOs > 1 && hf >= osDelay + 1 + hl / curOs;
            if (dynOn)
            {
                const int da = hf - osDelay, dg = da + osDelay / 2 - 1 - hl / curOs;
                dynXDelay[c].setLength (da);
                dynGDelay[c].setLength (dg); dynGDelay[c].fill (1.0); dynTDelay[c].setLength (dg); dynADelay[c].setLength (dg);
                dynGm[c].prepare (curOs, lf.h, 1.0); dynGt[c].prepare (curOs, lf.h, 0.0); dynGa[c].prepare (curOs, lf.h, 0.0); dynZeroT[c] = dynZeroA[c] = 1 << 20;
            }
        }
    }

    const std::vector<double>& limH() const { return curOs > 1 ? gfirOs[(size_t) Oversampler::index (curOs)].h : gfir.h; }

    // one limiter step at the current rate: a = detected peak per channel (already aligned), v = audio in / out
    void limitSample (const double* a, double* v, int C, double& meterMin)
    {
        if (! p.limOn)
        {
            for (int c = 0; c < C; ++c) { const size_t u = (size_t) c; hold[u].process (1.0); box[u].process (1.0); limFir[u].process (1.0, limH()); limEnv[u] = 1; v[c] = limDelay[u].process (v[c]); }
            return;
        }
        double want[kMaxCh] {}, wmin = 1.0;
        for (int c = 0; c < C; ++c) { want[c] = a[c] > ceiling ? ceiling / a[c] : 1.0; wmin = std::min (wmin, want[c]); }
        double emin = 1.0;
        for (int c = 0; c < C; ++c)
        {
            const size_t u = (size_t) c;
            const double w = p.linkT * wmin + (1.0 - p.linkT) * want[c];
            const double h = hold[u].process (w);
            limEnv[u] = h < limEnv[u] ? h : h + cLimRel * (limEnv[u] - h);
            emin = std::min (emin, limEnv[u]);
        }
        for (int c = 0; c < C; ++c)
        {
            const size_t u = (size_t) c;
            const double e = p.linkR * emin + (1.0 - p.linkR) * limEnv[u];
            const double gb = box[u].process (e);
            const double g = limFir[u].process (gb, limH());   // band-limited limiter gain
            v[c] = limDelay[u].process (v[c]) * g;
            meterMin = std::min (meterMin, g);
        }
    }

    // BS.1770 loudness: 100 ms hops, momentary = 4 hops, short-term = 30, integrated = gated histogram
    void loudnessSample (double pw)
    {
        hopAcc += pw;
        if (++hopCount < blockLen) return;
        hops[(size_t) hopIdx] = hopAcc / hopCount; hopIdx = (hopIdx + 1) % 30; hopFill = std::min (hopFill + 1, 30);
        hopAcc = 0; hopCount = 0;
        auto meanLast = [&] (int k) {
            double s = 0; const int m = std::min (k, hopFill);
            for (int j = 1; j <= m; ++j) s += hops[(size_t) ((hopIdx - j + 30) % 30)];
            return s / std::max (1, m);
        };
        const double mPow = meanLast (4);
        meterM.store ((float) powToLufs (mPow)); meterS.store ((float) powToLufs (meanLast (30)));
        if (hopFill >= 4)
        {
            const double l = powToLufs (mPow);
            if (l > -70.0) { const size_t b = (size_t) std::clamp ((int) ((l + 70.0) * 10.0), 0, kBins - 1); histPow[b] += mPow; histN[b] += 1; }
            double sp = 0; long long sn = 0;
            for (size_t b = 0; b < (size_t) kBins; ++b) { sp += histPow[b]; sn += histN[b]; }
            if (sn > 0)
            {
                const double gate = powToLufs (sp / (double) sn) - 10.0;
                const size_t gb = (size_t) std::clamp ((int) ((gate + 70.0) * 10.0), 0, kBins - 1);
                sp = 0; sn = 0;
                for (size_t b = gb; b < (size_t) kBins; ++b) { sp += histPow[b]; sn += histN[b]; }
                if (sn > 0) meterI.store ((float) powToLufs (sp / (double) sn));
            }
        }
    }

    Params p;
    SpectralUp specUp;
    double fs = 48000; int nch = 2, lookMax = 240, latencySamples = 0;
    int latCore = 0, latTilt = 0, latMs = 0, latSpec = 0, wantStages = kStAll, curStages = kStAll;
    // engage / remove long stages (called muted, or from reset): a stage coming back starts empty and fades its
    // filter in as on a fresh start; the latency is the core plus the engaged stages
    void applyStages (int m)
    {
        const int added = m & ~curStages;
        if (added & kStSpec) specUp.reset();
        if (added & kStMs) msEq.restart();
        if (added & kStTilt) tiltEq.restart();
        curStages = m;
        latencySamples = latCore + ((m & kStTilt) ? latTilt : 0) + ((m & kStMs) ? latMs : 0) + ((m & kStSpec) ? latSpec : 0);
    }
    int wantOs = 1, curOs = -1, wantLook = 96, curLook = -1, curTiltPos = 1, rcState = 0, rcHold = 0; double rcGain = 1.0, rcStep = 1.0 / 192;
    double pkRms = 0, cPkRms = 0;
    double cWin = 0, cAa = 0, cAr = 0, cBa = 0, cBr = 0, cC1a = 0, cC1r = 0, cC2a = 0, cC2r = 0, cDa = 0, cDr = 0, cPkDet = 0;
    double cDenA = 0, cDenR = 0, cOptoUp = 0, cOptoDn = 0, cLoud = 0, cMakeup = 0, cSmooth = 0, cLimRel = 0, ceiling = 1;
    double mixS = 1, outS = 1, denS = 0, ambS = 0, trS = 0, trFast = 0, trSlow = 0, trG = 0, cTrG = 0;
    FirEq msEq { 1024, 64, true }; double centreS = 1;   // 65536 taps at 48 kHz: 0.01 dB accurate down to a 20 Hz low cut
    std::array<ScFilter, kMaxCh> scFilt;
    std::array<KWeighting, kMaxCh> inKw; double inFast = 0, outFast = 0, cFast = 0;
    double widthS = 1, msMix = 1, revSendS = 0, cRevSend = 0, lvlA = -100; TailVerb verb;
    double cTrFa = 0, cTrFr = 0, cTrSa = 0, cTrSr = 0, cEFa = 0, cEFr = 0, cESa = 0, cEG = 0, eFast = 0, eSlow = 0, eG = 0, eG1 = 0;
    SlidingMax trMax;
    static constexpr double kTrDeadDb = 1.0;
    FirLine trEndFir; std::array<Delay, kMaxCh> trEndDelay; int trLook = 48;
    std::array<std::array<KWeighting, 4>, kMaxCh> kw;
    std::array<std::array<double, 4>, kMaxCh> rms {};
    std::array<KWeighting, kMaxCh> wetKw, outKw;
    std::array<double, kMaxCh> pkEnv {}, gA {}, gB {}, gC1 {}, gC2 {}, gD {}, gDen {}, optoMem {}, limEnv {};
    std::array<bool, kMaxCh> relC1 {}, relC2 {}, relD {};
    std::array<Oversampler, kMaxCh> os;
    std::array<TruePeak, kMaxCh> tpLim, tpMeter;
    std::array<Delay, kMaxCh> limDelay, spDelay, pad;
    std::array<MinHold, kMaxCh> hold;
    std::array<Box, kMaxCh> box;
    Biquad ambHp, kstHp; AmbienceRecovery ambRec; Allpass ap1, ap2; KWeighting ambKw;
    // audio path (the gains computed on the control path, band-limited by the gain FIR, applied to the delayed input)
    GainFir gfir; std::array<GainFir, Oversampler::kNumF> gfirOs; int limTail = 16; std::array<FirLine, kMaxCh> firMain, firAmbC, firTr, limFir; FirLine firRev;
    std::array<Delay, kMaxCh> xDelay, dynXDelay, dynGDelay, dynTDelay, dynADelay;
    std::array<Oversampler, kMaxCh> dynOs; int osP = 16, osDelay = 26; std::array<GainUp, kMaxCh> dynGm, dynGt, dynGa; std::array<int, kMaxCh> dynZeroT {}, dynZeroA {}; Oversampler dynOsE; bool dynOn = false;
    Biquad ambHpA; Allpass ap1A, ap2A; std::vector<double> ambRingA, ambRingG, ambRingT; size_t ambWA = 0;
    double trDb = 0, ambDuck = 0, laAmb = 96, cAmbDuck = 0.9997;
    static constexpr int kChunk = 256;
    std::array<std::array<double, kChunk>, kMaxCh> yBuf {};
    std::array<double, kChunk> insA {}, insB {};
public:
    // external insert (plugin host side): processes two channels in place, n <= kChunk, on the audio thread
    using InsertFn = void (*) (void* ctx, double* a, double* b, int n);
    void setInsert (InsertFn f, void* ctx) { insertFn = f; insertCtx = ctx; }
    void setInsertLatency (int samples) { insLat.store (std::clamp (samples, 0, (int) insRing[0].size() - 1)); }
    static constexpr int maxInsertBlock() { return kChunk; }
private:
    InsertFn insertFn = nullptr; void* insertCtx = nullptr;
    std::array<std::vector<double>, 2> insRing; size_t insW = 0; std::atomic<int> insLat { 0 };
    double ambK = 0, kstS = 0.3, kT = 0; bool ambUsed = false;
    TiltEq tiltEq;
    std::vector<double> ambRing; size_t ambW = 0; double ambD = 960, ambRms = 1e-10, gAmb = 0;
    double cAmbA = 0, cAmbR = 0, cAmbWin = 0;
    static constexpr int kFrames = 200;
    std::array<double, kFrames> frames {}; int frameLen = 48, frameCount = 0, frameIdx = 0, recLeft = 0, sinceOnset = 100000;
    double frameAcc = 0, backAvg = -100, erMs = 20;
    double wetLoud = 0, makeupDb = 0;
    static constexpr int kBins = 800;
    int blockLen = 4800, hopCount = 0, hopIdx = 0, hopFill = 0; double hopAcc = 0;
    std::array<double, 30> hops {};
    std::array<double, kBins> histPow {}; std::array<long long, kBins> histN {};
    OutputMeter acc, shared; std::mutex meterLock;
};
} // namespace dcomp
