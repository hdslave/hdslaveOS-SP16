// Building blocks of the Reverb (engine/fx/effects/Reverb.h): an 8-line feedback delay network with input diffusion.
// Header-only, inline; the rings are allocated in prepare() only, every block function takes n <= kMaxN (64) samples.
//
//   Ring       one mono ring of exact length (no power-of-two rounding: one Reverb runs in each of the 34 FX slots).
//              Reads address an age (the sample written `age` writes ago, 1 = newest); a block read at integer age
//              copies at most two contiguous segments, a gliding read interpolates linearly. clear() is O(1): a fill
//              counter makes every sample written before it read as 0 (kClearState / second STOP never memset).
//   AllPass    a Schroeder all-pass of fixed integer delay M >= n + 1: z = v[t − M], v[t] = x + g·z, y = z − g·v[t].
//              Every read of a block is older than the block's writes, so the block runs as vector operations (no
//              per-sample recursion): read z, v = x + g·z, y = z − g·v, write v.
//   Fdn8       the late reverb. Eight lines of different lengths (mutually prime in samples); per sample
//                s_i = a_i·s_i + b_i·y_i                  one-pole absorbent filter per line (decay and damping)
//                u   = H8 · s                             unnormalised Walsh–Hadamard (±1), 1/√8 folded into b_i
//                v_i = u_i + c_i·in                       lines 1–3 take the left input, 5–7 the right
//              and the outputs are v_0 ± v_4 (lines 0 and 4 take no input: v_0 = Σ s, v_4 = Σ s_lo − Σ s_hi, so
//              left = 2·Σ s_lo, right = 2·Σ s_hi — the left input's first arrivals reach the left output only, the
//              matrix decorrelates the tail). Every line is at least n + 2 samples long, so all eight reads of a block
//              precede its writes: read 8 blocks, run the matrix per sample, write 8 blocks.
//              Vector path: lines 0–3 and 4–7 are two base::simd::F32x4; 4 samples of the 8 line blocks are
//              transposed (transpose4), the recursion and the 8-point Hadamard (swapPairs + swapHalves) run per sample on
//              the two vectors, and the results are transposed back. The scalar path runs the same float operations
//              in the same order (never fused, APP_FX_NOFUSE), so both are bit-equal on normal input.
//
// The absorbent filter of a line of D samples, for a decay time T (s) and a damping frequency fd: the DC gain is
// g = 10^(−3·D/(fs·T)) (−60 dB after T), and the loss in dB per pass at fd is kDampRatio times the DC loss
// (T60(fd) = T / kDampRatio), solved exactly for a one-pole H(z) = b/(1 − a·z⁻¹): with q = g^(2·(kDampRatio − 1))
// and c = cos(2π·fd/fs), B = (1 − q·c)/(1 − q), a = B − √(B² − 1), b = g·(1 − a). Every line decays at the same rate
// per second at every frequency (Jot's absorbent-filter condition, the one-pole approximation), so the tail has no
// ringing modes of the long lines. The pole is capped at a plain one-pole low-pass at fd (absorbent() below).
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/kernels/delay_kernels.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>


namespace dsp::reverb
{
using delay::kMaxN;

// ------------------------------------------------------------------------------------------------ Ring

class Ring
{
public:
    std::size_t prepare(int len) // message thread
    {
        len_ = len < 2 ? 2 : len;
        buf_ = std::make_unique<float[]>(static_cast<std::size_t>(len_)); // rt-ok: prepare(), message thread
        w_ = 0;
        clear();
        return sizeof(float) * static_cast<std::size_t>(len_);
    }
    void clear() noexcept
    {
        fill_ = 0;
        cursor_ = w_;
        span_ = len_;
    } // O(1)
    int length() const noexcept { return len_; }
    int maxAge() const noexcept { return len_ - 1; }

