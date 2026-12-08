// capsule_render.h - turns a raw impulse response into a "rendered" slot IR.
//
// SPDX-License-Identifier: MIT
//
// Everything a slot does to its IR is linear, so it is applied to the IR itself on
// the worker thread instead of to the audio:
//
//   raw IR (file, resampled to the host rate, energy-normalised)
//     -> PITCH     (resample: up = shorter & brighter, down = longer & darker)
//     -> LENGTH    (trim the end)
//     -> TONE / HP / LP / LOW SHELF / HIGH SHELF / PEAK EQ   (biquads over the IR)
//     -> ATTACK point (raised-cosine fade in) and DECAY point (fade out to the end)
//     -> DECAY     (extra exponential curve: <100% tightens, >100% stretches the tail)
//     -> PREVERB   (crossfade towards the reversed IR: reverse-reverb swell)
//     -> PREDELAY  (zeros in front)
//
// The display bins (24 per slot) are the peak level per 1/24th of the IR, measured
// after everything except predelay, so the attack/decay markers line up with them.

#ifndef CAPSULE_RENDER_H
#define CAPSULE_RENDER_H

#include "capsule_conv.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace capsule {

static constexpr int kBins = 24;

struct SlotShape
{
    float pitch = 0, length = 100, attack = 0, decayPt = 100, decay = 100, tone = 0;
    float predelay = 0, preverb = 0, hp = 20, lp = 20000;
    float lsGain = 0, lsFreq = 200, hsGain = 0, hsFreq = 6000, eqGain = 0, eqFreq = 1000, eqQ = 1;
    bool operator==(const SlotShape& o) const
    {
        return pitch == o.pitch && length == o.length && attack == o.attack && decayPt == o.decayPt && decay == o.decay
            && tone == o.tone && predelay == o.predelay && preverb == o.preverb && hp == o.hp && lp == o.lp
            && lsGain == o.lsGain && lsFreq == o.lsFreq && hsGain == o.hsGain && hsFreq == o.hsFreq
            && eqGain == o.eqGain && eqFreq == o.eqFreq && eqQ == o.eqQ;
    }
    bool operator!=(const SlotShape& o) const { return !(*this == o); }
};

// RBJ biquad (direct form I, double precision state is not needed for offline use).
struct Biq
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    void norm(double B0, double B1, double B2, double A0, double A1, double A2)
    { b0 = (float)(B0 / A0); b1 = (float)(B1 / A0); b2 = (float)(B2 / A0); a1 = (float)(A1 / A0); a2 = (float)(A2 / A0); }
    void hp(double f, double fs, double q = 0.7071)
    { double w = 2 * M_PI * f / fs, c = std::cos(w), a = std::sin(w) / (2 * q); norm((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + a, -2 * c, 1 - a); }
    void lp(double f, double fs, double q = 0.7071)
    { double w = 2 * M_PI * f / fs, c = std::cos(w), a = std::sin(w) / (2 * q); norm((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + a, -2 * c, 1 - a); }
    void peak(double f, double fs, double db, double q)
    { double A = std::pow(10.0, db / 40), w = 2 * M_PI * f / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
      norm(1 + a * A, -2 * c, 1 - a * A, 1 + a / A, -2 * c, 1 - a / A); }
    void lowShelf(double f, double fs, double db)
    { double A = std::pow(10.0, db / 40), w = 2 * M_PI * f / fs, c = std::cos(w), s = std::sin(w), a = s / 2 * std::sqrt(2.0), sq = 2 * std::sqrt(A) * a;
      norm(A * ((A + 1) - (A - 1) * c + sq), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sq),
           (A + 1) + (A - 1) * c + sq, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sq); }
    void highShelf(double f, double fs, double db)
    { double A = std::pow(10.0, db / 40), w = 2 * M_PI * f / fs, c = std::cos(w), s = std::sin(w), a = s / 2 * std::sqrt(2.0), sq = 2 * std::sqrt(A) * a;
      norm(A * ((A + 1) + (A - 1) * c + sq), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sq),
           (A + 1) - (A - 1) * c + sq, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sq); }
    void run(float* d, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const float x = d[i];
            const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x; y2 = y1; y1 = y; d[i] = y;
        }
    }
};

