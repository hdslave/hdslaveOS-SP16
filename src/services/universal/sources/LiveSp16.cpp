// UNIVERSAL PROJECT LOADING › LiveSP16 alone (github.com/labestiaroot/livesp16; revision in upstreams.tsv). What
// LiveSP16 writes that freesp16 does not:
//
//   SliceSettings 4   SLICE COLOUR: a palette index 0–15 per slice, −1 = automatic (here padOffset 4, the stock AREA
//                     in slices, an integer). The colours only colour the screens and LEDs; this app has none per slice.
//
// LiveSP16 writes no Pattern 6 (XFADER groups), no TRACK LENGTH and no effect past PLUGIN (14).
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <algorithm>

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;

constexpr int kTheirSliceColours = 4; // SliceSettings
} // namespace

void liveSp16Trace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int, const Value& track)
                   {
                       if (const auto* slices = raw::at(track, tag<&model::Track::slices>()))
                           if (const auto* colours = raw::at(*slices, kTheirSliceColours))
                               trace.liveSp16 |= colours->isArray(); // padOffset here (an integer)
                   });
}

void liveSp16Raw(int chunk, Value& v, Report& report)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int track, Value& t)
                   {
                       auto* slices = raw::at(t, tag<&model::Track::slices>());
                       const auto* colours = slices != nullptr ? raw::at(*slices, kTheirSliceColours) : nullptr;
                       if (colours == nullptr || ! colours->isArray())
                           return;
                       const bool set = std::any_of(colours->asArray().begin(), colours->asArray().end(),
                                                    [](const Value& c) { return c.isInt() && c.asInt() >= 0; });
                       raw::erase(*slices, kTheirSliceColours);
                       if (set)
                           report.add(Severity::Lost, trackWhere(chunk, track),
                                      "SLICE COLOUR: this app has no colour per slice (the sound is the same)");
                   });
}

void liveSp16Scene(model::Scene&, int, Report&)
{
    // No law of LiveSP16's own differs from freesp16's (Freesp16Family.cpp has the shared ones).
}
} // namespace services::universal::sources
