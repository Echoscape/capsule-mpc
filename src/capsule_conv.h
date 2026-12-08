// capsule_conv.h - two-stage partitioned convolution with click-free IR swapping.
//
// SPDX-License-Identifier: MIT
//
// One stereo engine convolves the input with ONE blended impulse response (the four
// slots are mixed into a single IR by the worker thread, because convolution is
// linear: x*(a*A + b*B) == a*(x*A) + b*(x*B). That keeps the audio cost of four IRs
// equal to the cost of one).
//
//   Stage A: partitions of 128 samples (FFT 256) cover IR samples [0, 1920)
//   Stage B: partitions of 2048 samples (FFT 4096) cover IR samples [1920, end)
//
// Both stages are uniformly-partitioned overlap-save convolutions sharing their input
// spectra history ("frequency-domain delay line"). The engine runs on an internal
// 128-sample grid, so the wet signal has 128 samples (2.9 ms) of latency; stage B's
// output naturally arrives 2048 samples late, which is exactly where its IR segment
// starts (128 + 1920 = 2048), so no extra delay line is needed.
//
// Stage B's heavy spectral multiply-accumulate is spread evenly over the 16 small
// blocks of each 2048-sample period, so the CPU load per callback stays flat.
//
// IR changes: the worker fills an IRSet and hands it over with publish(). At the next
// stage-B boundary the engine starts accumulating the new set alongside the old one,
// and over the following 2048 samples it crossfades from old to new. Because the
// input history is shared, the reverb tail of what you already played continues
// through the new IR: no dropouts, no clicks.
//
// Realtime: process() and step() never allocate or lock. Memory is reserved up front.

#ifndef CAPSULE_CONV_H
#define CAPSULE_CONV_H

#include "capsule_fft.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace capsule {

static constexpr int kPA = 128, kNA = 256, kBinsA = 129, kKA = 15;      // stage A
static constexpr int kPB = 2048, kNB = 4096, kBinsB = 2049;             // stage B
static constexpr int kHeadLen = kPA * kKA;                              // 1920
static constexpr int kMaxIR = 144000;                                   // ~3.27 s at 44.1 kHz
static constexpr int kKB = (kMaxIR - kHeadLen + kPB - 1) / kPB;         // 70 tail partitions
static constexpr int kSubSteps = kPB / kPA;                             // 16

enum SetState { kFree = 0, kWorker = 1, kPending = 2, kAudio = 3 };

struct IRSet
{
    int numA = 0, numB = 0;
    std::vector<float> aRe, aIm;   // [ch][kKA][kBinsA]
    std::vector<float> bRe, bIm;   // [ch][kKB][kBinsB]
    std::atomic<int> state{kFree};
    bool silent = false;

    void allocate()
    {
        aRe.assign((size_t)2 * kKA * kBinsA, 0.0f); aIm = aRe;
        bRe.assign((size_t)2 * kKB * kBinsB, 0.0f); bIm = bRe;
    }
    float* ar(int ch, int p) { return &aRe[((size_t)ch * kKA + (size_t)p) * kBinsA]; }
    float* ai(int ch, int p) { return &aIm[((size_t)ch * kKA + (size_t)p) * kBinsA]; }
    float* br(int ch, int p) { return &bRe[((size_t)ch * kKB + (size_t)p) * kBinsB]; }
    float* bi(int ch, int p) { return &bIm[((size_t)ch * kKB + (size_t)p) * kBinsB]; }
};

// Fill an IRSet's spectra from a stereo IR (worker thread; uses its own FFT objects).
class IRSetBuilder
{
public:
    void init()
    {
        fa_.init(kNA); fb_.init(kNB);
        bufA_.assign(kNA, 0.0f); bufB_.assign(kNB, 0.0f);
    }
    void build(IRSet& s, const float* const* ir, int len)
    {
        if (len > kMaxIR) len = kMaxIR;
        if (len < 0) len = 0;
        s.numA = len > 0 ? std::min(kKA, (len + kPA - 1) / kPA) : 0;
        s.numB = len > kHeadLen ? std::min(kKB, (len - kHeadLen + kPB - 1) / kPB) : 0;
        const float scaleA = 1.0f / (float)kNA, scaleB = 1.0f / (float)kNB;
        for (int ch = 0; ch < 2; ++ch)
        {
            for (int p = 0; p < s.numA; ++p)
            {
                std::fill(bufA_.begin(), bufA_.end(), 0.0f);
                const int off = p * kPA;
                for (int i = 0; i < kPA && off + i < len && off + i < kHeadLen; ++i) bufA_[(size_t)i] = ir[ch][off + i] * scaleA;
                fa_.forward(bufA_.data(), s.ar(ch, p), s.ai(ch, p));
            }
            for (int p = 0; p < s.numB; ++p)
            {
                std::fill(bufB_.begin(), bufB_.end(), 0.0f);
                const int off = kHeadLen + p * kPB;
                for (int i = 0; i < kPB && off + i < len; ++i) bufB_[(size_t)i] = ir[ch][off + i] * scaleB;
                fb_.forward(bufB_.data(), s.br(ch, p), s.bi(ch, p));
            }
        }
    }
private:
    RealFFT fa_, fb_;
    std::vector<float> bufA_, bufB_;
};

