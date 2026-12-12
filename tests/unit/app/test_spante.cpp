#include "app/Spante.h"
#include "app/SpanteDiscovery.h"
#include "base/os/Time.h"
#include "app/SpanteRoute.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>

using namespace app::spante;

static bool pop(engine::TrackTap& tap, engine::TrackTap::Block& block)
{
    return tap.consume([&](const auto& src) { block = src; });
}

TEST_CASE("Spante filters destinations and encodes both L24 streams", "[spante]")
{
    CHECK(destination("239.16.0.16")->octets[3] == 16);
    CHECK(destination("127.0.0.1") == base::os::Ipv4::loopback());
    for (auto s : {"", "off", "0.0.0.0", "224.0.0.1", "255.255.255.255", "2.3.4", "2.3.4.256", "2.3.4.5."})
        CHECK_FALSE(destination(s));
    Audio audio{};
    audio[0][0] = -1;
    audio[7][0] = 1.1f;
    audio[8][0] = 0.5f;
    audio[15][47] = -0.25f;
    audio[1][0] = std::numeric_limits<float>::quiet_NaN();
    const auto lo = encode(audio, 0, 65535, 0x11223344, 0x11223345, true);
    const auto hi = encode(audio, 1, 0, 0x11223344, 0x91223345, false);
    const unsigned expected[] = {128, 224, 255, 255, 17, 34, 51, 68, 17, 34, 51, 69, 128, 0, 0, 0, 0, 0};
    for (std::size_t i = 0; i < std::size(expected); ++i)
        CHECK(std::to_integer<unsigned>(lo[i]) == expected[i]);
    CHECK(lo.size() == 1164);
    CHECK(lo[33] == std::byte{127});
    CHECK(lo[35] == std::byte{255});
    CHECK(hi[1] == std::byte{96});
    CHECK(hi[12] == std::byte{64});
    CHECK(hi[1161] == std::byte{224});
}

TEST_CASE("Spante track tap respects the strip mask and mute ramp without blocking", "[spante]")
{
    engine::TrackTap tap;
    std::array<engine::StereoBlock, base::kTracks> tracks{};
    tracks[0].l[4] = 1;
    tracks[9].r[4] = -1;
    float gain[base::kBlockFrames]{};
    gain[4] = 0.5f;
    for (std::size_t i = 0; i < engine::TrackTap::kCapacity + 2; ++i)
        tap.capture(tracks, 1u << 9, gain);
    CHECK(tap.dropped() == 2);
    engine::TrackTap::Block b;
    REQUIRE(pop(tap, b));
    CHECK(b.samples[0][4] == 0.0f);
    CHECK(b.samples[9][4] == -0.25f);
    while (pop(tap, b))
    {
    }
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->setTrackTap(&tap);
    e->process({.frames = 2 * base::kBlockFrames});
    REQUIRE(pop(tap, b));
    CHECK(b.index == engine::TrackTap::kCapacity + 2);
    REQUIRE(pop(tap, b));
    CHECK(b.index == engine::TrackTap::kCapacity + 3);
    for (const auto& channel : b.samples)
        CHECK(channel == std::array<float, base::kBlockFrames>{});
}

TEST_CASE("Spante converts 44.1 kHz blocks to paired millisecond packets and re-primes on gaps", "[spante]")
{
    auto converter = std::make_unique<Converter>(64);
    Audio out;
    engine::TrackTap::Block b{};
    for (std::size_t c = 0; c < b.samples.size(); ++c)
        b.samples[c].fill(static_cast<float>(c + 1) / 32);
    int played = 0;
    for (int tick = 0; tick < 1000; ++tick)
    {
        while ((b.index + 1) * base::kBlockFrames <= static_cast<unsigned>((tick + 1) * 441 / 10))
        {
            converter->append(b);
            ++b.index;
        }
        if (converter->render(out))
            ++played;
    }
    CHECK(played >= 995);
    CHECK(converter->resets() == 0);
    for (std::size_t c = 0; c < out.size(); ++c)
        CHECK(std::abs(out[c][47] - b.samples[c][0]) < 0.0001f);
    // Delayed producer, no data loss. Retrying an empty render must preserve history.
    while (converter->render(out))
    {
    }
    CHECK_FALSE(converter->render(out));
    CHECK(converter->resets() == 0);
    converter->append(b);
    REQUIRE(converter->render(out));
    b.index += 2;
    converter->append(b);
    CHECK_FALSE(converter->render(out));
    CHECK(converter->resets() == 1);
}

