#include "engine/voice/VoiceHead.h"

#include "base/IntMath.h"

#include <cstring>

namespace engine::voice
{
namespace
{
using kernels::kOne;

int channelsOf(const Head& h) noexcept { return h.buf->channels >= 2 ? 2 : 1; }

// Frames until d reaches B (d < B), at most cap; 0 when d >= B. (boundary − d + step − 1) / step, held to cap: a
// 64-bit division only in the block the range ends in (base/IntMath.h).
int framesUntil(Fixed d, Fixed boundary, Fixed step, int cap) noexcept
{
    return base::stepsUntil(d, boundary, step, cap);
}

void setGeometry(Head& h, const Region& r) noexcept
{
    const std::int64_t frames = h.buf->frames, end = r.end();
    const std::int64_t length = end - r.loopStart;
    h.loop = r.loop;
    h.loopLen = length * kOne;
    std::int64_t preroll;
    if (h.dir > 0)
    {
        h.stopD = end * kOne;
        h.loopEndD = end * kOne;
        preroll = r.loopStart;
    }
    else
    {
        h.stopD = (1 - r.start) * kOne;
        const auto reverseStart = h.mirroredLoop ? r.start : r.loopStart;
        h.loopEndD = (1 - reverseStart) * kOne;
        preroll = frames - (reverseStart + length);
    }
    const std::int64_t x = length / 2 < kSeamFrames ? length / 2 : kSeamFrames;
    h.xfade = x * kOne;
    h.xfadeSilent = preroll < x;
}

void wrapLoop(Head& h) noexcept
{
    if (h.d >= h.loopEndD)
    {
        const Fixed base = h.loopEndD - h.loopLen;
        h.d = base + base::modNear(h.d - base, h.loopLen); // (h.d − base) % h.loopLen: a pass on, one subtraction
    }
}

// The interpolator `kind` over float channels src (srcFrames frames, `pad` readable zero frames on each side) at
// pos / step: m frames into o[c].
void interpolate(InterpolatorKind kind, const float* const* src, int ch, std::int64_t srcFrames, int pad, Fixed pos,
                 Fixed step, bool unpitched, int dir, float* const o[2], int m) noexcept
{
    float* d[2] = {o[0], o[1]};
    switch (kind)
    {
        case InterpolatorKind::Sinc16: kernels::sinc16Checked(src, ch, srcFrames, pad, pos, step, d, m); break;
        case InterpolatorKind::Linear: kernels::scalar::linear(src, ch, pos, step, d, m); break;
        case InterpolatorKind::Hermite4:
            if (unpitched)
                kernels::copy(src, ch, kernels::indexOf(pos), dir, d, m); // unpitched: the common drum case
            else
                kernels::hermite4(src, ch, pos, step, d, m);
            break;
    }
}

// The taps an interpolator reads around a position's index: [index + lo, index + hi].
struct TapSpan
{
    int lo, hi;
};
TapSpan tapsOf(InterpolatorKind kind, bool unpitched) noexcept
{
    if (kind == InterpolatorKind::Sinc16)
        return {-(kernels::kSincTaps / 2 - 1), kernels::kSincTaps / 2};
    if (kind == InterpolatorKind::Linear)
        return {0, 1};
    return unpitched ? TapSpan {0, 0} : TapSpan {-1, 2};
}

// An int16 or packed 24-bit buffer (16- / 24-bit sample memory): the frames the kernel reads are converted to float
// into a stack window first, then the same kernel runs on the window with the position moved by whole frames (its
// fraction, and so every weight, unchanged). Either → float is exact and the window reads 0 outside the sample as the
// float buffer's padding does, so the output is bit-identical to a float buffer's. A pass covers at most kWindow
// source frames: very fast rates take several passes.
constexpr int kWindow = 512;

void readConverted(const SampleBuffer& b, int ch, InterpolatorKind interp, Fixed pos, Fixed step, bool unpitched,
                   int dir, float* const o[2], int m) noexcept
{
    if (unpitched && dir > 0) // a forward copy converts straight into the output
    {
        for (int c = 0; c < ch; ++c)
            dsp::readFrames(b, c, kernels::indexOf(pos), m, o[c]);
        return;
    }
    const TapSpan taps = tapsOf(interp, unpitched);
    const Fixed magnitude = step < 0 ? -step : step;
    const std::int64_t room = kWindow - (taps.hi - taps.lo) - 2; // index span one pass may cover
    // (k − 1)·|step| ≤ room frames: 1 + room / |step| of them, of which at most m are asked for. Held to m, that
    // is m itself at every rate but the very fast ones, without the 64-bit division (base/IntMath.h).
    const Fixed perPass = base::stepsWithin(room * kOne, magnitude, m);
    alignas(16) float window[2][kWindow];
    const float* src[2] = {window[0], window[1]};
    for (int done = 0; done < m;)
    {
        const int k = static_cast<int>(perPass < m - done ? perPass : m - done);
        const Fixed last = pos + static_cast<Fixed>(k - 1) * step;
        const std::int64_t first = kernels::indexOf(step > 0 ? pos : last) + taps.lo;
        const int len = static_cast<int>(kernels::indexOf(step > 0 ? last : pos) + taps.hi - first + 1);
        for (int c = 0; c < ch; ++c)
            dsp::readFrames(b, c, first, len, window[c]);
        float* dst[2] = {o[0] + done, o[1] + done};
        interpolate(interp, src, ch, len, 0, pos - first * kOne, step, unpitched, dir, dst, k);
        pos += static_cast<Fixed>(k) * step;
        done += k;
    }
}

// m frames read at direction-normalised position d into out[c] + offset.
void readAt(const Head& h, Fixed d, float* const out[2], int offset, int m) noexcept
{
    if (m <= 0)
        return;
    const Fixed pos = h.dir > 0 ? d : -d;
    const Fixed step = h.dir > 0 ? h.step : -h.step;
    float* o[2] = {out[0] + offset, out[1] + offset};
    readFrames(h.buf, pos, step, h.interp, o, m);
}

// The seam: outgoing at d, crossfaded into its continuation one loop length earlier (or into silence).
void readSeam(const Head& h, float* const out[2], float* const scratch[2], int offset, int m) noexcept
{
    readAt(h, h.d, out, offset, m);
    const Fixed zone = h.loopEndD - h.xfade;
    const float w0 = static_cast<float>(base::toDouble(h.d - zone) / base::toDouble(h.xfade));
    const float dw = static_cast<float>(base::toDouble(h.step) / base::toDouble(h.xfade));
    const int ch = channelsOf(h);
    if (h.xfadeSilent)
    {
        for (int c = 0; c < ch; ++c)
        {
            float* o = out[c] + offset;
            for (int j = 0; j < m; ++j)
                o[j] *= 1.0f - (w0 + static_cast<float>(j) * dw);
        }
        return;
    }
    readAt(h, h.d - h.loopLen, scratch, 0, m);
    for (int c = 0; c < ch; ++c)
    {
        float* o = out[c] + offset;
        const float* in = scratch[c];
        for (int j = 0; j < m; ++j)
            o[j] += (w0 + static_cast<float>(j) * dw) * (in[j] - o[j]);
    }
}
} // namespace

void readFrames(const SampleBuffer* buf, Fixed pos, Fixed step, InterpolatorKind interp, float* const out[2],
                int m) noexcept
{
    const int ch = buf->channels >= 2 ? 2 : 1;
    const int dir = step < 0 ? -1 : 1;
    const bool unpitched = interp == InterpolatorKind::Hermite4 && (step == kOne || step == -kOne)
                           && static_cast<std::uint32_t>(pos) == 0; // a whole frame at rate ±1: the drum case
    if (buf->format != dsp::SampleFormat::Float32)
    {
        readConverted(*buf, ch, interp, pos, step, unpitched, dir, out, m);
        return;
    }
    const float* src[2] = {buf->floats(0), buf->floats(1)};
    interpolate(interp, src, ch, buf->frames, SampleBuffer::pad, pos, step, unpitched, dir, out, m);
}

void beginHead(Head& h, const SampleBuffer* buf, const Region& region, Fixed step, InterpolatorKind interp) noexcept
{
    endHead(h);
    h = Head {};
    if (buf == nullptr || buf->frames <= 0 || step <= 0)
        return;
    const Region r = region.clamp(buf->frames);
    dsp::retain(buf);
    h.buf = buf;
    h.dir = r.reverse ? -1 : 1;
    h.step = step;
    h.interp = interp;
    setGeometry(h, r);
    h.d = h.dir > 0 ? r.start * kOne : (1 - r.end()) * kOne;
    h.active = true;
}

void setHeadRegion(Head& h, const Region& region) noexcept
{
    if (! h.active)
        return;
    const Region r = region.clamp(h.buf->frames);
    if (r.reverse != (h.dir < 0))
    {
        h.dir = -h.dir;
        h.d = -h.d;
        h.mirroredLoop = r.reverse;
    }
    setGeometry(h, r);
}

void endHead(Head& h) noexcept
{
    if (h.buf != nullptr)
        dsp::release(h.buf);
    h.buf = nullptr;
    h.active = false;
    h.fadeLeft = 0;
}

void fadeHead(Head& h, int frames) noexcept
{
    if (! h.active)
        return;
    frames = frames < 1 ? 1 : frames;
    if (h.fadeLeft > 0 && h.fadeLeft <= frames)
        return;
    h.fadeLeft = frames; // h.gain is the current gain (kept up to date while fading)
    h.delta = h.gain / static_cast<float>(frames);
}

bool readHeadSpan(const Head& h, Fixed& cursor, const float* out[2], int n, float* const converted[2]) noexcept
{
    // Match readFrames' whole-frame copy path. Keep interpolation, reverse playback,
    // loop seams and zero padding in renderHead.
    if (h.dir != 1 || n <= 0 || ! h.active || h.finished || ! h.buf || h.step != kOne || cursor < 0 ||
        static_cast<std::uint32_t>(cursor) != 0 || h.interp != InterpolatorKind::Hermite4)
        return false;
    // A one-frame loop wraps without a crossfade. Leave its wrap to renderHead too.
    if (h.loop && h.xfade == 0)
        return false;
    const Fixed limit = h.loop ? h.loopEndD - h.xfade : h.stopD;
    if (limit - cursor < n * kOne)
        return false;

    const auto start = kernels::indexOf(cursor);
    if (h.buf->format == dsp::SampleFormat::Float32)
    {
        out[0] = h.buf->floats(0) + start;
        out[1] = channelsOf(h) == 2 ? h.buf->floats(1) + start : out[0];
    }
    else
    {
        // Convert the entire pull once, including pulls spanning multiple output blocks.
        dsp::readFrames(*h.buf, 0, start, n, converted[0]);
        out[0] = converted[0];
        out[1] = out[0];
        if (channelsOf(h) == 2)
        {
            dsp::readFrames(*h.buf, 1, start, n, converted[1]);
            out[1] = converted[1];
        }
    }
    cursor += n * kOne;
    return true;
}

void renderHead(Head& h, float* const out[2], int n, float* const scratch[2]) noexcept
{
    int k = 0;
    while (k < n && h.active)
    {
        int m;
        if (h.loop)
        {
            wrapLoop(h);
            const Fixed zone = h.loopEndD - h.xfade;
            if (h.xfade > 0 && h.d >= zone)
            {
                m = framesUntil(h.d, h.loopEndD, h.step, n - k);
                readSeam(h, out, scratch, k, m);
            }
            else
            {
                m = framesUntil(h.d, zone, h.step, n - k);
                readAt(h, h.d, out, k, m);
            }
            h.d += m * h.step;
            k += m;
            wrapLoop(h);
        }
        else
        {
            m = framesUntil(h.d, h.stopD, h.step, n - k);
            if (m == 0)
            {
                h.finished = true;
                break;
            }
            readAt(h, h.d, out, k, m);
            h.d += m * h.step;
            k += m;
            if (h.d >= h.stopD)
            {
                h.finished = true;
                break;
            }
        }
    }
    const bool mono = h.buf == nullptr || channelsOf(h) == 1;
    if (k < n)
    {
        std::memset(out[0] + k, 0, static_cast<std::size_t>(n - k) * sizeof(float));
        if (! mono)
            std::memset(out[1] + k, 0, static_cast<std::size_t>(n - k) * sizeof(float));
    }
    if (mono)
        std::memcpy(out[1], out[0], static_cast<std::size_t>(n) * sizeof(float));
}

int skipHead(Head& h, int n) noexcept
{
    if (! h.active || n <= 0)
        return 0;
    if (h.loop)
    {
        wrapLoop(h);
        h.d += n * h.step;
        wrapLoop(h);
        return n;
    }
    const int m = framesUntil(h.d, h.stopD, h.step, n);
    h.d += m * h.step;
    if (h.d >= h.stopD)
        h.finished = true;
    return m;
}

void applyGain(Head& h, float* const out[2], int n) noexcept
{
    if (h.fadeLeft > 0)
    {
        const int m = h.fadeLeft < n ? h.fadeLeft : n;
        const float top = static_cast<float>(h.fadeLeft - 1), dg = h.delta; // frame j: (fadeLeft − 1 − j)·delta
        for (int c = 0; c < 2; ++c)
        {
            float* o = out[c];
            for (int j = 0; j < m; ++j)
                o[j] *= (top - static_cast<float>(j)) * dg;
            if (m < n)
                std::memset(o + m, 0, static_cast<std::size_t>(n - m) * sizeof(float));
        }
        h.fadeLeft -= m;
        h.gain = static_cast<float>(h.fadeLeft) * dg;
        if (h.fadeLeft == 0)
            endHead(h);
        return;
    }
    if (h.gain != 1.0f)
        for (int c = 0; c < 2; ++c)
            for (int j = 0; j < n; ++j)
                out[c][j] *= h.gain;
}

void addWithGain(Head& h, float* const dst[2], const float* const src[2], int n) noexcept
{
    if (h.fadeLeft <= 0)
    {
        const float g = h.gain;
        for (int c = 0; c < 2; ++c)
            for (int j = 0; j < n; ++j)
                dst[c][j] += src[c][j] * g;
        return;
    }
    const int m = h.fadeLeft < n ? h.fadeLeft : n;
    const float top = static_cast<float>(h.fadeLeft - 1), dg = h.delta; // frame j: (fadeLeft − 1 − j)·delta
    for (int c = 0; c < 2; ++c)
    {
        float* d = dst[c];
        const float* s = src[c];
        for (int j = 0; j < m; ++j)
            d[j] += s[j] * ((top - static_cast<float>(j)) * dg);
    }
    h.fadeLeft -= m;
    h.gain = static_cast<float>(h.fadeLeft) * dg;
    if (h.fadeLeft == 0)
        endHead(h);
}
} // namespace engine::voice
