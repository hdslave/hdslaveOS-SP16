// UNIVERSAL PROJECT LOADING: OpenAdapter, openBundle's ChunkAdapter (Universal.h). Which app wrote each chunk without
// this app's writer mark:
//
//   1. the folder the bundle was in (the caller's hint), for every such chunk;
//   2. else, when another chunk has the mark: this app saved the bundle, and every such chunk was rewritten since by an
//      app that drops the mark — freesp16 or LiveSP16, by its shapes when it shows any;
//   3. else (a bundle with no mark at all: another app's, or this app's from before the mark) each chunk's content
//      (Detect.cpp): a shape only freesp16 / LiveSP16 write says they wrote it last; else a member only this app
//      writes says this app did; a chunk that shows neither follows the others when they agree and is read as this
//      app's when they do not, or when none shows anything (as every bundle was read before this facility).
#include "services/universal/Sources.h"

#include <algorithm>
#include <array>

namespace services::universal
{
namespace
{
constexpr std::size_t kChunks = 1 + base::kScenes;
constexpr std::size_t slotOf(int chunk) noexcept { return static_cast<std::size_t>(chunk + 1); }

App familyApp(const Trace& t) noexcept
{
    if (t.freesp16 && ! t.liveSp16)
        return App::Freesp16;
    if (t.liveSp16 && ! t.freesp16)
        return App::LiveSp16;
    return App::Freesp16Family;
}
bool isFamily(App a) noexcept { return a == App::Freesp16 || a == App::LiveSp16 || a == App::Freesp16Family; }
} // namespace

struct OpenAdapter::State
{
    std::optional<App> hint;
    struct Chunk
    {
        bool marked = false, foreign = false;
        Trace trace;
        App source = App::HdslaveOs;
        Report report; // this chunk's notes (chunks convert on several threads; merged in chunk order)
    };
    std::array<Chunk, kChunks> chunks {};
};

OpenAdapter::OpenAdapter(std::optional<App> hint) : state_(std::make_unique<State>()) { state_->hint = hint; }
OpenAdapter::~OpenAdapter() = default;

void OpenAdapter::marked(int chunk)
{
    if (slotOf(chunk) < kChunks)
        state_->chunks[slotOf(chunk)].marked = true;
}

void OpenAdapter::observe(int chunk, const store::cbor::Value& value)
{
    if (slotOf(chunk) >= kChunks)
        return;
    auto& c = state_->chunks[slotOf(chunk)];
    c.foreign = true;
    c.trace = traceOf(chunk, value);
}

void OpenAdapter::decide()
{
    auto& chunks = state_->chunks;
    Trace all; // what the foreign chunks show together
    for (const auto& c : chunks)
        if (c.foreign)
        {
            all.freesp16 |= c.trace.freesp16;
            all.liveSp16 |= c.trace.liveSp16;
        }
    const App family = familyApp(all);

    if (state_->hint)
    {
        for (auto& c : chunks)
            if (c.foreign)
                c.source = *state_->hint;
        report_.basis = "the folder it was in";
    }
    else if (std::any_of(chunks.begin(), chunks.end(), [](const auto& c) { return c.marked; }))
    {
        for (auto& c : chunks)
            if (c.foreign)
                c.source = family;
        report_.basis = "parts this app did not save last";
    }
    else
    {
        enum class Seen : std::uint8_t { Nothing, Family, Us };
        std::array<Seen, kChunks> seen {};
        bool anyUs = false, anyFamily = false;
        for (std::size_t i = 0; i < kChunks; ++i)
        {
            const auto& t = chunks[i].trace;
            seen[i] = t.strong() ? Seen::Family : (t.hdslaveOs ? Seen::Us : Seen::Nothing);
            anyUs |= seen[i] == Seen::Us;
            anyFamily |= seen[i] == Seen::Family;
        }
        for (std::size_t i = 0; i < kChunks; ++i) // their member this app keeps unread: theirs unless this app shows
            if (seen[i] == Seen::Nothing && chunks[i].trace.familyCarried && ! anyUs)
            {
                seen[i] = Seen::Family;
                anyFamily = true;
            }
        for (std::size_t i = 0; i < kChunks; ++i)
        {
            auto& c = chunks[i];
            if (! c.foreign)
                continue;
            const bool theirs = seen[i] == Seen::Family || (seen[i] == Seen::Nothing && anyFamily && ! anyUs);
            c.source = theirs ? family : App::HdslaveOs;
        }
        report_.basis = "its content";
        if (anyFamily && anyUs)
            report_.add(Severity::Info, "",
                        "this app and " + std::string(displayName(family)) +
                            " both saved parts of it: only the parts that show the other app were converted");
    }

    for (const auto& c : chunks)
        if (c.foreign && c.source != App::HdslaveOs)
        {
            report_.source = c.source;
            break;
        }
}

void OpenAdapter::convert(int chunk, store::cbor::Value& value)
{
    if (slotOf(chunk) >= kChunks)
        return;
    auto& c = state_->chunks[slotOf(chunk)];
    convertRaw(c.source, chunk, value, c.report);
}

void OpenAdapter::finish(model::Project& project)
{
    auto& chunks = state_->chunks;
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& c = chunks[slotOf(s)];
        if (! c.foreign || c.source == App::HdslaveOs)
            continue;
        convertScene(c.source, project.scenes[static_cast<std::size_t>(s)], s, c.report);
        if (c.trace.hdslaveOs && isFamily(c.source))
            c.report.add(Severity::Info, sceneWhere(s),
                         "kept settings this app had saved before " + std::string(displayName(c.source)) +
                             " (it kept them unread)");
    }
    for (auto& c : chunks)
        if (c.foreign && c.source != App::HdslaveOs)
        {
            ++report_.convertedChunks;
            report_.merge(c.report);
        }
}

App OpenAdapter::chunkSource(int chunk) const noexcept
{
    return slotOf(chunk) < kChunks ? state_->chunks[slotOf(chunk)].source : App::HdslaveOs;
}
} // namespace services::universal