static void enableAllInputs(engine::Engine& e)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        e.router().setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
        e.router().setTrackParam(0, t, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    }
}

TEST_CASE("Spante carries all sixteen live strips and follows the global mute", "[spante]")
{
    engine::TrackTap tap;
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->setTrackTap(&tap);
    enableAllInputs(*e);
    std::array<float, base::kBlockFrames> left{}, right{};
    left.fill(0.03f);
    right.fill(0.01f);
    const float* inputs[] = {left.data(), right.data()};
    engine::TrackTap::Block block;
    const auto process = [&]
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->process({.in = inputs, .numIn = 2, .frames = base::kBlockFrames});
        }
        REQUIRE(pop(tap, block));
    };
    for (int i = 0; i < 70; ++i)
        process();
    for (const auto& channel : block.samples)
        CHECK(std::fabs(channel.back() - 0.02f) < 0.00001f);
    e->outputs().router().setMuteAll(true);
    process();
    CHECK(block.samples[0].back() < block.samples[0].front());
    process();
    for (const auto& channel : block.samples)
        CHECK(channel == std::array<float, base::kBlockFrames>{});
}

TEST_CASE("Spante leaves local output bit identical even when the network stops draining", "[spante]")
{
    using Block = std::array<float, base::kBlockFrames>;
    using Outputs = std::array<Block, engine::Engine::kOutputs>;
    auto tap = std::make_unique<engine::TrackTap>();
    auto local = std::make_unique<engine::Engine>();
    auto linked = std::make_unique<engine::Engine>();
    for (auto* e : {local.get(), linked.get()})
    {
        e->prepare({});
        enableAllInputs(*e);
    }
    linked->setTrackTap(tap.get());
    Block left{}, right{};
    const float* in[] = {left.data(), right.data()};
    const auto render = [&](engine::Engine& e, Outputs& audio)
    {
        std::array<float*, engine::Engine::kOutputs> out{};
        for (std::size_t c = 0; c < audio.size(); ++c)
            out[c] = audio[c].data();
        base::rt::ScopedRealtimeThread rt;
        e.process({.in = in, .numIn = 2, .out = out.data(), .numOut = engine::Engine::kOutputs,
                   .frames = base::kBlockFrames});
    };
    bool heardWhileFull = false;
    for (int n = 0; n < 160; ++n)
    {
        for (std::size_t i = 0; i < left.size(); ++i)
        {
            left[i] = static_cast<float>((n + static_cast<int>(i)) % 31 - 15) * 0.001f;
            right[i] = -0.5f * left[i];
        }
        if (n == 104 || n == 108)
            for (auto* e : {local.get(), linked.get()})
                e->outputs().router().setMuteAll(n == 104);
        if (n == 128)
            tap->deactivate();
        if (n == 144)
            tap->activate();
        Outputs reference{}, actual{};
        render(*local, reference);
        render(*linked, actual);
        REQUIRE(std::memcmp(reference.data(), actual.data(), sizeof(Outputs)) == 0);
        if (n < 64 || n >= 144)
            REQUIRE(tap->consume([](const auto&) {}));
        if (n < 128 && tap->dropped() != 0 && std::abs(actual[0].back()) > 0.0001f)
            heardWhileFull = true;
    }
    CHECK(heardWhileFull);
    CHECK(tap->dropped() == 64 - engine::TrackTap::kCapacity);
}

