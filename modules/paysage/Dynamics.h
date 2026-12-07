// Dynamics.h - Paysage transient shaper and harmonic generator (double precision, stereo).
#pragma once
#include "Resampler.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <vector>

// ---------------------------------------------------------------------------
// Transient shaper. Linked stereo detector on the analytic envelope (quadrature all-pass pair, 8 + 8 sections,
// 90 deg +- 0.12 deg from 15 Hz to 24 kHz): a steady tone gives a flat envelope, so the detector has no ripple and the
// gain stays at exactly 0 dB on sustained parts. Two envelopes of that power with the same release, a fast one
// (attack 0.05 ms) and a slow one (attack = Time). Their ratio in dB is the transient (0 dB on steady parts).
// Gain (dB) = Focus x transient: Focus > 0 sharpens the attacks, < 0 blurs them (down to removing the overshoot).
// Soft: the gain curve is rounded ("pillow") by a 2nd-order smoother of Soft x Time.
// Phase option: zero-phase gain. The audio is delayed by a fixed lookahead (20 ms) and the gain curve is smoothed by a
// centred triangle, so the gain change is symmetric around the attack instead of lagging behind it.
class TransientShaper
{
public:
    void prepare (double sampleRate)
    {
        fs = sampleRate;
        dMax = std::max (1, (int) std::lround (0.020 * fs));
        audio[0].assign ((size_t) dMax + 1, 0.0); audio[1] = audio[0];
        static const double pa[8] { 0.0072391549, 0.049096749, 0.16211825, 0.50527092, 1.4844906, 3.9354491, 11.329875, 41.673991 };
        static const double pb[8] { 0.024111736, 0.090460887, 0.28712524, 0.87697516, 2.4297874, 6.5381635, 20.586342, 138.82364 };
        for (int k = 0; k < 8; ++k)
        {
            auto coef = [&] (double pn) { const double tt = std::tan (std::min (eqd::kPi * 600.0 * pn / fs, 0.499 * eqd::kPi)); return (tt - 1.0) / (tt + 1.0); };
            apA[k] = coef (pa[k]); apB[k] = coef (pb[k]);
        }
        gdl.assign ((size_t) 2 * dMax + 2, 0.0);
        box1.assign ((size_t) dMax + 1, 0.0); box2 = box1;
        reset();
    }

    void reset()
    {
        ef = es = 1e-30; s1 = s2 = 0.0;
        for (auto& z : zq) for (auto& v : z) v = 0.0;
        std::fill (audio[0].begin(), audio[0].end(), 0.0); std::fill (audio[1].begin(), audio[1].end(), 0.0);
        std::fill (gdl.begin(), gdl.end(), 0.0); std::fill (box1.begin(), box1.end(), 0.0); std::fill (box2.begin(), box2.end(), 0.0);
        apos = gpos = b1pos = b2pos = 0; sum1 = sum2 = 0.0;
    }

    void set (double focus, double timeMs, double soft, bool phase)
    {
        fo = std::clamp (focus, -1.0, 1.0);
        const double T = std::clamp (timeMs, 0.5, 500.0) * 1e-3;
        aFast = 1.0 - std::exp (-1.0 / (0.00005 * fs));
        aSlow = 1.0 - std::exp (-1.0 / (T * fs));
        aRel  = 1.0 - std::exp (-1.0 / (std::max (0.030, 3.0 * T) * fs));
        const double sf = std::clamp (soft, 0.0, 1.0), ts = 0.00005 + sf * sf * 0.5 * T;   // Soft: rounding of the gain curve
        aSoft = 1.0 - std::exp (-1.0 / (ts * fs));
        D = std::clamp ((int) std::lround ((0.1 + 0.9 * std::clamp (soft, 0.0, 1.0)) * std::min (0.5 * T, 0.020) * fs), 1, dMax);
        if (phase != phaseOn || D != Dcur) { phaseOn = phase; Dcur = D; sum1 = sum2 = 0.0;
            std::fill (box1.begin(), box1.end(), 0.0); std::fill (box2.begin(), box2.end(), 0.0); b1pos = b2pos = 0; }
    }

    int latency() const { return phaseOn ? dMax : 0; }