    // out[k] = the sample of age `age − k` (k = 0…n−1), measured before this block's writes; n <= age <= maxAge().
    void readInt(int age, float* out, int n) const noexcept
    {
        if (fill_ < age) // partly before the last clear(): those samples read as 0
        {
            for (int k = 0; k < n; ++k)
            {
                const int a = age - k;
                out[k] = a <= fill_ ? buf_[idx(a)] : 0.0f;
            }
            return;
        }
        const int i = idx(age);
        const int first = cursor_ < age && span_ - i < n ? span_ - i : n;
        if (first == kMaxN)
            delay::copyBlock(out, buf_.get() + i);
        else
            std::memcpy(out, buf_.get() + i, sizeof(float) * static_cast<std::size_t>(first));
        if (first < n)
            std::memcpy(out + first, buf_.get(), sizeof(float) * static_cast<std::size_t>(n - first));
    }
    // Linear-interpolated read of a gliding age: sample k at age a0 + k·da (a0, a0 + (n−1)·da >= n + 1, so both
    // neighbours precede the block's writes; <= maxAge() − 1).
    // The read position of sample k walks linearly: p_k = (w − a0) + k·(1 − da) (w = the write index at the block
    // start), wrapped into [0, len); j = trunc(p_k) is the older neighbour, j + 1 the newer, weight p_k − j.
    template <bool Vec> void readLerp(float a0, float da, float* out, int n) const noexcept
    {
        APP_FX_NOFUSE
        const float aMax = a0 > a0 + static_cast<float>(n - 1) * da ? a0 : a0 + static_cast<float>(n - 1) * da;
        const float lenf = static_cast<float>(len_);
        const float p0 = static_cast<float>(w_) - a0, step = 1.0f - da;
        const float* b = buf_.get();
        if (static_cast<float>(fill_) < aMax + 1.0f) // partly before the last clear(): those samples read as 0
        {
            for (int k = 0; k < n; ++k)
            {
                const float a = (a0 + static_cast<float>(k) * da) - static_cast<float>(k); // age from the block start
                const int ai = static_cast<int>(a);
                const float fr = a - static_cast<float>(ai);
                const float x0 = ai <= fill_ ? b[idx(ai)] : 0.0f, x1 = ai + 1 <= fill_ ? b[idx(ai + 1)] : 0.0f;
                out[k] = x0 + (x1 - x0) * fr;
            }
            return;
        }
        // Keep the tail's starting index explicit when the fixed-size block is inlined.
        const int body = Vec ? n - n % 4 : 0;
        if constexpr (Vec)
        {
            using namespace base::simd;
            // For slow modulation the 64 taps usually stay consecutive. Check
            // both ends of the affine index error before replacing gathers with
            // adjacent loads. Below 32768, 1/64 covers rounding of the product,
            // position and optional wrap. Keep the exact original weight math.
            if (n == kMaxN && len_ <= 32768 && step > 0.5f && step < 1.5f)
            {
                const bool wrap = p0 < 0.0f;
                const float start = wrap ? p0 + lenf : p0;
                const int j = static_cast<int>(start);
                const float f0 = start - static_cast<float>(j);
                const float f1 = f0 + static_cast<float>(kMaxN - 1) * (step - 1.0f);
                constexpr float guard = 1.0f / 64.0f;
                const int age = w_ - j + (wrap ? len_ : 0);
                const int at = idx(age);
                const int available = (cursor_ < age ? span_ : len_) - at;
                if (j >= 0 && j + kMaxN < len_ && available > kMaxN &&
                    f0 > guard && f0 < 1.0f - guard && f1 > guard && f1 < 1.0f - guard)
                {
                    const F32x4 base = F32x4::splat(p0), stride = F32x4::splat(step);
                    const F32x4 offset = F32x4::splat(wrap ? lenf : 0.0f);
                    F32x4 t = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
                    for (int k = 0; k < kMaxN; k += 4)
                    {
                        const F32x4 pos = (base + t * stride) + offset;
                        const F32x4 frac = pos - (t + F32x4::splat(static_cast<float>(j)));
                        const F32x4 a = F32x4::load(b + at + k), c = F32x4::load(b + at + k + 1);
                        (a + (c - a) * frac).store(out + k);
                        t = t + F32x4::splat(4.0f);
                    }
                    return;
                }
                // A faster glide can skip or repeat a tap. If neither clock
                // wraps, one integer offset still maps the entire block.
                const float last = (p0 + static_cast<float>(kMaxN - 1) * step) + (wrap ? lenf : 0.0f);
                const int stop = static_cast<int>(last) + 1;
                if (j >= 0 && stop < len_ && stop - j < available)
                {
                    const F32x4 base = F32x4::splat(p0), stride = F32x4::splat(step);
                    const F32x4 offset = F32x4::splat(wrap ? lenf : 0.0f);
                    const I32x4 shift = I32x4::splat(at - j);
                    F32x4 t = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
                    for (int k = 0; k < kMaxN; k += 4)
                    {
                        const F32x4 pos = (base + t * stride) + offset;
                        const auto logical = truncToInt(pos);
                        const F32x4 frac = pos - toFloat(logical);
                        F32x4 x0, x1;
                        loadPairs(b, logical + shift, x0, x1);
                        (x0 + (x1 - x0) * frac).store(out + k);
                        t = t + F32x4::splat(4.0f);
                    }
                    return;
                }
            }
            const F32x4 vp0 = F32x4::splat(p0), vstep = F32x4::splat(step), vlen = F32x4::splat(lenf),
                        zero = F32x4::zero(), four = F32x4::splat(4.0f);
            const I32x4 ilen = I32x4::splat(len_), one = I32x4::splat(1), izero = I32x4::splat(0);
            F32x4 kv = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
            for (int k = 0; k < body; k += 4)
            {
                F32x4 p = vp0 + kv * vstep;
                // Test finite positions by their bits to avoid scalar lane comparisons on ARMv7.
                // Negation leaves both zeros at tap 0. The wrapped position is nonnegative.
                p = select(greaterThan(bitsOf(zero - p), izero), p + vlen, p);
                p = select(greaterEqual(bitsOf(p), bitsOf(vlen)), zero, p);
                const I32x4 logical = truncToInt(p);
                const F32x4 fr = p - toFloat(logical);
                I32x4 j = logical;
                auto atEnd = equal(j + one, ilen);
                if (cursor_ != w_ || span_ != len_)
                {
                    // Choose the slot from its age. Keep the original floating-point
                    // clock for the interpolation weights even across either wrap.
                    const auto age = I32x4::splat(w_) - logical;
                    const auto raw = I32x4::splat(cursor_) - (age + select(greaterThan(age, izero), izero, ilen));
                    j = raw + select(greaterThan(izero, raw), I32x4::splat(span_), izero);
                    atEnd = equal(raw + one, izero);
                }
                const I32x4 jn = j + one;
                F32x4 x0, x1;
                if (! any(atEnd))
                    loadPairs(b, j, x0, x1);
                else
                {
                    x0 = gather(b, j);
                    x1 = gather(b, select(atEnd, izero, jn));
                }
                (x0 + (x1 - x0) * fr).store(out + k);
                kv = kv + four;
            }
        }
        for (int k = body; k < n; ++k)
        {
            float p = p0 + static_cast<float>(k) * step;
            if (p < 0.0f)
                p = p + lenf;
            if (p >= lenf) // a tiny negative p rounds to len exactly: that is position 0 (v1 read b[len])
                p = 0.0f;
            const int j = static_cast<int>(p);
            const float fr = p - static_cast<float>(j);
            const int age = w_ > j ? w_ - j : w_ - j + len_;
            const int at = idx(age);
            const int next = cursor_ == age - 1 ? 0 : at + 1;
            out[k] = b[at] + (b[next] - b[at]) * fr;
        }
    }
    // A bounded glide permits an early wrap. A span S covers age D
    // plus at most S * speed additional frames before the reader crosses
    // the seam. Keep two neighbours and a margin for float rounding.
    static int retention(float age, float speed) noexcept
    {
        return static_cast<int>(age * (1.0f / (1.0f - speed))) + 4;
    }