class ConvEngine
{
public:
    // Allocate everything (call once, not on the audio thread).
    void init()
    {
        fa_.init(kNA); fb_.init(kNB);
        silent_.allocate(); silent_.silent = true; silent_.state.store(kAudio);
        winA_.assign((size_t)2 * kNA, 0.0f);
        fdlAr_.assign((size_t)2 * kKA * kBinsA, 0.0f); fdlAi_ = fdlAr_;
        winB_.assign((size_t)2 * kNB, 0.0f);
        fdlBr_.assign((size_t)2 * kKB * kBinsB, 0.0f); fdlBi_ = fdlBr_;
        for (int s = 0; s < 2; ++s)
        {
            accBr_[s].assign((size_t)2 * kBinsB, 0.0f); accBi_[s] = accBr_[s];
            outB_[s].assign((size_t)2 * kPB, 0.0f);
            outA_[s].assign((size_t)2 * kPA, 0.0f);
        }
        accAr_.assign(kBinsA, 0.0f); accAi_.assign(kBinsA, 0.0f);
        tmpA_.assign(kNA, 0.0f); tmpB_.assign(kNB, 0.0f);
        inBlk_.assign((size_t)2 * kPA, 0.0f); outBlk_.assign((size_t)2 * kPA, 0.0f);
        active_ = &silent_; incoming_ = nullptr; phase_ = 0;
        reset();
    }

    // Clear signal state (audio thread, on resume / state load). Keeps the current IR.
    void reset()
    {
        std::fill(winA_.begin(), winA_.end(), 0.0f);
        std::fill(fdlAr_.begin(), fdlAr_.end(), 0.0f); std::fill(fdlAi_.begin(), fdlAi_.end(), 0.0f);
        std::fill(winB_.begin(), winB_.end(), 0.0f);
        std::fill(fdlBr_.begin(), fdlBr_.end(), 0.0f); std::fill(fdlBi_.begin(), fdlBi_.end(), 0.0f);
        for (int s = 0; s < 2; ++s)
        {
            std::fill(accBr_[s].begin(), accBr_[s].end(), 0.0f); std::fill(accBi_[s].begin(), accBi_[s].end(), 0.0f);
            std::fill(outB_[s].begin(), outB_[s].end(), 0.0f); std::fill(outA_[s].begin(), outA_[s].end(), 0.0f);
        }
        std::fill(inBlk_.begin(), inBlk_.end(), 0.0f); std::fill(outBlk_.begin(), outBlk_.end(), 0.0f);
        headA_ = 0; headB_ = 0; jB_ = 0; pos_ = 0;
        // finish any transition instantly
        if (incoming_ != nullptr)
        {
            if (!active_->silent) active_->state.store(kFree, std::memory_order_release);
            active_ = incoming_; incoming_ = nullptr;
        }
        phase_ = 0;
    }

    // Worker hands over a filled set. Returns a set the worker may reuse (or nullptr).
    // (If a previous pending set was not picked up yet, it is returned to the worker.)
    IRSet* publish(IRSet* s)
    {
        s->state.store(kPending, std::memory_order_release);
        IRSet* old = pending_.exchange(s, std::memory_order_acq_rel);
        if (old != nullptr) old->state.store(kFree, std::memory_order_release);
        return old;
    }
    // Worker: try to take back the pending set (to overwrite it with newer data).
    bool reclaim(IRSet* s)
    {
        IRSet* expect = s;
        if (pending_.compare_exchange_strong(expect, nullptr, std::memory_order_acq_rel))
        { s->state.store(kWorker, std::memory_order_release); return true; }
        return false;
    }
    bool busy() const { return phase_ != 0 || pending_.load(std::memory_order_acquire) != nullptr; }