// Cubic (Catmull-Rom) read with zero outside the buffer.
inline float readCubic(const std::vector<float>& v, double pos)
{
    const int i = (int)std::floor(pos);
    const float f = (float)(pos - i);
    auto at = [&](int k) { return (k >= 0 && k < (int)v.size()) ? v[(size_t)k] : 0.0f; };
    const float xm = at(i - 1), x0 = at(i), x1 = at(i + 1), x2 = at(i + 2);
    return x0 + 0.5f * f * (x1 - xm + f * (2.0f * xm - 5.0f * x0 + 4.0f * x1 - x2 + f * (3.0f * (x0 - x1) + x2 - xm)));
}

// Resample `in` (rate inRate) to outRate, at most maxLen samples, into `out`.
inline void resampleTo(const std::vector<float>& in, double inRate, double outRate, int maxLen, std::vector<float>& out)
{
    const double ratio = inRate / outRate;
    int n = (int)std::floor((double)in.size() / ratio);
    if (n > maxLen) n = maxLen;
    if (n < 1) n = 1;
    out.assign((size_t)n, 0.0f);
    if (std::fabs(ratio - 1.0) < 1e-9) { for (int i = 0; i < n && i < (int)in.size(); ++i) out[(size_t)i] = in[(size_t)i]; return; }
    // simple anti-alias when downsampling: average over the ratio (box) before the cubic read
    if (ratio > 1.0)
    {
        std::vector<float> sm(in.size());
        const int w = (int)std::ceil(ratio);
        double acc = 0; int cnt = 0;
        for (size_t i = 0; i < in.size(); ++i)
        {
            acc += in[i]; ++cnt;
            if (cnt > w) { acc -= in[i - (size_t)w]; --cnt; }
            sm[i] = (float)(acc / cnt);
        }
        for (int i = 0; i < n; ++i) out[(size_t)i] = readCubic(sm, (double)i * ratio + 0.5 * (w - 1));
        return;
    }
    for (int i = 0; i < n; ++i) out[(size_t)i] = readCubic(in, (double)i * ratio);
}

// Scale both channels so their average energy is 1 (keeps slots at similar loudness).
inline void normaliseEnergy(std::vector<float> ch[2])
{
    double e = 0; size_t cnt = 0;
    for (int c = 0; c < 2; ++c) { for (float v : ch[c]) e += (double)v * v; cnt += ch[c].empty() ? 0 : 1; }
    if (cnt == 0 || e <= 1e-20) return;
    const float g = (float)(1.0 / std::sqrt(e / (double)cnt)) * 0.5f;   // 0.5 = ~-6 dB headroom
    for (int c = 0; c < 2; ++c) for (float& v : ch[c]) v *= g;
}