    // keep = 0 preserves the full ring for arbitrary jumps. Otherwise
    // each subsequent tap must respect the bound used for retention().
    // w_ keeps the original interpolation clock. cursor_ is the next
    // physical slot and span_ the wrap point of the previous cycle.
    void write(const float* in, int n, int keep = 0) noexcept
    {
        const int first = len_ - cursor_ < n ? len_ - cursor_ : n;
        if (first == kMaxN)
            delay::copyBlock(buf_.get() + cursor_, in);
        else
            std::memcpy(buf_.get() + cursor_, in, sizeof(float) * static_cast<std::size_t>(first));
        if (first < n)
            std::memcpy(buf_.get(), in + first, sizeof(float) * static_cast<std::size_t>(n - first));
        cursor_ += n;
        if (cursor_ >= len_)
        {
            cursor_ -= len_;
            span_ = len_;
        }
        else if (keep && cursor_ >= keep)
        {
            span_ = cursor_;
            cursor_ = 0;
        }
        w_ += n;
        if (w_ >= len_)
            w_ -= len_;
        fill_ = fill_ + n < len_ ? fill_ + n : len_;
    }

private:
    static APP_ALWAYS_INLINE void loadPairs(const float* b, base::simd::I32x4 j, base::simd::F32x4& x0,
                                            base::simd::F32x4& x1) noexcept
    {
#if APP_SIMD_NEON
        const auto ab = vcombine_f32(vld1_f32(b + j.lane(0)), vld1_f32(b + j.lane(1)));
        const auto cd = vcombine_f32(vld1_f32(b + j.lane(2)), vld1_f32(b + j.lane(3)));
        const auto taps = vuzpq_f32(ab, cd);
        x0 = base::simd::F32x4{taps.val[0]};
        x1 = base::simd::F32x4{taps.val[1]};
#else
        x0 = gather(b, j);
        x1 = gather(b, j + base::simd::I32x4::splat(1));
#endif
    }
    int idx(int age) const noexcept
    {
        const int i = cursor_ - age;
        return i < 0 ? i + span_ : i;
    }
    int cursor_ = 0, span_ = 2;
    std::unique_ptr<float[]> buf_;
    int len_ = 2, w_ = 0, fill_ = 0;
};

// ------------------------------------------------------------------------------------------------ AllPass

class AllPass
{
public:
    std::size_t prepare(int delaySamples, float g) // delaySamples >= kMaxN + 1
    {
        m_ = delaySamples < kMaxN + 1 ? kMaxN + 1 : delaySamples;
        g_ = g;
        // Every sample is read once, exactly when its slot can be reused.
        // Keep one fixed delay per diffuser and replace the expired samples in place.
        buf_ = std::make_unique<float[]>(static_cast<std::size_t>(m_)); // rt-ok: prepare, message thread
        clear();
        return sizeof(float) * static_cast<std::size_t>(m_);
    }
    void clear() noexcept { pos_ = 0; full_ = false; }
    int delay() const noexcept { return m_; }
    template <bool Vec> void process(float* x, int n) noexcept
    {
        APP_FX_NOFUSE
        const float g = g_;
        if constexpr (Vec)
        {
            if (full_ && n == kMaxN && pos_ + kMaxN <= m_)
            {
                using base::simd::F32x4;
                float* slot = buf_.get() + pos_;
                for (int k = 0; k < kMaxN; k += 4)
                {
                    const auto z = F32x4::load(slot + k);
                    const auto v = F32x4::load(x + k) + z * g;
                    v.store(slot + k);
                    (z - v * g).store(x + k);
                }
                pos_ = pos_ + kMaxN == m_ ? 0 : pos_ + kMaxN;
                return;
            }
        }
        while (n > 0)
        {
            const int count = n < m_ - pos_ ? n : m_ - pos_;
            float* slot = buf_.get() + pos_;
            int k = 0;
            if constexpr (Vec)
            {
                using base::simd::F32x4;
                for (; k + 4 <= count; k += 4)
                {
                    const auto z = full_ ? F32x4::load(slot + k) : F32x4::zero();
                    const auto v = F32x4::load(x + k) + z * g;
                    v.store(slot + k);
                    (z - v * g).store(x + k);
                }
            }
            for (; k < count; ++k)
            {
                const float z = full_ ? slot[k] : 0.0f;
                const float v = x[k] + z * g;
                slot[k] = v;
                x[k] = z - v * g;
            }
            x += count;
            n -= count;
            pos_ += count;
            if (pos_ == m_)
            {
                pos_ = 0;
                full_ = true;
            }
        }
    }

private:
    std::unique_ptr<float[]> buf_;
    int m_ = kMaxN + 1, pos_ = 0;
    float g_ = 0.0f;
    bool full_ = false;
};

// ------------------------------------------------------------------------------------------------ Fdn8

class Fdn8
{
public:
    static constexpr int kLines = 8;
    static constexpr float kRoomGains[4] = {0.0f, 1.0f, -1.0f, 1.0f};
    static constexpr float kRoomGlide = 0.03f;
    struct Filters
    {
        alignas(16) float a[kLines], b[kLines];
    };