    // Process one sample pair. Wet output is delayed by kPA samples.
    inline void tick(float inL, float inR, float& outL, float& outR)
    {
        inBlk_[(size_t)pos_] = inL; inBlk_[(size_t)(kPA + pos_)] = inR;
        outL = outBlk_[(size_t)pos_]; outR = outBlk_[(size_t)(kPA + pos_)];
        if (++pos_ == kPA) { pos_ = 0; step(); }
    }

private:
    // ---- spectral multiply-accumulate (vectorisable) -------------------------
    static inline void cmac(float* __restrict ar, float* __restrict ai,
                            const float* __restrict xr, const float* __restrict xi,
                            const float* __restrict hr, const float* __restrict hi, int n)
    {
        for (int b = 0; b < n; ++b)
        {
            ar[b] += xr[b] * hr[b] - xi[b] * hi[b];
            ai[b] += xr[b] * hi[b] + xi[b] * hr[b];
        }
    }

    float* fAr(int ch, int slot) { return &fdlAr_[((size_t)ch * kKA + (size_t)slot) * kBinsA]; }
    float* fAi(int ch, int slot) { return &fdlAi_[((size_t)ch * kKA + (size_t)slot) * kBinsA]; }
    float* fBr(int ch, int slot) { return &fdlBr_[((size_t)ch * kKB + (size_t)slot) * kBinsB]; }
    float* fBi(int ch, int slot) { return &fdlBi_[((size_t)ch * kKB + (size_t)slot) * kBinsB]; }

    void accumulateB(int setIdx, IRSet* s, int pFrom, int pTo)
    {
        for (int p = pFrom; p < pTo && p < s->numB; ++p)
        {
            const int slot = (headB_ - p + kKB) % kKB;
            for (int ch = 0; ch < 2; ++ch)
                cmac(&accBr_[setIdx][(size_t)ch * kBinsB], &accBi_[setIdx][(size_t)ch * kBinsB],
                     fBr(ch, slot), fBi(ch, slot), s->br(ch, p), s->bi(ch, p), kBinsB);
        }
    }

    // Partitions 1..numB-1 split into 16 chunks, one per sub-step.
    static void chunk(int numB, int j, int& from, int& to)
    {
        const int n = numB > 1 ? numB - 1 : 0;
        from = 1 + (j * n) / kSubSteps;
        to = 1 + ((j + 1) * n) / kSubSteps;
    }

