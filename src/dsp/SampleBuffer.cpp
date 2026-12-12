// dsp::retain / release, the buffer storage and the reader API (SampleBuffer.h).
#include "dsp/SampleBuffer.h"

#include "base/NearMath.h"
#include "base/simd/Pcm.h"

#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new> // rt-ok: allocation lives on worker threads (allocateSampleBuffer / freeSampleBuffer)

namespace dsp
{
namespace
{
constexpr std::size_t kAlign = 16;
static_assert(SampleBuffer::pad * sizeof(float) <= kAlign && SampleBuffer::pad * sizeof(std::int16_t) <= kAlign &&
                  SampleBuffer::pad * sizeof(Int24) <= kAlign,
              "one 16-byte lead keeps data[c] aligned and covers the pad in every format");

// The allocation: this header, then channel 0 [lead | frames | tail, rounded to 16 bytes], then channel 1. The lead
// and the tail are 16 zero bytes each (4 floats, 8 int16 or 5 packed 24-bit values, ≥ pad frames in every format).
struct alignas(kAlign) Block
{
    SampleBuffer buffer;
    std::size_t bytes;
    std::size_t stride; // bytes per channel, a multiple of kAlign
};
static_assert(offsetof(Block, buffer) == 0, "a SampleBuffer* is its Block*");
constexpr std::size_t kHeader = (sizeof(Block) + kAlign - 1) / kAlign * kAlign;

std::atomic<std::uint64_t> zeroReleases{0};

std::size_t strideFor(std::int64_t frames, SampleFormat format) noexcept
{
    const std::size_t b = static_cast<std::size_t>(frames) * bytesPerSample(format) + 2 * kAlign;
    return (b + kAlign - 1) / kAlign * kAlign;
}

Block* blockOf(const SampleBuffer* b) noexcept
{
    return static_cast<Block*>(static_cast<void*>(const_cast<SampleBuffer*>(b))); // offset 0, Block-aligned
}
} // namespace

std::size_t bytesPerSample(SampleFormat f) noexcept
{
    return f == SampleFormat::Int16 ? sizeof(std::int16_t) : f == SampleFormat::Int24 ? sizeof(Int24) : sizeof(float);
}

void readFrames(const SampleBuffer& b, int c, std::int64_t start, int count, float* out) noexcept
{
    if (count <= 0)
        return;
    // Most windows are entirely inside the sample. Trim only the ends that need silence.
    if (start < 0) [[unlikely]]
    {
        // Compare before negating so even the most negative start can be silenced.
        const int leading = start <= -count ? count : static_cast<int>(-start);
        std::memset(out, 0, static_cast<std::size_t>(leading) * sizeof(float));
        if (leading == count)
            return;
        out += leading;
        count -= leading;
        start = 0;
    }
    const std::int64_t remaining = b.frames - start;
    if (remaining < count) [[unlikely]]
    {
        const int valid = remaining > 0 ? static_cast<int>(remaining) : 0;
        std::memset(out + valid, 0, static_cast<std::size_t>(count - valid) * sizeof(float));
        if (valid == 0)
            return;
        count = valid;
    }
    if (b.format == SampleFormat::Int16)
    {
        const std::int16_t* s = static_cast<const std::int16_t*>(b.data[c & 1]) + start;
        for (int i = base::simd::readS16(s, count, out); i < count; ++i)
            out[i] = toFloat(s[i]);
    }
    else if (b.format == SampleFormat::Int24)
    {
        const Int24* s = static_cast<const Int24*>(b.data[c & 1]) + start;
        const int done = base::simd::readS24LE(reinterpret_cast<const std::uint8_t*>(s), count, out);
        for (int i = done; i < count; ++i)
            out[i] = toFloat(s[i]);
    }
    else
        std::memcpy(out, static_cast<const float*>(b.data[c & 1]) + start,
                    static_cast<std::size_t>(count) * sizeof(float));
}

bool packInt16(const float* in, std::int16_t* out, std::int64_t count) noexcept
{
    // One branch-free pass: clamp (NaN → −32768), truncate, convert back, and collect any bit that differs from the
    // input (a fraction, −0.0, NaN, ±1.0 and beyond all do). The clamp is written out (base/NearMath.h): where the
    // compiler does not turn std::fmax / std::fmin into instructions, as on the unit, they are two calls a sample.
    std::uint32_t differs = 0;
    for (std::int64_t i = 0; i < count; ++i)
    {
        const float y = base::fminExact(base::fmaxExact(in[i] * 32768.0f, -32768.0f), 32767.0f); // fmin(fmax())
        const auto v = static_cast<std::int16_t>(static_cast<std::int32_t>(y));
        differs |= std::bit_cast<std::uint32_t>(toFloat(v)) ^ std::bit_cast<std::uint32_t>(in[i]);
        out[i] = v;
    }
    return differs == 0;
}

bool packInt24(const float* in, Int24* out, std::int64_t count) noexcept
{
    // As packInt16: clamp (NaN → −2^23), truncate, store the three low bytes, convert back and collect any bit that
    // differs from the input.
    std::uint32_t differs = 0;
    for (std::int64_t i = 0; i < count; ++i)
    {
        const float y = std::fmin(std::fmax(in[i] * 8388608.0f, -8388608.0f), 8388607.0f);
        const auto v = static_cast<std::uint32_t>(static_cast<std::int32_t>(y));
        const Int24 packed {{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
                             static_cast<std::uint8_t>(v >> 16)}};
        differs |= std::bit_cast<std::uint32_t>(toFloat(packed)) ^ std::bit_cast<std::uint32_t>(in[i]);
        out[i] = packed;
    }
    return differs == 0;
}

void retain(const SampleBuffer* b) noexcept
{
    if (b != nullptr)
        b->refs.fetch_add(1, std::memory_order_relaxed);
}

void release(const SampleBuffer* b) noexcept
{
    if (b == nullptr)
        return;
    const std::uint32_t before = b->refs.fetch_sub(1, std::memory_order_acq_rel);
    assert(before > 0 && "release without a matching retain");
    if (before == 1)
        zeroReleases.fetch_add(1, std::memory_order_release); // the owner's collector frees it (never this thread)
}

std::uint64_t zeroReleaseCount() noexcept
{
    return zeroReleases.load(std::memory_order_acquire);
}

std::size_t sampleBufferBytesFor(std::int64_t frames, int channels, SampleFormat format) noexcept
{
    if (frames < 0 || channels < 1 || channels > 2)
        return 0;
    constexpr auto maxFrames = static_cast<std::int64_t>(std::numeric_limits<std::size_t>::max() / 16);
    if (frames > maxFrames)
        return 0;
    return kHeader + strideFor(frames, format) * static_cast<std::size_t>(channels);
}

SampleBuffer* allocateSampleBuffer(std::int64_t frames, int channels, double sampleRate, SampleFormat format) noexcept
{
    const std::size_t bytes = sampleBufferBytesFor(frames, channels, format);
    if (bytes == 0)
        return nullptr;
    void* memory = ::operator new(bytes, std::align_val_t{kAlign}, std::nothrow); // rt-ok: worker thread
    if (memory == nullptr)
        return nullptr;
    auto* block = new (memory) Block{}; // rt-ok: placement new into the block just allocated
    block->bytes = bytes;
    block->stride = strideFor(frames, format);
    auto* data = static_cast<unsigned char*>(memory) + kHeader; // 16-aligned
    std::memset(data, 0, block->stride * static_cast<std::size_t>(channels));
    SampleBuffer& b = block->buffer;
    b.frames = frames;
    b.channels = static_cast<std::uint8_t>(channels);
    b.format = format;
    b.sampleRate = sampleRate;
    b.data[0] = data + kAlign;
    b.data[1] = channels == 2 ? data + block->stride + kAlign : b.data[0];
    b.contentId = 0;
    b.refs.store(0, std::memory_order_relaxed);
    return &b;
}

float* writableChannel(SampleBuffer* b, int c) noexcept
{
    return b != nullptr && c >= 0 && c < b->channels && b->format == SampleFormat::Float32
               ? static_cast<float*>(const_cast<void*>(b->data[c]))
               : nullptr;
}

std::int16_t* writableInt16(SampleBuffer* b, int c) noexcept
{
    return b != nullptr && c >= 0 && c < b->channels && b->format == SampleFormat::Int16
               ? static_cast<std::int16_t*>(const_cast<void*>(b->data[c]))
               : nullptr;
}

Int24* writableInt24(SampleBuffer* b, int c) noexcept
{
    return b != nullptr && c >= 0 && c < b->channels && b->format == SampleFormat::Int24
               ? static_cast<Int24*>(const_cast<void*>(b->data[c]))
               : nullptr;
}

void freeSampleBuffer(const SampleBuffer* b) noexcept
{
    if (b == nullptr)
        return;
    assert(b->refs.load(std::memory_order_acquire) == 0 && "freeing a buffer that is still referenced");
    Block* block = blockOf(b);
    block->~Block();
    ::operator delete(static_cast<void*>(block), std::align_val_t{kAlign}); // rt-ok: owner's collector thread
}

std::size_t sampleBufferBytes(const SampleBuffer* b) noexcept
{
    return b != nullptr ? blockOf(b)->bytes : 0;
}
} // namespace dsp
