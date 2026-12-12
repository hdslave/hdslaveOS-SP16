// Benchmark harness (ported from v1 tests/bench/harness, without Catch2). One benchmark:
//
//   #include "bench/harness/Bench.h"
//   BENCH(voice_render, 6000)                       // name (an identifier), budget in A9 cycles per iteration
//   {
//       Voice v;  v.prepare(...);                   // set-up: not timed
//       state.run([&] { v.render(out, 64); bench::doNotOptimize(out); });   // timed: one iteration = one block
//   }
//
// Cycles are normalised to the Cortex-A9's 1 GHz: one cycle = one nanosecond of the monotonic clock. State::run
// calibrates a batch of iterations lasting ≥ the target (so clock resolution and syscall cost vanish), then times up to
// 101 batches (2 s at most) and keeps the per-iteration time of each: measured = median, also p95 and min. Every bench
// prints one line
//   BENCH <name> budget=<cycles> measured=<cycles> (<n>% of budget) p95=<cycles> min=<cycles> batch=<n> samples=<n> OK|OVER
// and writes <folder>/<name>.json.
//
// Where the numbers mean something: on the unit (HIL). On a host they rank and guard regressions; under qemu-arm they
// are relative only (user-mode emulation on a faster host). So the executables never fail on a budget unless run with
// mode 2 (enforce), which is what the unit's bench job uses:
//   <bench> [mode] [folder] [filter]   mode 0 = smoke (short), 1 = full (default), 2 = full + exit 1 when OVER;
//                                      filter = a bench name or a prefix ending in '*'
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace bench
{
std::uint64_t nowNs() noexcept; // monotonic, = A9 cycles at 1 GHz

template <typename T> inline void doNotOptimize(const T& value) noexcept
{
    asm volatile("" : : "r,m"(value) : "memory");
}
inline void clobberMemory() noexcept { asm volatile("" : : : "memory"); }

struct Result
{
    const char* name = "";
    double budgetCycles = 0;
    double medianCycles = 0, p95Cycles = 0, minCycles = 0; // per iteration
    std::uint64_t batch = 0;
    int samples = 0;
    bool ran = false;
    bool over() const noexcept { return medianCycles > budgetCycles; }
};

class State
{
public:
    static constexpr int kMaxSamples = 101;

    State(double targetBatchNs = 100000.0, int samples = kMaxSamples, double maxSeconds = 2.0) noexcept
        : targetBatchNs_(targetBatchNs), wanted_(std::clamp(samples, 1, kMaxSamples)), maxNs_(maxSeconds * 1.0e9)
    {
    }

    // Keep individual callback spikes visible in p95 without changing smoke mode's sample count.
    void disableBatching() noexcept { targetBatchNs_ = 0.0; }

    template <typename Body> void run(Body&& body)
    {
        const std::uint64_t warm = nowNs();
        for (int i = 0; i < 1000 && (i < 16 || static_cast<double>(nowNs() - warm) < 2.0 * targetBatchNs_); ++i)
            body();
        std::uint64_t batch = 1;
        for (;;)
        {
            std::uint64_t dt = ~std::uint64_t {0};
            for (int pass = 0; pass < 2; ++pass)
            {
                const std::uint64_t t0 = nowNs();
                for (std::uint64_t i = 0; i < batch; ++i)
                    body();
                dt = std::min(dt, nowNs() - t0);
            }
            if (static_cast<double>(dt) >= targetBatchNs_ || batch >= (std::uint64_t {1} << 26))
                break;
            batch *= 2;
        }
        const std::uint64_t start = nowNs();
        count_ = 0;
        for (int s = 0; s < wanted_; ++s)
        {
            const std::uint64_t t0 = nowNs();
            for (std::uint64_t i = 0; i < batch; ++i)
                body();
            const std::uint64_t t1 = nowNs();
            samples_[static_cast<std::size_t>(count_++)] = static_cast<double>(t1 - t0) / static_cast<double>(batch);
            if (count_ >= 5 && static_cast<double>(t1 - start) > maxNs_)
                break;
        }
        batch_ = batch;
    }

    Result result(const char* name, double budgetCycles) noexcept;

private:
    double targetBatchNs_;
    int wanted_;
    double maxNs_;
    std::array<double, kMaxSamples> samples_ {};
    int count_ = 0;
    std::uint64_t batch_ = 0;
};

using BenchFn = void (*)(State&);
struct Entry
{
    const char* name;
    double budgetCycles;
    BenchFn fn;
};
struct Registrar
{
    Registrar(const char* name, double budgetCycles, BenchFn fn) noexcept;
};

// The State a bench body should use (the mode's batch target and sample count).
State makeState() noexcept;
// Benches that time several things in one body: report one more line + JSON (budget gate as for a BENCH).
void record(const Result& r);
} // namespace bench

#define BENCH(name, budgetCycles)                                                                                      \
    static void benchBody_##name(::bench::State& state);                                                               \
    static const ::bench::Registrar benchRegistrar_##name {#name, static_cast<double>(budgetCycles), &benchBody_##name}; \
    static void benchBody_##name([[maybe_unused]] ::bench::State& state)