    // maxDelay[i]: the longest delay line i may glide to (samples, >= kMaxN + 2).
    std::size_t prepare(const float (&maxDelay)[kLines])
    {
        std::size_t b = 0;
        for (int i = 0; i < kLines; ++i)
            b += ring_[i].prepare(static_cast<int>(maxDelay[i]) + 4);
        clear();
        return b;
    }
    void clear() noexcept
    {
        for (auto& r : ring_)
            r.clear();
        for (auto& s : st_)
            s = 0.0f;
    }
    // Input gains: lines 0–3 take the left input, lines 4–7 the right (gain[i] × its side's sample).
    void setInputGains(const float (&gain)[kLines]) noexcept
    {
        for (int i = 0; i < kLines; ++i)
            c_[i] = gain[i];
    }
    // The line filters (b already includes the 1/√8 of the matrix).
    void setFilter(int i, float a, float b) noexcept
    {
        a_[i] = a;
        b_[i] = b;
    }
    float filterA(int i) const noexcept { return a_[i]; }
    float filterB(int i) const noexcept { return b_[i]; }
    int maxAge(int i) const noexcept { return ring_[i].maxAge(); }

    // One block. delay0/delay1: each line's delay (samples) at the block start and at its end (equal integers: the
    // plain copy path). inL/inR: the network input; outL/outR: its output (may alias neither input).
    // The room specialization uses fixed input gains and bounded modulation.
    // An optional filter endpoint interpolates the feedback coefficients across this block.
    template <bool Vec, bool room = false>
    void process(const float* inL, const float* inR, float* outL, float* outR, const float (&delay0)[kLines],
                 const float (&delay1)[kLines], int n, const Filters* end = nullptr) noexcept
    {
        APP_FX_NOFUSE
        // The matrix reads all eight lanes of a tile before it writes any output.
        // Reuse that tile for feedback, saving 2 KiB of stack and cache footprint.
        alignas(32) float v[kLines][kMaxN];
        for (int i = 0; i < kLines; ++i)
        {
            const float d0 = delay0[i], d1 = delay1[i];
            const int di = static_cast<int>(d0);
            if (d0 == d1 && static_cast<float>(di) == d0)
                ring_[i].readInt(di, v[i], n);
            else
                ring_[i].template readLerp<Vec>(d0, (d1 - d0) / static_cast<float>(n), v[i], n);
        }
        Filters step;
        if (end && n > 0)
        {
            const float inv = 1.0f / static_cast<float>(n);
            for (int i = 0; i < kLines; ++i)
            {
                step.a[i] = (end->a[i] - a_[i]) * inv;
                step.b[i] = (end->b[i] - b_[i]) * inv;
            }
        }
        int k = 0;
        if constexpr (Vec)
            k = matrixVector<room>(v, inL, inR, n, end ? &step : nullptr);
        matrixScalar<room>(v, inL, inR, k, n, end ? &step : nullptr);
        if (end)
            for (int i = 0; i < kLines; ++i)
                setFilter(i, end->a[i], end->b[i]);
        for (int i = 0; i < kLines; ++i)
        {
            // Maximum sine slope is 2π × 1.07 Hz × 0.25 ms < 0.002.
            const int keep = room ? Ring::retention(delay1[i], kRoomGlide + 0.002f) : 0;
            ring_[i].write(v[i], n, keep);
        }
        // outputs: left = v0 + v4 = 2·Σ s_lo, right = v0 − v4 = 2·Σ s_hi (lines 0 and 4 take no input)
        int j = 0;
        if constexpr (Vec)
            for (; j + 4 <= n; j += 4)
            {
                using base::simd::F32x4;
                const F32x4 a = F32x4::load(v[0] + j), c = F32x4::load(v[4] + j);
                (a + c).store(outL + j);
                (a - c).store(outR + j);
            }
        for (; j < n; ++j)
        {
            outL[j] = v[0][j] + v[4][j];
            outR[j] = v[0][j] - v[4][j];
        }
    }

private:
    // After the filter recurrences, run each butterfly on four
    // consecutive samples. The line order matches the scalar transform.
    template <bool room> static void mixLines(base::simd::F32x4 (&x)[4], const float* gains, const float* input) noexcept
    {
        const auto t0 = x[0] + x[1], t1 = x[0] - x[1];
        const auto t2 = x[2] + x[3], t3 = x[2] - x[3];
        const auto in = base::simd::F32x4::load(input);
        if constexpr (room)
        {
            // Both halves use [0, 1, -1, 1]. Preserve the sign of a zero
            // in the unused input term as in the scalar matrix.
            static_assert(kRoomGains[0] == 0 && kRoomGains[1] == 1 && kRoomGains[2] == -1 && kRoomGains[3] == 1);
            x[0] = (t0 + t2) + in * 0.0f;
            x[1] = (t1 + t3) + in;
            x[2] = (t0 - t2) - in;
            x[3] = (t1 - t3) + in;
        }
        else
        {
            x[0] = (t0 + t2) + in * gains[0];
            x[1] = (t1 + t3) + in * gains[1];
            x[2] = (t0 - t2) + in * gains[2];
            x[3] = (t1 - t3) + in * gains[3];
        }
    }
    // Four samples at a time, the four lines of each half in one vector; returns the samples done (matrixScalar
    // finishes the tail and keeps the state). The same operations as matrixScalar, lane for lane.
    template <bool room> int matrixVector(float (&v)[kLines][kMaxN], const float* inL, const float* inR,
                     int n, const Filters* step) noexcept
    {
        APP_FX_NOFUSE
        using namespace base::simd;
        F32x4 aLo = F32x4::load(a_), aHi = F32x4::load(a_ + 4), bLo = F32x4::load(b_), bHi = F32x4::load(b_ + 4);
        F32x4 sLo = F32x4::load(st_), sHi = F32x4::load(st_ + 4);
        int k = 0;
        for (; k + 4 <= n; k += 4)
        {
            F32x4 lo[4], hi[4];
            for (int i = 0; i < 4; ++i)
            {
                lo[i] = F32x4::load(v[i] + k);
                hi[i] = F32x4::load(v[i + 4] + k);
            }
            transpose4(lo[0], lo[1], lo[2], lo[3]); // lo[j] = lines 0–3 at sample k + j
            transpose4(hi[0], hi[1], hi[2], hi[3]);
            for (int j = 0; j < 4; ++j)
            {
                sLo = sLo * aLo + lo[j] * bLo;
                sHi = sHi * aHi + hi[j] * bHi;
                if (step)
                {
                    aLo = aLo + F32x4::load(step->a);
                    aHi = aHi + F32x4::load(step->a + 4);
                    bLo = bLo + F32x4::load(step->b);
                    bHi = bHi + F32x4::load(step->b + 4);
                }
                lo[j] = sLo + sHi;
                hi[j] = sLo - sHi;
            }
            transpose4(lo[0], lo[1], lo[2], lo[3]);
            transpose4(hi[0], hi[1], hi[2], hi[3]);
            mixLines<room>(lo, c_, inL + k);
            mixLines<room>(hi, c_ + 4, inR + k);
            for (int i = 0; i < 4; ++i)
            {
                lo[i].store(v[i] + k);
                hi[i].store(v[i + 4] + k);
            }
        }
        sLo.store(st_);
        sHi.store(st_ + 4);
        if (step && k < n) // continue from the same coefficients in the scalar remainder
        {
            aLo.store(a_);
            aHi.store(a_ + 4);
            bLo.store(b_);
            bHi.store(b_ + 4);
        }
        return k;
    }
    template <bool room> void matrixScalar(float (&v)[kLines][kMaxN], const float* inL, const float* inR,
                      int k0, int n, const Filters* step) noexcept
    {
        APP_FX_NOFUSE
        float lo[4], hi[4];
        for (int i = 0; i < 4; ++i)
        {
            lo[i] = st_[i];
            hi[i] = st_[i + 4];
        }
        for (int k = k0; k < n; ++k)
        {
            float p[4], m[4], uLo[4], uHi[4];
            for (int i = 0; i < 4; ++i)
            {
                lo[i] = lo[i] * a_[i] + v[i][k] * b_[i];
                hi[i] = hi[i] * a_[i + 4] + v[i + 4][k] * b_[i + 4];
                p[i] = lo[i] + hi[i];
                m[i] = lo[i] - hi[i];
            }
            if (step)
                for (int i = 0; i < kLines; ++i)
                {
                    a_[i] += step->a[i];
                    b_[i] += step->b[i];
                }
            h4(p, uLo);
            h4(m, uHi);
            const float xl = inL[k], xr = inR[k];
            for (int i = 0; i < 4; ++i)
            {
                const auto* gains = room ? kRoomGains : c_;
                v[i][k] = uLo[i] + gains[i] * xl;
                v[i + 4][k] = uHi[i] + gains[room ? i : i + 4] * xr;
            }
        }
        for (int i = 0; i < 4; ++i)
        {
            st_[i] = lo[i];
            st_[i + 4] = hi[i];
        }
    }
    // The 4-point Walsh–Hadamard butterflies in the vector lane order: t = x·(+,−,+,−) + swap-pairs(x),
    // u = t·(+,+,−,−) + swap-halves(t) (x·(−1) + y is exactly y − x).
    static void h4(const float* x, float* u) noexcept
    {
        APP_FX_NOFUSE
        const float t0 = x[0] * 1.0f + x[1], t1 = x[1] * -1.0f + x[0];
        const float t2 = x[2] * 1.0f + x[3], t3 = x[3] * -1.0f + x[2];
        u[0] = t0 * 1.0f + t2;
        u[1] = t1 * 1.0f + t3;
        u[2] = t2 * -1.0f + t0;
        u[3] = t3 * -1.0f + t1;
    }


