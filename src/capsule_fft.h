// capsule_fft.h - small real FFT (radix-2) for Capsule's partitioned convolution.
//
// SPDX-License-Identifier: MIT
//
// RealFFT(N): forward() turns N real samples into N/2+1 complex bins stored as two
// separate arrays (re[], im[]) so the spectral multiply-accumulate loops vectorise.
// inverse() is UNSCALED: inverse(forward(x)) == N * x. Capsule folds the 1/N into the
// impulse-response spectra so no per-block scaling is needed.
//
// Allocation happens only in init(); forward()/inverse() are realtime-safe.

#ifndef CAPSULE_FFT_H
#define CAPSULE_FFT_H

#include <cmath>
#include <cstddef>
#include <vector>

namespace capsule {

class RealFFT
{
public:
    void init(int n)
    {
        n_ = n; m_ = n / 2;
        int bits = 0; while ((1 << bits) < m_) ++bits;
        rev_.assign((size_t)m_, 0);
        for (int i = 0; i < m_; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            rev_[(size_t)i] = r;
        }
        // twiddles for the M-point complex FFT: exp(-2 pi i k / M), k < M/2
        twr_.resize((size_t)(m_ / 2 > 0 ? m_ / 2 : 1)); twi_.resize(twr_.size());
        for (int k = 0; k < m_ / 2; ++k)
        {
            const double a = -2.0 * M_PI * k / m_;
            twr_[(size_t)k] = (float)std::cos(a); twi_[(size_t)k] = (float)std::sin(a);
        }
        // split twiddles for the real <-> complex packing: exp(-2 pi i k / N), k <= M
        spr_.resize((size_t)m_ + 1); spi_.resize((size_t)m_ + 1);
        for (int k = 0; k <= m_; ++k)
        {
            const double a = -2.0 * M_PI * k / n_;
            spr_[(size_t)k] = (float)std::cos(a); spi_[(size_t)k] = (float)std::sin(a);
        }
        zr_.assign((size_t)m_, 0.0f); zi_.assign((size_t)m_, 0.0f);
    }

    int size() const { return n_; }
    int bins() const { return m_ + 1; }

    // in: n_ reals. re/im: m_+1 bins.
    void forward(const float* in, float* re, float* im)
    {
        for (int i = 0; i < m_; ++i)
        {
            const int r = rev_[(size_t)i];
            zr_[(size_t)r] = in[2 * i];
            zi_[(size_t)r] = in[2 * i + 1];
        }
        cfft(false);
        // X[k] = Fe[k] + W^k Fo[k]
        //   Fe = (Z[k] + conj Z[M-k]) / 2,  Fo = (Z[k] - conj Z[M-k]) / (2i)
        re[0] = zr_[0] + zi_[0]; im[0] = 0.0f;
        re[m_] = zr_[0] - zi_[0]; im[m_] = 0.0f;
        for (int k = 1; k < m_; ++k)
        {
            const float ar = zr_[(size_t)k],      ai = zi_[(size_t)k];
            const float br = zr_[(size_t)(m_ - k)], bi = -zi_[(size_t)(m_ - k)];   // conj Z[M-k]
            const float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi);
            // (a - b) / (2i) = -i (a - b) / 2  -> (dr, di) = ( (ai-bi)/2, -(ar-br)/2 )
            const float or_ = 0.5f * (ai - bi), oi = -0.5f * (ar - br);
            const float wr = spr_[(size_t)k], wi = spi_[(size_t)k];
            re[k] = er + (wr * or_ - wi * oi);
            im[k] = ei + (wr * oi + wi * or_);
        }
    }

    // re/im: m_+1 bins. out: n_ reals, scaled by n_ (unscaled transform).
    void inverse(const float* re, const float* im, float* out)
    {
        // Z[k] = Fe[k] + i Fo[k],  Fe = (X[k] + conj X[M-k]),  Fo = (X[k] - conj X[M-k]) W^-k
        for (int k = 0; k < m_; ++k)
        {
            const float ar = re[k], ai = im[k];
            const float br = re[m_ - k], bi = -im[m_ - k];
            const float er = ar + br, ei = ai + bi;
            const float dr = ar - br, di = ai - bi;
            const float wr = spr_[(size_t)k], wi = -spi_[(size_t)k];   // W^-k
            const float or_ = dr * wr - di * wi, oi = dr * wi + di * wr;
            // Z = Fe + i Fo
            const int r = rev_[(size_t)k];
            zr_[(size_t)r] = er - oi;
            zi_[(size_t)r] = ei + or_;
        }
        cfft(true);
        for (int i = 0; i < m_; ++i)
        {
            out[2 * i] = zr_[(size_t)i];
            out[2 * i + 1] = zi_[(size_t)i];
        }
    }

private:
    // in-place iterative radix-2 on zr_/zi_ (input already bit-reversed). Unscaled.
    void cfft(bool inv)
    {
        for (int len = 2; len <= m_; len <<= 1)
        {
            const int half = len >> 1;
            const int step = m_ / len;
            for (int i = 0; i < m_; i += len)
            {
                for (int j = 0; j < half; ++j)
                {
                    const float wr = twr_[(size_t)(j * step)];
                    const float wi = inv ? -twi_[(size_t)(j * step)] : twi_[(size_t)(j * step)];
                    const size_t a = (size_t)(i + j), b = (size_t)(i + j + half);
                    const float tr = zr_[b] * wr - zi_[b] * wi;
                    const float ti = zr_[b] * wi + zi_[b] * wr;
                    zr_[b] = zr_[a] - tr; zi_[b] = zi_[a] - ti;
                    zr_[a] += tr;         zi_[a] += ti;
                }
            }
        }
    }

    int n_ = 0, m_ = 0;
    std::vector<int> rev_;
    std::vector<float> twr_, twi_, spr_, spi_, zr_, zi_;
};

} // namespace capsule

#endif