// raw[2] at rate fs -> out[2] (rendered, incl. predelay). Returns the length. bins: kBins values 0..1.
inline int renderSlot(const std::vector<float> raw[2], double fs, const SlotShape& s, std::vector<float> out[2], float* bins)
{
    const int rawLen = (int)std::min(raw[0].size(), raw[1].size());
    for (int b = 0; b < kBins; ++b) bins[b] = 0.0f;
    if (rawLen < 1) { out[0].clear(); out[1].clear(); return 0; }

    const double ratio = std::pow(2.0, (double)s.pitch / 12.0);
    int L = (int)std::floor((double)rawLen / ratio);
    L = std::min(L, kMaxIR);
    L = std::max(16, (int)std::lround(L * std::clamp(s.length, 1.0f, 100.0f) * 0.01f));
    const int pre = std::clamp((int)std::lround(s.predelay * 0.001 * fs), 0, kMaxIR - 16);
    if (L + pre > kMaxIR) L = kMaxIR - pre;

    std::vector<float> y[2];
    for (int c = 0; c < 2; ++c)
    {
        y[c].assign((size_t)L, 0.0f);
        if (std::fabs(ratio - 1.0) < 1e-6) for (int i = 0; i < L; ++i) y[c][(size_t)i] = raw[c][(size_t)i];
        else for (int i = 0; i < L; ++i) y[c][(size_t)i] = readCubic(raw[c], (double)i * ratio);

        Biq f;
        const double nyq = fs * 0.49;
        if (s.hp > 20.5f) { f = Biq(); f.hp(std::min((double)s.hp, nyq), fs); f.run(y[c].data(), L); f = Biq(); f.hp(std::min((double)s.hp, nyq), fs); f.run(y[c].data(), L); }
        if (s.lp < 19900.0f && s.lp < nyq) { f = Biq(); f.lp(s.lp, fs); f.run(y[c].data(), L); f = Biq(); f.lp(s.lp, fs); f.run(y[c].data(), L); }
        if (std::fabs(s.tone) > 0.5f)
        {   // tilt around 800 Hz: +/- 6 dB at the extremes
            const double db = s.tone * 0.06;
            f = Biq(); f.lowShelf(800.0, fs, -db); f.run(y[c].data(), L);
            f = Biq(); f.highShelf(std::min(800.0, nyq), fs, db); f.run(y[c].data(), L);
        }
        if (std::fabs(s.lsGain) > 0.05f) { f = Biq(); f.lowShelf(std::min((double)s.lsFreq, nyq), fs, s.lsGain); f.run(y[c].data(), L); }
        if (std::fabs(s.hsGain) > 0.05f) { f = Biq(); f.highShelf(std::min((double)s.hsFreq, nyq), fs, s.hsGain); f.run(y[c].data(), L); }
        if (std::fabs(s.eqGain) > 0.05f) { f = Biq(); f.peak(std::min((double)s.eqFreq, nyq), fs, s.eqGain, std::max(0.1f, s.eqQ)); f.run(y[c].data(), L); }
    }

    // envelope: attack fade-in, decay-point fade-out, decay curve
    const int att = (int)std::lround(std::clamp(s.attack, 0.0f, 100.0f) * 0.01f * L);
    const int dpt = std::max(att, (int)std::lround(std::clamp(s.decayPt, 0.0f, 100.0f) * 0.01f * L));
    const double T = (double)L / fs;
    const double d = std::clamp((double)s.decay, 25.0, 400.0) * 0.01;
    double k;   // exponent per second
    if (d < 1.0) k = -6.9 * (1.0 / d - 1.0) / T;
    else         k = 1.2 * std::log(d) / T;
    for (int i = 0; i < L; ++i)
    {
        float g = 1.0f;
        if (i < att) g = 0.5f - 0.5f * std::cos((float)M_PI * (float)i / (float)att);
        if (i > dpt && L - dpt > 1) g *= 0.5f + 0.5f * std::cos((float)M_PI * (float)(i - dpt) / (float)(L - dpt));
        float e = (float)std::exp(k * (double)i / fs);
        if (e > 8.0f) e = 8.0f;
        g *= e;
        y[0][(size_t)i] *= g; y[1][(size_t)i] *= g;
    }

    // preverb: equal-power crossfade towards the reversed IR
    const float p = std::clamp(s.preverb, 0.0f, 100.0f) * 0.01f;
    if (p > 0.001f)
    {
        const float gf = std::cos(p * (float)M_PI * 0.5f), gr = std::sin(p * (float)M_PI * 0.5f);
        for (int c = 0; c < 2; ++c)
        {
            std::vector<float>& v = y[c];
            for (int i = 0; i < L / 2; ++i)
            {
                const float a = v[(size_t)i], b = v[(size_t)(L - 1 - i)];
                v[(size_t)i] = gf * a + gr * b;
                v[(size_t)(L - 1 - i)] = gf * b + gr * a;
            }
        }
    }

    // display bins (relative to the slot's own peak, 48 dB range)
    float peakAll = 1e-9f;
    float pk[kBins];
    for (int b = 0; b < kBins; ++b)
    {
        const int i0 = (int)((long long)L * b / kBins), i1 = std::max(i0 + 1, (int)((long long)L * (b + 1) / kBins));
        float m = 0.0f;
        for (int i = i0; i < i1 && i < L; ++i) m = std::max(m, std::max(std::fabs(y[0][(size_t)i]), std::fabs(y[1][(size_t)i])));
        pk[b] = m; peakAll = std::max(peakAll, m);
    }
    for (int b = 0; b < kBins; ++b)
    {
        const float db = pk[b] > 1e-9f ? 20.0f * std::log10(pk[b] / peakAll) : -100.0f;
        bins[b] = std::clamp(1.0f + db / 48.0f, 0.0f, 1.0f);
    }

    // predelay
    const int total = L + pre;
    for (int c = 0; c < 2; ++c)
    {
        out[c].assign((size_t)total, 0.0f);
        std::copy(y[c].begin(), y[c].end(), out[c].begin() + pre);
    }
    return total;
}

} // namespace capsule

#endif