TEST_CASE("Spante trims stale slots and keeps every channel aligned across ring wraps", "[spante]")
{
    engine::TrackTap tap;
    std::array<engine::StereoBlock, base::kTracks> tracks{};
    const auto write = [&](unsigned index) {
        for (std::size_t c = 0; c < tracks.size(); ++c)
            for (int f = 0; f < base::kBlockFrames; ++f)
                tracks[c].l[f] = tracks[c].r[f] =
                    static_cast<float>(index * 1024 + c * base::kBlockFrames + f);
        tap.capture(tracks, 0xffff, nullptr);
    };
    auto converter = std::make_unique<Converter>(64);
    REQUIRE(converter->primeBlocks() == 2);
    const auto capacity = engine::TrackTap::kCapacity;
    for (unsigned i = 0; i < capacity + 3; ++i)
        write(i);
    REQUIRE(tap.dropped() == 3);
    REQUIRE(tap.trim(converter->primeBlocks()) == capacity - 2);
    REQUIRE(tap.trim(2) == 0);
    const auto read = [&](unsigned index) {
        bool intact = true;
        const auto received = tap.consume([&](const auto& block) {
            intact = block.index == index;
            for (std::size_t c = 0; c < tracks.size(); ++c)
                for (int f = 0; f < base::kBlockFrames; ++f)
                    if (block.samples[c][f] != static_cast<float>(index * 1024 + c * base::kBlockFrames + f))
                        intact = false;
        });
        REQUIRE(received);
        REQUIRE(intact);
    };
    read(capacity - 2);
    read(capacity - 1);
    for (unsigned i = capacity + 3; i < 4 * capacity; ++i)
    {
        write(i);
        read(i);
    }
    REQUIRE_FALSE(tap.consume([](const auto&) {}));
}

TEST_CASE("Spante bounds startup latency without trimming ongoing bursts", "[spante]")
{
    auto converter = std::make_unique<Converter>(64);
    engine::TrackTap::Block block{};
    Audio out;
    for (unsigned n = 0; n < 16; ++n)
    {
        block.index = n;
        for (auto& channel : block.samples)
            channel.fill(static_cast<float>(n) / 32.0f);
        converter->append(block);
    }
    REQUIRE(converter->render(out));
    REQUIRE(converter->trimmed() == 14);
    for (const auto& channel : out)
        CHECK(std::abs(channel[24] - 14.0f / 32.0f) < 0.00001f);
    for (unsigned n = 16; n < 20; ++n)
    {
        block.index = n;
        converter->append(block);
    }
    REQUIRE(converter->render(out));
    REQUIRE(converter->trimmed() == 14);
    REQUIRE(converter->resets() == 0);
}