    void finishB(int setIdx, IRSet* s)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            float* ar = &accBr_[setIdx][(size_t)ch * kBinsB];
            float* ai = &accBi_[setIdx][(size_t)ch * kBinsB];
            float* ob = &outB_[setIdx][(size_t)ch * kPB];
            if (s->numB > 0)
            {
                cmac(ar, ai, fBr(ch, headB_), fBi(ch, headB_), s->br(ch, 0), s->bi(ch, 0), kBinsB);
                fb_.inverse(ar, ai, tmpB_.data());
                std::memcpy(ob, tmpB_.data() + kPB, sizeof(float) * kPB);
            }
            else std::memset(ob, 0, sizeof(float) * kPB);
            std::memset(ar, 0, sizeof(float) * kBinsB);
            std::memset(ai, 0, sizeof(float) * kBinsB);
        }
    }

    void computeA(int setIdx, IRSet* s)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            float* oa = &outA_[setIdx][(size_t)ch * kPA];
            if (s->numA == 0) { std::memset(oa, 0, sizeof(float) * kPA); continue; }
            std::memset(accAr_.data(), 0, sizeof(float) * kBinsA);
            std::memset(accAi_.data(), 0, sizeof(float) * kBinsA);
            for (int p = 0; p < s->numA; ++p)
            {
                const int slot = (headA_ - p + kKA) % kKA;
                cmac(accAr_.data(), accAi_.data(), fAr(ch, slot), fAi(ch, slot), s->ar(ch, p), s->ai(ch, p), kBinsA);
            }
            fa_.inverse(accAr_.data(), accAi_.data(), tmpA_.data());
            std::memcpy(oa, tmpA_.data() + kPA, sizeof(float) * kPA);
        }
    }

    void step()
    {
        // --- stage A input spectrum ---
        for (int ch = 0; ch < 2; ++ch)
        {
            float* w = &winA_[(size_t)ch * kNA];
            std::memmove(w, w + kPA, sizeof(float) * kPA);
            std::memcpy(w + kPA, &inBlk_[(size_t)ch * kPA], sizeof(float) * kPA);
            fa_.forward(w, fAr(ch, headA_), fAi(ch, headA_));
        }

        // --- stage B: collect input, spread the accumulation ---
        for (int ch = 0; ch < 2; ++ch)
            std::memcpy(&winB_[(size_t)ch * kNB + kPB + (size_t)jB_ * kPA], &inBlk_[(size_t)ch * kPA], sizeof(float) * kPA);

        // which sets accumulate this period: phase 0/1 -> active, phase 1/2 -> incoming
        int from, to;
        if (phase_ <= 1) { chunk(active_->numB, jB_, from, to); accumulateB(0, active_, from, to); }
        if (phase_ >= 1 && incoming_ != nullptr) { chunk(incoming_->numB, jB_, from, to); accumulateB(1, incoming_, from, to); }

        if (++jB_ == kSubSteps)
        {
            jB_ = 0;
            for (int ch = 0; ch < 2; ++ch)
                fb_.forward(&winB_[(size_t)ch * kNB], fBr(ch, headB_), fBi(ch, headB_));

            if (phase_ == 0)
            {
                finishB(0, active_);
                IRSet* take = pending_.exchange(nullptr, std::memory_order_acq_rel);
                if (take != nullptr)
                {
                    take->state.store(kAudio, std::memory_order_release);
                    incoming_ = take; phase_ = 1;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        std::memset(&accBr_[1][(size_t)ch * kBinsB], 0, sizeof(float) * kBinsB);
                        std::memset(&accBi_[1][(size_t)ch * kBinsB], 0, sizeof(float) * kBinsB);
                    }
                }
            }
            else if (phase_ == 1)
            {
                finishB(0, active_);
                finishB(1, incoming_);
                phase_ = 2;                       // crossfade during the coming period
            }
            else   // phase 2 finished: promote incoming
            {
                finishB(1, incoming_);
                // move incoming's outputs/accumulators into slot 0
                outB_[0].swap(outB_[1]);
                accBr_[0].swap(accBr_[1]); accBi_[0].swap(accBi_[1]);
                if (!active_->silent) active_->state.store(kFree, std::memory_order_release);
                active_ = incoming_; incoming_ = nullptr; phase_ = 0;
            }

            for (int ch = 0; ch < 2; ++ch)
            {
                float* w = &winB_[(size_t)ch * kNB];
                std::memmove(w, w + kPB, sizeof(float) * kPB);
            }
            headB_ = (headB_ + 1) % kKB;
        }

        // --- stage A outputs for the coming block ---
        computeA(0, active_);
        if (phase_ == 2) computeA(1, incoming_);

        // --- assemble the coming output block ---
        const size_t ob = (size_t)jB_ * kPA;
        for (int ch = 0; ch < 2; ++ch)
        {
            float* o = &outBlk_[(size_t)ch * kPA];
            const float* a0 = &outA_[0][(size_t)ch * kPA];
            const float* b0 = &outB_[0][(size_t)ch * kPB + ob];
            if (phase_ == 2)
            {
                const float* a1 = &outA_[1][(size_t)ch * kPA];
                const float* b1 = &outB_[1][(size_t)ch * kPB + ob];
                const float inv = 1.0f / (float)kPB;
                for (int i = 0; i < kPA; ++i)
                {
                    const float r = (float)(ob + (size_t)i + 1) * inv;
                    o[i] = (a0[i] + b0[i]) + r * ((a1[i] + b1[i]) - (a0[i] + b0[i]));
                }
            }
            else
                for (int i = 0; i < kPA; ++i) o[i] = a0[i] + b0[i];
        }
        headA_ = (headA_ + 1) % kKA;
    }

    RealFFT fa_, fb_;
    IRSet silent_;
    IRSet* active_ = nullptr;
    IRSet* incoming_ = nullptr;
    std::atomic<IRSet*> pending_{nullptr};
    int phase_ = 0;

    std::vector<float> winA_, fdlAr_, fdlAi_, accAr_, accAi_, tmpA_;
    std::vector<float> winB_, fdlBr_, fdlBi_, tmpB_;
    std::vector<float> accBr_[2], accBi_[2], outB_[2], outA_[2];
    std::vector<float> inBlk_, outBlk_;
    int headA_ = 0, headB_ = 0, jB_ = 0, pos_ = 0;
};

} // namespace capsule

#endif