    Ring ring_[kLines];
    alignas(16) float st_[kLines]{};
    alignas(16) float a_[kLines]{};
    alignas(16) float b_[kLines]{};
    alignas(16) float c_[kLines]{};
};

// ------------------------------------------------------------------------------------------------ helpers

// The one-pole absorbent filter of a line (see the header): DC gain g, T60(fd) = T60 / ratio — but never darker per
// pass than a plain one-pole low-pass at fd (−3 dB at fd): with a short T60 the ratio alone would put the pole
// near 1 and darken everything far below fd.
inline void absorbent(double delaySamples, double fs, double t60, double fd, double ratio, float& a, float& b) noexcept
{
    // Live edits update eight lines together. The usual damping ratio of three makes q exactly g⁴.
    const double g = std::exp((-3.0 * std::numbers::ln10) * delaySamples / (fs * t60));
    const double q = ratio == 3.0 ? (g * g) * (g * g) : std::pow(g, 2.0 * (ratio - 1.0));
    const double c = std::cos(2.0 * delay::kPi * fd / fs);
    double pole = 0.0;
    if (q < 1.0)
    {
        const double B = (1.0 - q * c) / (1.0 - q);
        pole = B - std::sqrt(B * B - 1.0);
    }
    const double cut = (2.0 - c) - std::sqrt((2.0 - c) * (2.0 - c) - 1.0); // |H(fd)|/|H(0)| = 1/√2
    pole = pole < cut ? pole : cut;
    a = static_cast<float>(pole);
    b = static_cast<float>(g * (1.0 - pole));
}

// A slow sine (the line modulation): a phasor rotated once per block, renormalised so it never drifts.
struct BlockSine
{
    float c = 1.0f, s = 0.0f, rc = 1.0f, rs = 0.0f;
    void setRate(double hz, double fs, int n) noexcept
    {
        const double w = 2.0 * delay::kPi * hz * static_cast<double>(n) / fs;
        rc = static_cast<float>(std::cos(w));
        rs = static_cast<float>(std::sin(w));
    }
    void setPhase(double turns) noexcept
    {
        c = static_cast<float>(std::cos(2.0 * delay::kPi * turns));
        s = static_cast<float>(std::sin(2.0 * delay::kPi * turns));
    }
    float advance() noexcept // the value at the end of the block
    {
        APP_FX_NOFUSE
        const float nc = c * rc - s * rs, ns = s * rc + c * rs;
        const float k = 1.5f - 0.5f * (nc * nc + ns * ns);
        c = nc * k;
        s = ns * k;
        return s;
    }
};
} // namespace dsp::reverb
