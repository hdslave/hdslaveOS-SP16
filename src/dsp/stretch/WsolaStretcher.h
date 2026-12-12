// "wsola": the own time-domain backend (a cheap time-domain fallback). WSOLA on top
// of GrainStretcher: Hann grains of W = 1024 frames (2048 above 64 kHz) at hop W/2; each grain's analysis start moves
// by δ ∈ [−Δ, Δ] to where its first half best matches the natural continuation of the previous grain (normalised
// cross-correlation of the mid signal L + R; the same δ for both channels, so the stereo image is kept). The search is
// coarse on a 2× decimated mid signal (step 4 frames), then refined at full resolution around the best candidate.
// Low, smooth tones use a second search over up to six hops with a full-rate waveform check. When the mid
// cancels, use one channel for the search. At sharp attacks, keep the overlapping grains on the
// same attack position instead of searching for separate offsets. This can shift a grain beyond the search radius.
//   tier 0   Δ = W/4 (≈ 5.8 ms at 44.1 kHz: periods down to ≈ 86 Hz align), coarse step 4
//   tier 1   Δ = W/8, coarse step 8 ("cheaper")
// Cost per grain: about (2Δ/step)·W/4 + (2·step)·W/2 multiply-adds in kernels::dotRun (base::simd, four candidates'
// sums side by side), one grain per W/2 output frames; transients stay sharp (no spectral smearing), sustained
// harmonic sounds can show a faint grain rate.
#pragma once

#include "dsp/stretch/GrainStretcher.h"

#include <memory>

namespace dsp::stretch
{
// One grain's search (WsolaStretcher::synthesise), apart so that its two forms can be compared. δ ∈ [−delta, delta]
// is where `region` (2·delta + overlap frames of the mid signal; δ = 0 starts at region[delta]) best continues
// `tmpl` (overlap frames): coarse on the 2× decimated signals every `step` frames, then every frame around the
// coarse winner. bestOffset() takes the candidates' correlations from kernels::dotRun; bestOffsetDirect() takes one
// kernels::dot at a time, as the search was first written. The sums, scores and comparisons are the same, so the
// two return the same offset for every input (tests/unit/dsp/test_stretch_kernels.cpp).
namespace wsola
{
struct Scratch
{
    float* regionD;  // delta + overlap / 2 frames
    float* tmplD;    // overlap / 2
    double* energyD; // delta + overlap / 2 + 1
    double* energy;  // 2·delta + overlap + 1
    float* corr;     // corrSize(delta, step)
};
constexpr int corrSize(int delta, int step) noexcept
{
    const int coarse = 2 * delta / step + 1, fine = 2 * step - 1;
    return coarse > fine ? coarse : fine;
}
int bestOffset(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& s) noexcept;
int bestOffsetDirect(const float* tmpl, const float* region, int overlap, int delta, int step,
                     const Scratch& s) noexcept;
} // namespace wsola

class WsolaStretcher final : public GrainStretcher
{
public:
    static std::unique_ptr<TimeStretcher> make();

protected:
    Geometry geometryFor(int tier, double sampleRate) const noexcept override;
    int inputPadding() const noexcept override;
    void allocateCore(int channels) override;
    void resetCore() noexcept override;
    void synthesise(std::int64_t anaStart, int anaHop) noexcept override;

private:
    static constexpr int kAttackTile = 128;
    static constexpr int stepFor(int tier) noexcept { return tier <= 0 ? 4 : 8; }
    static int searchRadius(int hop, int tier) noexcept { return tier <= 0 ? hop / 2 : hop / 4; }
    int coarseStep() const noexcept { return stepFor(quality()); }
    void scanAttacks(std::int64_t center, int hop, int radius) noexcept;
    bool matchBass(std::int64_t nominal, bool single, float energy, std::int64_t& actual, int& stepSize) noexcept;
    const float* readMid(std::int64_t start, int n, float* mid) noexcept;

    std::vector<float> win_, frame_, tmp_;
    std::vector<float> region_, tmpl_, regionD_, tmplD_, corr_;
    std::vector<double> energy_, energyD_;
    std::int64_t prevActual_ = 0;
    std::int64_t scanned_ = 0, attack_ = -1, outputAttack_ = 0;
    std::int64_t previousAttack_ = -1, previousOutput_ = 0;
    float prevEdge_ = 0, olderEdge_ = 0, attackPeak_ = 0;
};
} // namespace dsp::stretch
