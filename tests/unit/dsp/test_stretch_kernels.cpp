// Stretch kernels (dsp/stretch/StretchKernels.h, StretchFft.h): the scalar references against plain maths, the FFT
// against a direct DFT, and the vector kernels (base::simd: SSE2 here, NEON under scripts/armel-check.sh) against the
// scalar references bit for bit on random data for every length 0…67, aligned and unaligned.
#include "base/os/Fpu.h"
#include "dsp/stretch/StretchFft.h"
#include "dsp/stretch/StretchKernels.h"
#include "dsp/stretch/WsolaStretcher.h"
#include "unit/dsp/StretchHarness.h"

#include <catch_amalgamated.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace
{
namespace k = dsp::stretch::kernels;

std::vector<float> noise(int n, unsigned seed, float scale = 1.0f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-scale, scale);
    std::vector<float> v(static_cast<std::size_t>(n) + 1);
    for (auto& x : v)
        x = d(rng);
    return v;
}
bool close(double a, double b, double tol) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); }
} // namespace

TEST_CASE("stretch kernels: scalar references", "[stretch][kernels]")
{
    const auto a = noise(67, 1), b = noise(67, 2), w = noise(67, 3);
    for (int n : {0, 1, 3, 4, 5, 64, 67})
    {
        INFO("n = " << n);
        double ref = 0.0;
        for (int i = 0; i < n; ++i)
            ref += static_cast<double>(a[i]) * static_cast<double>(b[i]);
        CHECK(close(static_cast<double>(k::scalar::dot(a.data(), b.data(), n)), ref, 1e-5));
        std::vector<float> d(68, 0.25f);
        k::scalar::mulWindow(d.data(), a.data(), w.data(), n);
        for (int i = 0; i < n; ++i)
            CHECK(d[i] == a[i] * w[i]);
        k::scalar::addWindowed(d.data(), b.data(), w.data(), n);
        for (int i = 0; i < n; ++i)
            CHECK(d[i] == a[i] * w[i] + b[i] * w[i]);
    }
    // atan2 against the library, every quadrant, the axes and (0, 0).
    std::vector<float> ys, xs;
    for (int i = 0; i < 400; ++i)
    {
        const double ang = -k::kPiD + 2.0 * k::kPiD * i / 399.0;
        const double r = 1.0e-3 + i * 0.01;
        ys.push_back(static_cast<float>(r * std::sin(ang)));
        xs.push_back(static_cast<float>(r * std::cos(ang)));
    }
    for (float v : {0.0f, 1.0f, -1.0f})
        for (float u : {0.0f, 2.0f, -2.0f})
        {
            ys.push_back(v);
            xs.push_back(u);
        }
    std::vector<float> out(ys.size());
    k::scalar::atan2(out.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    for (std::size_t i = 0; i < ys.size(); ++i)
    {
        INFO("y " << ys[i] << " x " << xs[i]);
        const double ref = (ys[i] == 0.0f && xs[i] == 0.0f) ? 0.0 : std::atan2(static_cast<double>(ys[i]), static_cast<double>(xs[i]));
        double d = std::fabs(static_cast<double>(out[i]) - ref);
        d = std::min(d, std::fabs(d - 2.0 * k::kPiD)); // ±π is the same angle
        CHECK(d < 1.0e-6);
    }
    // sinCos and princarg.
    for (int i = -1000; i <= 1000; ++i)
    {
        const float th = static_cast<float>(i) * (k::kPi / 1000.0f);
        float s = 0, c = 0;
        k::sinCos(th, s, c);
        CHECK(std::fabs(static_cast<double>(s) - std::sin(static_cast<double>(th))) < 4e-7);
        CHECK(std::fabs(static_cast<double>(c) - std::cos(static_cast<double>(th))) < 4e-7);
        const float wrapped = k::princarg(th + 6.0f * k::kTwoPi);
        const float diff = std::fabs(wrapped - th);
        CHECK((diff < 1e-4f || std::fabs(diff - k::kTwoPi) < 1e-4f)); // ±π are the same angle
        CHECK(std::fabs(k::princarg(th * 37.0f)) <= k::kPi + 1e-5f);
    }
}

TEST_CASE("stretch kernels: the FFT matches a direct DFT and inverts", "[stretch][kernels]")
{
    for (int n : {4, 8, 64, 1024})
    {
        INFO("N = " << n);
        dsp::stretch::StretchFft fft;
        fft.prepare(n);
        REQUIRE(fft.size() == n);
        const auto xr = noise(n, 7u + static_cast<unsigned>(n)), xi = noise(n, 9u + static_cast<unsigned>(n));
        std::vector<float> re(xr.begin(), xr.begin() + n), im(xi.begin(), xi.begin() + n);
        fft.forward(re.data(), im.data());
        double worst = 0.0;
        for (int kk = 0; kk < n; ++kk)
        {
            double sr = 0.0, si = 0.0;
            for (int t = 0; t < n; ++t)
            {
                const double a = -2.0 * k::kPiD * kk * t / n;
                sr += static_cast<double>(xr[static_cast<std::size_t>(t)]) * std::cos(a) - static_cast<double>(xi[static_cast<std::size_t>(t)]) * std::sin(a);
                si += static_cast<double>(xr[static_cast<std::size_t>(t)]) * std::sin(a) + static_cast<double>(xi[static_cast<std::size_t>(t)]) * std::cos(a);
            }
            worst = std::max({worst, std::fabs(sr - static_cast<double>(re[static_cast<std::size_t>(kk)])),
                              std::fabs(si - static_cast<double>(im[static_cast<std::size_t>(kk)]))});
        }
        CHECK(worst < 1e-4 * n);
        fft.inverse(re.data(), im.data());
        for (int t = 0; t < n; ++t)
        {
            CHECK(std::fabs(re[static_cast<std::size_t>(t)] / static_cast<float>(n) - xr[static_cast<std::size_t>(t)]) < 1e-5f);
            CHECK(std::fabs(im[static_cast<std::size_t>(t)] / static_cast<float>(n) - xi[static_cast<std::size_t>(t)]) < 1e-5f);
        }
    }
}

TEST_CASE("stretch kernels: the vector kernels match the scalar references bit for bit", "[stretch][kernels][simd]")
{
    // The engine's FPU mode: ARMv7 NEON always flushes denormals, so the scalar VFP must too for equal bits.
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    const auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
        REQUIRE(a.size() == b.size());
        for (std::size_t i = 0; i < a.size(); ++i)
            if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
                return false;
        return true;
    };
    for (int n = 0; n <= 67; ++n)
        for (int offset = 0; offset <= 1; ++offset)
        {
            INFO("n = " << n << ", offset = " << offset);
            const auto x = noise(n, 11u + static_cast<unsigned>(n)), y = noise(n, 13u + static_cast<unsigned>(n));
            const auto w = noise(n, 17u + static_cast<unsigned>(n)), z = noise(n, 19u + static_cast<unsigned>(n));
            const float* a = x.data() + offset;
            const float* b = y.data() + offset;
            CHECK(std::bit_cast<std::uint32_t>(s::dot(a, b, n)) == std::bit_cast<std::uint32_t>(v::dot(a, b, n)));
            std::vector<float> d1(x.size(), 0.5f), d2(x.size(), 0.5f);
            s::mulWindow(d1.data() + offset, a, w.data() + offset, n);
            v::mulWindow(d2.data() + offset, a, w.data() + offset, n);
            CHECK(d1 == d2);
            s::addWindowed(d1.data() + offset, b, w.data() + offset, n);
            v::addWindowed(d2.data() + offset, b, w.data() + offset, n);
            CHECK(d1 == d2);
            std::vector<float> m1(x.size()), m2(x.size());
            s::magSq(m1.data(), a, b, n);
            v::magSq(m2.data(), a, b, n);
            CHECK(same(m1, m2));
            s::atan2(m1.data(), a, b, n);
            v::atan2(m2.data(), a, b, n);
            CHECK(same(m1, m2));
            std::vector<float> r1(x.begin(), x.end()), i1(y.begin(), y.end()), r2 = r1, i2 = i1;
            s::rotate(r1.data() + offset, i1.data() + offset, w.data() + offset, z.data() + offset, n);
            v::rotate(r2.data() + offset, i2.data() + offset, w.data() + offset, z.data() + offset, n);
            CHECK(same(r1, r2));
            CHECK(same(i1, i2));
        }
    // One FFT stage: half = 4, 8, 32 over 64 points.
    for (int half : {4, 8, 32})
    {
        INFO("half = " << half);
        const auto xr = noise(64, 23), xi = noise(64, 29), wr = noise(half, 31), wi = noise(half, 37);
        std::vector<float> r1(xr.begin(), xr.begin() + 64), i1(xi.begin(), xi.begin() + 64), r2 = r1, i2 = i1;
        s::butterflies(r1.data(), i1.data(), wr.data(), wi.data(), half, 64);
        v::butterflies(r2.data(), i2.data(), wr.data(), wi.data(), half, 64);
        CHECK(same(r1, r2));
        CHECK(same(i1, i2));
    }
    // atan2 at the special values: zeros of both signs, the axes, equal magnitudes, tiny and large values.
    const float vals[] = {0.0f, -0.0f, 1.0f, -1.0f, 1e-30f, -1e-30f, 1e-20f, 3.0f, -3.0f, 1e20f, -1e20f, 0.5f};
    std::vector<float> ys, xs;
    for (const float yv : vals)
        for (const float xv : vals)
        {
            ys.push_back(yv);
            xs.push_back(xv);
        }
    std::vector<float> o1(ys.size()), o2(ys.size());
    s::atan2(o1.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    v::atan2(o2.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    CHECK(same(o1, o2));
}

TEST_CASE("stretch kernels: dotRun is dot at every offset of the run, bit for bit", "[stretch][kernels][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    const auto bits = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    int fours = 0, leftovers = 0, tails = 0;
    for (int n : {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 67})
        for (int stride : {1, 2, 3, 4})
            for (int count : {0, 1, 2, 3, 4, 5, 7, 8, 9, 13})
                for (int offset = 0; offset <= 1; ++offset)
                {
                    INFO("n = " << n << ", stride = " << stride << ", count = " << count << ", offset = " << offset);
                    const auto x = noise(n + stride * count + 2, 41u + static_cast<unsigned>(n * 7 + stride));
                    const auto y = noise(n + 2, 43u + static_cast<unsigned>(n + count));
                    const float* a = x.data() + offset;
                    const float* b = y.data() + offset;
                    std::vector<float> o1(static_cast<std::size_t>(count) + 1, 7.0f), o2 = o1;
                    s::dotRun(a, stride, b, n, o1.data(), count);
                    v::dotRun(a, stride, b, n, o2.data(), count);
                    for (int j = 0; j < count; ++j)
                    {
                        const std::uint32_t one = bits(s::dot(a + j * stride, b, n));
                        REQUIRE(bits(v::dot(a + j * stride, b, n)) == one);
                        REQUIRE(bits(o1[static_cast<std::size_t>(j)]) == one);
                        REQUIRE(bits(o2[static_cast<std::size_t>(j)]) == one);
                    }
                    CHECK(o1[static_cast<std::size_t>(count)] == 7.0f); // nothing written past the run
                    CHECK(o2[static_cast<std::size_t>(count)] == 7.0f);
                    fours += count / 4;
                    leftovers += count % 4;
                    tails += n % 4 != 0 && count > 0 ? 1 : 0;
                }
    CHECK(fours > 1000);     // groups of four sums side by side
    CHECK(leftovers > 1000); // the sums after the last whole group
    CHECK(tails > 500);      // lengths that are not whole vectors
}

TEST_CASE("stretch: the WSOLA search finds the same offset from runs of correlations as from one at a time",
          "[stretch][wsola][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace w = dsp::stretch::wsola;
    struct Geo
    {
        int overlap, delta, step;
    };
    // The stretcher's four (two tiers at W = 1024 and 2048), then shapes it does not use: a search that is not a
    // whole number of steps wide, an odd step (the run does not apply to the coarse pass), a small one.
    const Geo geos[] = {{512, 256, 4}, {512, 128, 8}, {1024, 512, 4}, {1024, 256, 8}, {64, 30, 4}, {64, 32, 5}, {48, 16, 2}};
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    int moved = 0, atEdge = 0, searches = 0;
    for (const Geo& g : geos)
    {
        const int span = 2 * g.delta + g.overlap;
        std::vector<float> region(static_cast<std::size_t>(span) + 1), tmpl(static_cast<std::size_t>(g.overlap));
        std::vector<float> rd1(static_cast<std::size_t>(span / 2)), td1(static_cast<std::size_t>(g.overlap / 2)), rd2 = rd1, td2 = td1;
        std::vector<double> ed1(static_cast<std::size_t>(span / 2) + 1), e1(static_cast<std::size_t>(span) + 1), ed2 = ed1, e2 = e1;
        std::vector<float> c1(static_cast<std::size_t>(w::corrSize(g.delta, g.step)) + 1, 9.0f), c2 = c1;
        const int trials = g.overlap >= 512 ? 10 : 60;
        for (int kind = 0; kind < 8; ++kind)
            for (int trial = 0; trial < trials; ++trial)
            {
                INFO("overlap " << g.overlap << ", delta " << g.delta << ", step " << g.step << ", kind " << kind << ", trial " << trial);
                const float period = 16.0f + 200.0f * (uni(rng) + 1.0f), phase = 3.0f * uni(rng);
                // Where the template lies in the region. Kind 5 puts it on a coarse candidate (the coarse pass looks
                // every `step` frames, and noise matches at one offset only).
                int shift = static_cast<int>(static_cast<float>(g.delta) * uni(rng));
                if (kind == 5)
                    shift = -g.delta + g.step * static_cast<int>(rng() % static_cast<unsigned>(2 * g.delta / g.step + 1));
                for (int i = 0; i <= span; ++i)
                {
                    const float t = static_cast<float>(i);
                    float v = 0.0f;
                    switch (kind)
                    {
                        case 0: v = uni(rng); break;                                                  // noise
                        case 1: v = std::sin(6.2831853f * t / period + phase) + 0.01f * uni(rng); break; // a tone
                        case 2: v = std::sin(6.2831853f * t / period) + 0.7f * std::sin(6.2831853f * t / (0.37f * period)); break;
                        case 3: v = uni(rng) * std::exp(-t / (0.3f * static_cast<float>(span))); break; // a decay
                        case 4: v = 1.0e-7f * uni(rng); break;                                        // near silence
                        case 5: v = uni(rng); break;                                                  // the template cut out of it
                        case 6: v = std::sin(6.2831853f * t / 32.0f); break; // an exact period: equal scores many times
                        default: v = (i / 24) % 2 == 0 ? 0.5f : -0.5f; break; // a square: ties and flat stretches
                    }
                    region[static_cast<std::size_t>(i)] = v;
                }
                for (int i = 0; i < g.overlap; ++i)
                    tmpl[static_cast<std::size_t>(i)] =
                        kind == 5 || kind == 1 || kind == 6 ? region[static_cast<std::size_t>(g.delta + shift + i)] : uni(rng);
                // Scratch memory as the last search left it, or dirtied: neither form may read what it did not write.
                if (trial % 3 == 0)
                {
                    std::fill(c1.begin(), c1.end(), 9.0f);
                    std::fill(c2.begin(), c2.end(), -9.0f);
                    std::fill(e1.begin(), e1.end(), 123.0);
                    std::fill(ed2.begin(), ed2.end(), -55.0);
                }
                const w::Scratch s1 {rd1.data(), td1.data(), ed1.data(), e1.data(), c1.data()};
                const w::Scratch s2 {rd2.data(), td2.data(), ed2.data(), e2.data(), c2.data()};
                const int run = w::bestOffset(tmpl.data(), region.data(), g.overlap, g.delta, g.step, s1);
                const int direct = w::bestOffsetDirect(tmpl.data(), region.data(), g.overlap, g.delta, g.step, s2);
                REQUIRE(run == direct);
                REQUIRE(run >= -g.delta);
                REQUIRE(run <= g.delta);
                if (kind == 5 && g.step % 2 == 0)
                    REQUIRE(run == shift); // the cut-out is found where it was taken
                moved += run != 0 ? 1 : 0;
                atEdge += run == -g.delta || run == g.delta ? 1 : 0;
                ++searches;
            }
    }
    CHECK(searches == 8 * (4 * 10 + 3 * 60));
    CHECK(moved > searches / 2); // most searches move the grain
    CHECK(atEdge > 0);           // some to the search's limit
}

TEST_CASE("stretch kernels: hermiteRun in four lanes is the frame-by-frame resampler, bit for bit",
          "[stretch][kernels][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    std::mt19937_64 rng(91);
    // Pitch steps: the stretcher's range and its ends, one just off 1, and steps far outside it.
    const double steps[] = {0.5, 0.7071067811865476, 0.999, 1.0, 1.0000001, 1.3348398541700344, 2.0, 0.013, 7.9};
    int groups = 0, tails = 0, wholeStarts = 0;
    for (int n : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 16, 17, 31, 32, 33, 63, 64, 65, 67})
        for (const double step : steps)
            for (int channels = 1; channels <= 2; ++channels)
                for (int offset = 0; offset <= 1; ++offset)
                {
                    INFO("n = " << n << ", step = " << step << ", channels = " << channels << ", offset = " << offset);
                    const auto st = static_cast<std::int64_t>(step * 4294967296.0);
                    std::int64_t pos = (static_cast<std::int64_t>(1 + rng() % 3) << 32) | static_cast<std::int64_t>(rng() & 0xffffffffu);
                    // Exercise both octave shortcuts at every run length, including
                    // scalar tails, and keep fractional starts for the general path.
                    if ((offset == 0 && (step == 0.5 || step == 2.0)) || rng() % 5 == 0)
                        pos &= ~std::int64_t {0xffffffff}; // on a frame: the fraction is 0
                    else if (rng() % 7 == 0)
                        pos |= 0xffffffff; // the largest fraction
                    wholeStarts += (pos & 0xffffffff) == 0 ? 1 : 0;
                    const int frames = static_cast<int>((pos + std::max(n - 1, 0) * st) >> 32) + 4;
                    const auto xl = noise(frames + 2, static_cast<unsigned>(rng())), xr = noise(frames + 2, static_cast<unsigned>(rng()));
                    const float* x[2] = {xl.data() + offset, xr.data() + offset};
                    std::vector<float> a1(static_cast<std::size_t>(n) + 1, 5.0f), b1 = a1, a2 = a1, b2 = a1;
                    float* d1[2] = {a1.data(), b1.data()};
                    float* d2[2] = {a2.data(), b2.data()};
                    s::hermiteRun(d1, x, channels, pos, st, n);
                    v::hermiteRun(d2, x, channels, pos, st, n);
                    for (int i = 0; i < n; ++i)
                    {
                        const auto u = static_cast<std::size_t>(i);
                        REQUIRE(std::bit_cast<std::uint32_t>(a1[u]) == std::bit_cast<std::uint32_t>(a2[u]));
                        REQUIRE(std::bit_cast<std::uint32_t>(b1[u]) == std::bit_cast<std::uint32_t>(b2[u]));
                        if (channels == 1)
                            REQUIRE(b2[u] == 5.0f); // the second channel is not touched
                    }
                    CHECK(a2[static_cast<std::size_t>(n)] == 5.0f); // nothing written past the run
                    CHECK(b2[static_cast<std::size_t>(n)] == 5.0f);
                    groups += n / 4;
                    tails += n % 4;
                }
    CHECK(groups > 2000);
    CHECK(tails > 500);
    CHECK(wholeStarts > 50);
}

TEST_CASE("stretch: the grouped resampler and search give the reference paths' output, bit for bit",
          "[stretch][wsola][simd]")
{
    using dsp::stretch::GrainStretcher;
    struct Config
    {
        const char* backend;
        double rate;
        int channels, tier;
    };
    // WSOLA in its four geometries (two tiers, W = 1024 and 2048), mono and stereo; the other grain backend once (it
    // shares the resampler).
    const Config configs[] = {{"wsola", 44100.0, 2, 0}, {"wsola", 44100.0, 2, 1}, {"wsola", 44100.0, 1, 0},
                              {"wsola", 96000.0, 2, 0}, {"wsola", 96000.0, 1, 1}, {"pvoc", 44100.0, 2, 0}};
    // Tones, a noise burst, a quiet stretch and an onset, different in the two channels.
    constexpr int kIn = 200000;
    std::vector<float> inL(kIn), inR(kIn);
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (int i = 0; i < kIn; ++i)
    {
        const auto t = static_cast<float>(i);
        const bool burst = (i / 9000) % 4 == 1, quiet = (i / 9000) % 4 == 3;
        const float tone = 0.4f * std::sin(0.031f * t) + 0.2f * std::sin(0.0731f * t + 1.0f);
        inL[static_cast<std::size_t>(i)] = quiet ? 0.0f : (burst ? 0.5f * uni(rng) : tone);
        // A silent inverted channel exercises the sign of zero in the fused overlap.
        inR[static_cast<std::size_t>(i)] = quiet ? -0.0f : (burst ? 0.5f * uni(rng) : 0.3f * std::sin(0.047f * t));
    }
    for (const Config& c : configs)
    {
        INFO(c.backend << " at " << c.rate << " Hz, " << c.channels << " channel(s), tier " << c.tier);
        const auto make = dsp::stretch::findBackend(c.backend);
        REQUIRE(make != nullptr);
        std::unique_ptr<dsp::stretch::TimeStretcher> grouped = make(), reference = make();
        auto* ref = dynamic_cast<GrainStretcher*>(reference.get());
        REQUIRE(ref != nullptr);
        ref->useReferencePaths(true);
        // Pitch 1 (the copy), time only, pitch only, both, the range's corners, then both sweeping every block; a
        // new note (reset) twice on the way.
        const auto schedule = [&](int b, dsp::stretch::TimeStretcher& s)
        {
            if (b == 0)
            {
                s.setQuality(c.tier);
                s.setRatios(1.0, 1.0);
                s.reset();
            }
            else if (b == 60)
                s.setRatios(1.25, 1.0);
            else if (b == 120)
                s.setRatios(1.0, 1.3348398541700344);
            else if (b == 180)
                s.setRatios(0.8, 0.7071067811865476);
            else if (b == 240)
                s.setRatios(0.25, 2.0);
            else if (b == 270)
                s.setRatios(4.0, 0.5);
            else if (b == 300 || b == 520)
                s.reset();
            else if (b > 330)
                s.setRatios(0.5 + 1.5 * (0.5 + 0.5 * std::sin(b * 0.05)), std::exp2((b % 97 - 48) / 48.0));
        };
        for (auto* s : {grouped.get(), reference.get()})
            s->prepare(c.rate, 64, c.channels);
        constexpr int kOut = 64 * 640;
        const auto a = stretchtest::run(*grouped, inL, inR, kOut, 64, schedule);
        const auto b = stretchtest::run(*reference, inL, inR, kOut, 64, schedule);
        CHECK_FALSE(a.allocated);
        REQUIRE(a.consumedAt == b.consumedAt);
        int differing = 0;
        double energy = 0.0;
        for (std::size_t i = 0; i < a.l.size(); ++i)
        {
            differing += std::bit_cast<std::uint32_t>(a.l[i]) != std::bit_cast<std::uint32_t>(b.l[i]) ? 1 : 0;
            if (c.channels == 2)
                differing += std::bit_cast<std::uint32_t>(a.r[i]) != std::bit_cast<std::uint32_t>(b.r[i]) ? 1 : 0;
            energy += static_cast<double>(a.l[i]) * static_cast<double>(a.l[i]);
        }
        CHECK(differing == 0);
        CHECK(energy > 100.0); // it sounded
    }
}

TEST_CASE("stretch kernels: the division-free reciprocal", "[stretch][kernels]")
{
    double worst = 0.0;
    for (float x = 1e-30f; x < 1e30f; x *= 1.0137f)
    {
        const double e = std::fabs(static_cast<double>(k::reciprocal(x)) * static_cast<double>(x) - 1.0);
        worst = e > worst ? e : worst;
    }
    INFO("worst relative error " << worst);
    CHECK(worst < 2.5e-7);
}