TEST_CASE("Spante pairs Mac sends and preserves sample time across late production", "[spante]")
{
    constexpr auto ms = PacketClock::kPeriod;
    PacketClock direct(false);
    direct.anchor(100 * ms);
    CHECK(direct.deadline() == 101 * ms);
    CHECK(direct.firstSend() == direct.deadline());
    CHECK(direct.prepareAt() == direct.deadline() - 350'000);
    auto ts = direct.timestamp(true);
    CHECK(ts == 4800);
    direct.sent(ts);
    CHECK_FALSE(direct.empty(103 * ms, false));
    CHECK(direct.empty(106 * ms, false));
    CHECK(direct.deadline() == 107 * ms);
    CHECK(direct.timestamp(false) == ts + 48);
    direct.sent(0xffffffd0u);
    CHECK(direct.timestamp(false) == 0);

    PacketClock multicast(false, true);
    multicast.anchor(100 * ms);
    CHECK(multicast.firstSend() == multicast.deadline() - ms / 2);
    CHECK(multicast.prepareAt() == multicast.firstSend() - 150'000);
    PacketClock external(true);
    external.anchor(100 * ms);
    CHECK(external.firstSend() == external.deadline() - ms / 2);
    CHECK(external.prepareAt() == multicast.prepareAt());
    external.sent(external.timestamp(true));
    CHECK_FALSE(external.empty(106 * ms, false));
    CHECK(external.deadline() == 102 * ms);
    external.anchor(123 * ms);
    CHECK(external.timestamp(false) == 123 * 48);
}

TEST_CASE("Spante rebases cannot keep a stalled source alive indefinitely", "[spante]")
{
    constexpr auto ms = PacketClock::kPeriod;
    for (bool multicast : {false, true})
    {
        PacketClock clock(false, multicast);
        clock.anchor(100 * ms);
        const auto ts = clock.timestamp(true);
        clock.sent(ts);
        for (int tick = 105; tick <= 121; tick += 4)
        {
            REQUIRE(clock.empty(tick * ms, false));
            CHECK(clock.remaining(tick * ms, false) > -PacketClock::kStale);
            CHECK(clock.timestamp(false) == ts + kFrames);
        }
        CHECK(clock.deadline() == 122 * ms);
        CHECK(clock.remaining(122 * ms, false) == -PacketClock::kStale);
        clock.anchor(122 * ms);
        CHECK(clock.remaining(122 * ms, true) == ms);
        clock.sent(clock.timestamp(true));
        CHECK(clock.remaining(124 * ms, false) == 0);
    }
}

TEST_CASE("Spante packs every L24 lane exactly including halfway and invalid inputs", "[spante]")
{
    constexpr float scale = 8388608.0f;
    const float edges[] = {0, -0.0f, 1, -1, 1.25f, -1.25f, 0.5f / scale, -0.5f / scale,
                           1.5f / scale, -1.5f / scale, 2.5f / scale, -2.5f / scale,
                           1 - 0.5f / scale, -1 + 0.5f / scale, 2097154.75f / scale, -2097154.75f / scale,
                           std::numeric_limits<float>::quiet_NaN(),
                           std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()};
    std::uint32_t seed = 42;
    Audio audio;
    for (int pass = 0; pass < 64; ++pass)
    {
        for (auto& channel : audio)
            for (auto& x : channel)
            {
                seed = seed * 1664525u + 1013904223u;
                x = pass == 0 ? edges[seed % std::size(edges)]
                              : (static_cast<float>(seed >> 8) - scale) / (scale * 0.8f);
            }
        for (unsigned flow = 0; flow < kFlows; ++flow)
        {
            const auto packet = encode(audio, flow, 0, 0, 1, false);
            std::size_t pos = 12;
            bool equal = true;
            for (int i = 0; i < kFrames; ++i)
                for (int c = 0; c < kChannels; ++c)
                {
                    const float x = audio[flow * kChannels + c][i];
                    const auto y = std::isfinite(x) ? std::clamp(x * scale, -scale, scale - 1.0f) : 0.0f;
                    // GCC can narrow nearbyint(double(y)) to nearbyintf.
                    // On the unit ABI that rounds 2097154.75 to 2097154.
                    // Check nearest-even independently of the math library.
                    const auto magnitude = std::abs(y);
                    auto whole = static_cast<std::int32_t>(magnitude);
                    const float fraction = magnitude - static_cast<float>(whole);
                    if (fraction > 0.5f || (fraction == 0.5f && (whole & 1)))
                        ++whole;
                    const auto ref = static_cast<std::uint32_t>(y < 0 ? -whole : whole);
                    for (int shift : {16, 8, 0})
                        equal &= packet[pos++] == static_cast<std::byte>(ref >> shift);
                }
            REQUIRE(equal);
        }
    }
}

TEST_CASE("Spante can prepare a staggered pair early without changing the source rate", "[spante]")
{
    // An independent 44.1 kHz producer commits 64-frame blocks. Try to
    // convert just after the previous deadline, then retry at the usual
    // preparation point if the producer has not committed the block yet.
    auto converter = std::make_unique<Converter>(64);
    engine::TrackTap::Block b{};
    Audio out;
    for (std::size_t c = 0; c < b.samples.size(); ++c)
        b.samples[c].fill(static_cast<float>(c + 1) / 32.0f);
    const auto feed = [&](std::int64_t ns) {
        const auto available = (ns + 720'000) * 44100 / 1'000'000'000;
        while ((b.index + 1) * base::kBlockFrames <= available)
        {
            converter->append(b);
            ++b.index;
        }
    };
    int early = 0, pairs = 0, late = 0;
    for (int tick = 0; tick < 6000; ++tick)
    {
        const auto start = tick * PacketClock::kPeriod;
        feed(start);
        if (pairs != 0 && converter->render(out, 350'000))
            ++early;
        else
        {
            feed(start + 350'000);
            if (! converter->render(out))
            {
                feed(start + 500'000);
                if (! converter->render(out))
                {
                    feed(start + 1'000'000);
                    if (! converter->render(out))
                        continue;
                    if (pairs != 0)
                        ++late;
                }
            }
        }
        ++pairs;
    }
    CHECK(pairs >= 5996);
    CHECK(early > pairs / 2);
    CHECK(late == 0);
    CHECK(converter->resets() == 0);
    CHECK(converter->trimmed() == 0);
    for (std::size_t c = 0; c < out.size(); ++c)
        CHECK(std::abs(out[c].back() - b.samples[c][0]) < 0.0001f);
}

TEST_CASE("Spante prepares all 16 direct channels through jitter without an extra wake per flow", "[spante]")
{
    // A 64-frame producer and a 1 ms network clock start out of phase.
    // Delay each published block by up to 600 us, with independent clocks.
    for (const int ppm : {-150, 150})
    {
        auto converter = std::make_unique<Converter>(base::kBlockFrames);
        engine::TrackTap::Block block{};
        Audio out;
        for (std::size_t c = 0; c < block.samples.size(); ++c)
            block.samples[c].fill(static_cast<float>(c + 1) / 32.0f);
        const double nsPerBlock = 1e9 * base::kBlockFrames / (base::kEngineRate * (1.0 + ppm * 1e-6));
        std::uint32_t seed = 42;
        std::int64_t next = 370'000;
        const auto feed = [&](std::int64_t now) {
            while (next <= now)
            {
                converter->append(block);
                ++block.index;
                seed = seed * 1664525u + 1013904223u;
                next = 370'000 + static_cast<std::int64_t>(block.index * nsPerBlock) + seed % 600'001u;
            }
        };
        PacketClock clock(false);
        clock.anchor(0);
        int pairs = 0, early = 0;
        std::uint32_t expected = 0;
        for (int tick = 0; tick < 4000; ++tick)
        {
            const auto start = tick * PacketClock::kPeriod;
            feed(start);
            if (pairs && converter->render(out, static_cast<int>(clock.prepareAt() - start)))
                ++early;
            else
            {
                feed(clock.prepareAt());
                if (! converter->render(out))
                {
                    feed(clock.deadline());
                    if (! converter->render(out))
                    {
                        REQUIRE(pairs == 0);
                        clock.empty(clock.deadline(), true);
                        continue;
                    }
                }
            }
            const auto ts = clock.timestamp(pairs == 0);
            if (pairs && ts != expected)
                FAIL("Discontinuous direct RTP time");
            expected = ts + kFrames;
            clock.sent(ts);
            ++pairs;
        }
        CHECK(pairs >= 3997);
        CHECK(early > pairs / 2);
        CHECK(converter->resets() == 0);
        CHECK(converter->trimmed() == 0);
        for (std::size_t c = 0; c < out.size(); ++c)
            CHECK(std::abs(out[c].back() - block.samples[c][0]) < 0.0001f);
    }
}

TEST_CASE("Spante switches the network tap without replaying buffered tracks", "[spante]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    engine::TrackTap::Block block {};
    tap->capture(tracks, 1, nullptr);
    tap->deactivate();
    tap->capture(tracks, 1, nullptr);
    tap->activate();
    CHECK_FALSE(pop(*tap, block));
    tracks[0].l[0] = 0.5f;
    tap->capture(tracks, 1, nullptr);
    REQUIRE(pop(*tap, block));
    CHECK(block.samples[0][0] == 0.25f);
    tap->deactivate();
    tap->capture(tracks, 1, nullptr);
    CHECK_FALSE(pop(*tap, block));
}

TEST_CASE("Spante route follows Utility only without an explicit launch setting", "[spante]")
{
    app::SettingsValues prefs;
    const base::threads::ThreadMap map;
    auto route = std::make_unique<Route>(64, map, "", "", true);
    auto reaches = [](const auto& r, std::string_view target) {
        for (int i = 0; i < 1000 && r->status() != target; ++i)
            base::os::sleepForNs(2'000'000);
        return r->status();
    };
    CHECK(prefs.get("spante.mode", 0) == 3);
    prefs.set("spante.mode", 0, 0);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "OFF") == "OFF");
    prefs.set("spante.mode", 0, 1);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "CHECK IP") == "CHECK IP");
    prefs.set("spante.mode", 0, 0);
    route->frame(prefs, std::nullopt);
    prefs.set("spante.ip1", 0, 127);
    prefs.set("spante.ip4", 0, 1);
    prefs.set("spante.mode", 0, 1);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "127.0.0.1") == "127.0.0.1");
    prefs.set("spante.ip4", 0, 2);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "127.0.0.1") == "127.0.0.1");
    route->frame(prefs, "off");
    CHECK(reaches(route, "OFF") == "OFF");
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "127.0.0.2") == "127.0.0.2");
    route->frame(prefs, "127.0.0.3");
    CHECK(reaches(route, "127.0.0.3") == "127.0.0.3");
    route->frame(prefs, "off");
    CHECK(reaches(route, "OFF") == "OFF");
    auto bad = std::make_unique<Route>(64, map, "missing-interface", "", true);
    prefs.set("spante.mode", 0, 2);
    bad->frame(prefs, std::nullopt);
    CHECK(reaches(bad, "CHECK NETWORK") == "CHECK NETWORK");
    prefs.set("spante.mode", 0, 3);
    bad->frame(prefs, std::nullopt);
    CHECK(reaches(bad, "WAITING FOR IP") == "WAITING FOR IP");
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    bad->tap.capture(tracks, 0xffff, nullptr);
    CHECK_FALSE(bad->tap.consume([](const auto&) {}));
}