    void process (double* L, double* R, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const double l = L[i], r = R != nullptr ? R[i] : l;
            double qa[2] { l, r }, qb[2] { l, r };
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < 8; ++k)
                {
                    double& za = zq[c][k]; double& zb = zq[c][8 + k];
                    double y = apA[k] * qa[c] + za; za = qa[c] - apA[k] * y; qa[c] = y;
                    y = apB[k] * qb[c] + zb; zb = qb[c] - apB[k] * y; qb[c] = y;
                }
            const double p = 0.5 * (qa[0] * qa[0] + qb[0] * qb[0] + qa[1] * qa[1] + qb[1] * qb[1]) + 1e-30;
            ef += (p > ef ? aFast : aRel) * (p - ef);
            es += (p > es ? aSlow : aRel) * (p - es);
            const double tr = std::max (0.0, 10.0 * std::log10 (ef / es));
            const double graw = std::clamp (fo * tr, -30.0, 18.0);
            double g;
            if (! phaseOn)
            {
                s1 += aSoft * (graw - s1);
                s2 += aSoft * (s1 - s2);
                g = s2;
                L[i] = l * std::pow (10.0, g / 20.0);
                if (R != nullptr) R[i] = r * std::pow (10.0, g / 20.0);
                continue;
            }
            // centred triangle = two boxcars of length D (delay D - 1), then delay up to dMax to sit on the audio
            sum1 += graw - box1[(size_t) b1pos]; box1[(size_t) b1pos] = graw; b1pos = (b1pos + 1) % Dcur;
            const double m1 = sum1 / Dcur;
            sum2 += m1 - box2[(size_t) b2pos]; box2[(size_t) b2pos] = m1; b2pos = (b2pos + 1) % Dcur;
            const double m2 = sum2 / Dcur;
            const int extra = dMax - (Dcur - 1);
            const size_t gl = gdl.size();
            gdl[(size_t) gpos] = m2;
            g = gdl[(size_t) ((gpos + gl - (size_t) extra) % gl)];
            gpos = (int) ((gpos + 1) % gl);
            const size_t al = audio[0].size();
            audio[0][(size_t) apos] = l; audio[1][(size_t) apos] = r;
            const size_t rd = (apos + al - (size_t) dMax) % al;
            const double gl2 = std::pow (10.0, g / 20.0);
            L[i] = audio[0][rd] * gl2;
            if (R != nullptr) R[i] = audio[1][rd] * gl2;
            apos = (int) ((apos + 1) % al);
        }
    }

private:
    double fs = 48000.0, fo = 0.0, aFast = 1.0, aSlow = 1.0, aRel = 1.0, aSoft = 1.0;
    double ef = 1e-30, es = 1e-30, s1 = 0.0, s2 = 0.0;
    double apA[8] {}, apB[8] {}, zq[2][16] {};
    bool phaseOn = false;
    int dMax = 960, D = 1, Dcur = 1;
    std::vector<double> audio[2], gdl, box1, box2;
    int apos = 0, gpos = 0, b1pos = 0, b2pos = 0;
    double sum1 = 0.0, sum2 = 0.0;
};

// ---------------------------------------------------------------------------
// Harmonic generator: H2, H4, H8, H12, H16 (even orders only, no H3), generated at a high rate (about 352.8/384 kHz)
// and brought back with a linear-phase anti-alias filter.
// Source: the band around Frequency (2nd-order high-pass at f/2, 2nd-order low-pass at 2f). Its analytic signal
// z = A e^{j psi} comes from a pair of all-pass chains in quadrature (5 + 5 first-order sections, 90 deg +- 0.01 deg from
// f/5 to 5f); the n-th harmonic is A cos(n psi) = A Re((z/A)^n): for a sine, exactly the n-th harmonic at its amplitude,
// whatever the level (no waveshaper, no clipping, no odd orders). Amount: -100..+100 % (negative = harmonics in opposite polarity).
// Decay: weight of the higher orders (0 = H2 only, 100 % = all equal).
// Output: harmonics only (to be added to the dry signal delayed by latency()).
class Harmonics
{
public:
    void prepare (double sampleRate, int maxBlock)
    {
        fs = sampleRate;
        K = fs <= 50000.0 ? 8 : fs <= 100000.0 ? 4 : fs <= 200000.0 ? 2 : 1;
        src = std::make_unique<SrcEngine> (K, fs, 0.45 * fs, 1, 1.0, maxBlock);
        lat = K > 1 ? src->latency : 0;
        tmpIn[0].assign ((size_t) maxBlock, 0.0f); tmpIn[1] = tmpIn[0];
        hiBuf[0].assign ((size_t) maxBlock * (size_t) K, 0.0f); hiBuf[1] = hiBuf[0];
        reset();
        setFreq (fc);
    }

    void reset() { for (auto& st : state) st = State{}; }

    int latency() const { return lat; }

    void set (double freqHz, double amount, double decay)
    {
        amt = std::clamp (amount, -1.0, 1.0);
        const double r = std::clamp (decay, 0.0, 1.0);
        double s = 0.0;
        for (int k = 0; k < 5; ++k) { w[k] = std::pow (r, (double) k); s += w[k]; }
        for (auto& v : w) v /= s;
        if (std::abs (freqHz - fc) > 1e-9) setFreq (freqHz);
    }