TEST_CASE("Spante limits a discovery lease to one responsive peer on the local subnet", "[spante]")
{
    base::os::NetInterface nic;
    nic.address = {{192, 168, 5, 3}};
    nic.netmask = {{255, 255, 255, 0}};
    nic.broadcastAddress = {{192, 168, 5, 255}};
    const Ipv4 mac {{192, 168, 5, 7}}, other {{192, 168, 5, 8}};
    CHECK(sameLan(nic, mac));
    CHECK_FALSE(sameLan(nic, nic.address));
    CHECK_FALSE(sameLan(nic, nic.broadcastAddress));
    CHECK_FALSE(sameLan(nic, {{192, 168, 5, 0}}));
    CHECK_FALSE(sameLan(nic, {{192, 168, 6, 7}}));
    CHECK_FALSE(sameLan(nic, Ipv4::loopback()));
    Subscription sub("0123456789abcdef");
    CHECK(sub.hello() == "SPANTE1 SP16 0123456789abcdef");
    const std::string select = "SPANTE1 SELECT 0123456789abcdef";
    CHECK(sub.handle(mac, select + "x", 0).empty());
    const auto grant = sub.handle(mac, select, 0);
    REQUIRE(grant.starts_with("SPANTE1 OFFER 0123456789abcdef "));
    const auto key = grant.substr(grant.size() - 16);
    CHECK(sub.handle(mac, select, 1) == grant);
    CHECK(sub.handle(other, select, 2).starts_with("SPANTE1 BUSY "));
    sub.handle(other, "SPANTE1 PLAY " + key, 3);
    sub.handle(mac, "SPANTE1 PLAY wrong", 4);
    CHECK_FALSE(sub.target());
    sub.handle(mac, "SPANTE1 PLAY " + key, kSecond);
    CHECK(sub.target() == mac);
    sub.handle(mac, "SPANTE1 PLAY " + key, 3 * kSecond);
    sub.handle(other, "SPANTE1 STOP " + key, 4 * kSecond);
    sub.expire(6 * kSecond);
    CHECK(sub.target() == mac);
    sub.expire(7 * kSecond);
    CHECK_FALSE(sub.target());
    sub.handle(mac, "SPANTE1 PLAY " + key, 8 * kSecond);
    CHECK_FALSE(sub.target());
    const auto again = sub.handle(other, select, 9 * kSecond);
    REQUIRE(again.size() == grant.size());
    const auto next = again.substr(again.size() - 16);
    CHECK(next != key);
    sub.handle(other, "SPANTE1 PLAY " + next, 10 * kSecond);
    CHECK(sub.target() == other);
    sub.handle(other, "SPANTE1 STOP " + next, 11 * kSecond);
    CHECK_FALSE(sub.target());
    CHECK(base::os::isLeaseEvent("/proc/1234/exe", "deconfig"));
    CHECK_FALSE(base::os::isLeaseEvent("driftos", "bound"));
}