    // in: host-rate input (2 channels), out: harmonics (host rate, delayed by latency())
    void process (const double* inL, const double* inR, double* outL, double* outR, int n)
    {
        for (int i = 0; i < n; ++i) { tmpIn[0][(size_t) i] = (float) inL[i]; tmpIn[1][(size_t) i] = (float) inR[i]; }
        const float* ins[2] { tmpIn[0].data(), tmpIn[1].data() };
        float* hi[2];
        if (K > 1) { src->up (ins, n); hi[0] = src->upChannel (0); hi[1] = src->upChannel (1); }
        else { hi[0] = hiBuf[0].data(); hi[1] = hiBuf[1].data(); std::copy (ins[0], ins[0] + n, hi[0]); std::copy (ins[1], ins[1] + n, hi[1]); }
        const int m = n * K;
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& st = state[ch];
            float* x = hi[ch];
            for (int i = 0; i < m; ++i)
            {
                double v = biquad (hp, st.hp, (double) x[i]);
                v = biquad (lp, st.lp, v);
                double qa = v, qb = v;
                for (int k = 0; k < 5; ++k) { qa = allpass (apA[k], st.za[k], qa); qb = allpass (apB[k], st.zb[k], qb); }
                const double A = std::sqrt (qa * qa + qb * qb);
                double acc = 0.0;
                if (A > 1e-15)
                {
                    const std::complex<double> z1 (qa / A, -qb / A);
                    const auto z2 = z1 * z1, z4 = z2 * z2, z8 = z4 * z4, z12 = z8 * z4, z16 = z8 * z8;
                    acc = w[0] * z2.real() + w[1] * z4.real() + w[2] * z8.real() + w[3] * z12.real() + w[4] * z16.real();
                }
                double h = acc * A * amt * 0.5;
                // DC blocker (even orders carry a mean on non-sinusoidal signals)
                const double y = h - st.dcx + dcR * st.dcy;
                st.dcx = h; st.dcy = y;
                x[i] = (float) y;
            }
        }
        if (K > 1)
        {
            float* outs[2] { tmpIn[0].data(), tmpIn[1].data() };
            src->down (outs, n);
            for (int i = 0; i < n; ++i) { outL[i] = outs[0][i]; outR[i] = outs[1][i]; }
        }
        else
            for (int i = 0; i < n; ++i) { outL[i] = hi[0][i]; outR[i] = hi[1][i]; }
    }

private:
    struct Bq { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct BqS { double z1 = 0, z2 = 0; };
    struct State { BqS hp, lp; double za[5] {}, zb[5] {}; double dcx = 0.0, dcy = 0.0; };

    // first-order all-pass (a + z^-1) / (1 + a z^-1), transposed direct form II
    static double allpass (double a, double& z, double x)
    {
        const double y = a * x + z;
        z = x - a * y;
        return y;
    }

    static double biquad (const Bq& c, BqS& s, double x)
    {
        const double y = c.b0 * x + s.z1;
        s.z1 = c.b1 * x - c.a1 * y + s.z2;
        s.z2 = c.b2 * x - c.a2 * y;
        return y;
    }

    void setFreq (double f)
    {
        fc = std::clamp (f, 10.0, 8000.0);
        const double R = fs * (double) K;
        auto design = [&] (double f0, bool high)
        {
            const double w0 = 2.0 * eqd::kPi * f0 / R, c = std::cos (w0), al = std::sin (w0) / (2.0 * 0.70710678118654752);
            const double a0 = 1.0 + al;
            Bq q;
            if (high) { q.b0 = (1.0 + c) / 2.0 / a0; q.b1 = -(1.0 + c) / a0; q.b2 = q.b0; }
            else      { q.b0 = (1.0 - c) / 2.0 / a0; q.b1 = (1.0 - c) / a0;  q.b2 = q.b0; }
            q.a1 = -2.0 * c / a0; q.a2 = (1.0 - al) / a0;
            return q;
        };
        hp = design (fc * 0.5, true);
        lp = design (std::min (fc * 2.0, 0.2 * R), false);
        // quadrature pair, poles relative to the centre frequency (optimised minimax, 90 deg +- 0.0099 deg on [1/5, 5])
        static const double pa[5] { 0.04933989, 0.30712918, 0.84704749, 2.18794241, 7.1346865 };
        static const double pb[5] { 0.15971306, 0.52244168, 1.35179432, 3.71465301, 23.0831619 };
        for (int k = 0; k < 5; ++k)
        {
            auto coef = [&] (double pn) { const double t = std::tan (std::min (eqd::kPi * fc * pn / R, 0.499 * eqd::kPi)); return (t - 1.0) / (t + 1.0); };
            apA[k] = coef (pa[k]); apB[k] = coef (pb[k]);
        }
        dcR = std::exp (-2.0 * eqd::kPi * 5.0 / R);
    }

    double fs = 48000.0, fc = 200.0, amt = 0.0, w[5] { 1, 0, 0, 0, 0 };
    double apA[5] {}, apB[5] {}, dcR = 0.999;
    int K = 1, lat = 0;
    Bq hp, lp;
    State state[2];
    std::unique_ptr<SrcEngine> src;
    std::vector<float> tmpIn[2], hiBuf[2];
};