TEST_CASE("A stalled Spante consumer cannot hold up or overwrite the audio producer", "[spante]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    for (unsigned i = 0; i < engine::TrackTap::kCapacity + 100000; ++i)
    {
        tracks[0].l[0] = static_cast<float>(i);
        tap->capture(tracks, 0xffff, nullptr);
    }
    CHECK(tap->dropped() == 100000);
    engine::TrackTap::Block block {};
    REQUIRE(pop(*tap, block));
    CHECK(block.samples[0][0] == 0.0f);
    tap->deactivate();
    tap->activate();
    CHECK_FALSE(pop(*tap, block));
}

TEST_CASE("Spante retries only sustained local send failures", "[spante]")
{
    SendHealth link;
    for (int burst = 0; burst < 100; ++burst)
    {
        for (int i = 0; i < 63; ++i)
            link.observe(false);
        REQUIRE_FALSE(link.failed());
        link.observe(true);
    }
    for (int i = 0; i < 1000; ++i)
        link.observe(false);
    CHECK(link.failed());
    link.observe(true);
    CHECK_FALSE(link.failed());
}

TEST_CASE("Local output stays bit identical through Spante stalls and reconnects", "[spante]")
{
    using Engine = engine::Engine;
    using Block = std::array<float, base::kBlockFrames>;
    using Outputs = std::array<Block, Engine::kOutputs>;
    const auto makeEngine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare({});
        for (int t = 0; t < base::kTracks; ++t)
        {
            e->router().setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
            e->router().setTrackParam(0, t, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
        }
        return e;
    };
    auto tap = std::make_unique<engine::TrackTap>();
    auto reference = makeEngine(), live = makeEngine();
    tap->deactivate();
    live->setTrackTap(tap.get());
    Block left {}, right {};
    const float* inputs[] = {left.data(), right.data()};
    auto render = [&](Engine& e, Outputs& buf) {
        std::array<float*, Engine::kOutputs> out {};
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = buf[i].data();
        base::rt::ScopedRealtimeThread realtime;
        e.process({.in = inputs, .numIn = 2, .out = out.data(), .numOut = Engine::kOutputs, .frames = base::kBlockFrames});
    };
    Outputs expected {}, actual {};
    bool audible = false;
    for (int n = 0; n < 256; ++n)
    {
        if (n == 16 || n == 168)
            tap->activate();
        if (n == 136 || n == 224)
            tap->deactivate();
        if (n == 80 || n == 88)
        {
            reference->outputs().router().setMuteAll(n == 80);
            live->outputs().router().setMuteAll(n == 80);
        }
        for (std::size_t i = 0; i < left.size(); ++i)
        {
            left[i] = 0.015f * std::sin((static_cast<float>(n) * 64 + static_cast<float>(i)) * 0.07f);
            right[i] = left[i] * 0.5f;
        }
        render(*reference, expected);
        render(*live, actual);
        REQUIRE(std::memcmp(expected.data(), actual.data(), sizeof(Outputs)) == 0);
        audible |= std::abs(actual[0].back()) > 0.00001f;
        if (n >= 168 && n < 224)
            REQUIRE(tap->consume([](const auto&) {}));
    }
    CHECK(audible);
    CHECK(tap->dropped() == 120 - engine::TrackTap::kCapacity);
}
