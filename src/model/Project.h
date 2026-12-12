// The document root (plan §4.1): the shape of the stock tree (ProjectData, SceneData×16, ArrangementData, RibbonData,
// MidiSettingData) plus what freesp16 adds (MIDI learn, the import origin, the sample pool). Plain values owned by the
// message thread, changed only through edit/ commands; the engine reads SceneImages built from it, never the model.
// A Project is ≈ 1.2 MB: allocate it on the heap (newProject()).
#pragma once

#include "base/Limits.h"
#include "model/Scene.h"
#include "model/TouchArp.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace model
{
struct ProjectSettings // ProjectData
{
    int masterVolume = 100, headphoneVolume = 100, sendTrackVolume = 100, monitorVolume = 100; // MONITOR LEVEL 100 (M p.33)
    AfsSettings afs {};
    bool softLimiter = false;
    bool playArrangement = false;
    int swing = 0;        // the odd steps' delay in % of a step, 0–75 (as the stock screen shows it)
    double tempo = 120.0; // BPM
    QuantizeUnit patternQuantize = QuantizeUnit::Pattern;
    QuantizeUnit padQuantize = QuantizeUnit::Step; // record QUANTIZE 1/16*
    QuantizeUnit recQuantize = QuantizeUnit::Off; // freesp16 REC QUANTIZE
    bool padStartsSequence = false;
    int currentScene = 0, currentPattern = 0;
    int masterKey = 0; // OFF or the index of a Camelot key
    bool sendIntoMaster = false; // in BOTH mode, process the send return through MASTER FX
    Unknown unknown {};
    friend bool operator== (const ProjectSettings&, const ProjectSettings&) = default;
};

struct Section // one arranger row
{
    int scene = 0, pattern = 0;
    int repeats = 1;
    std::optional<double> bpm {};
    Unknown unknown {};
    friend bool operator== (const Section&, const Section&) = default;
};

struct Arrangement
{
    std::vector<Section> sections {}; // ≤ base::kArrangerRows
    Unknown unknown {};
    friend bool operator== (const Arrangement&, const Arrangement&) = default;
};

struct RibbonItem
{
    std::string target {}; // parameter key ("" = none)
    double top = 1.0, bottom = 0.0;
    int curve = 0, smoothMs = 0;
    bool disabled = false;
    int release = 0; // AFTERTOUCH SETTING places: AT RELEASE choice (model/AftertouchLaw.h), 0 = the project's
    Unknown unknown {};
    friend bool operator== (const RibbonItem&, const RibbonItem&) = default;
};

inline constexpr int kRibbonUserSets = 2, kRibbonItems = 8; // USER1/USER2 × 8 targets

inline constexpr int kAftertouchMappings = kRibbonUserSets;

struct RibbonSettings // RibbonData
{
    std::array<std::array<RibbonItem, kRibbonItems>, kRibbonUserSets> user {};
    std::array<touch::Arp, kRibbonUserSets> arp{touch::defaults, touch::defaults};
    std::array<int, kRibbonUserSets> arpRoot{}; // 0 follows the track, 1..12 select C..B
    std::array<RibbonItem, kRibbonItems> aftertouch {};
    auto& mappings(int bank) noexcept
    {
        return bank == kAftertouchMappings ? aftertouch : user[static_cast<std::size_t>(bank)];
    }
    const auto& mappings(int bank) const noexcept
    {
        return bank == kAftertouchMappings ? aftertouch : user[static_cast<std::size_t>(bank)];
    }
    int pitchTopCents = 200, pitchBottomCents = -200; // TOUCH STRIP PITCH RANGE ±200 ct (M p.15; also PB receive)
    int aftertouchRelease = 0; // AT RELEASE choice (model/AftertouchLaw.h), 0 = AUTO
    Unknown unknown {};
    friend bool operator== (const RibbonSettings&, const RibbonSettings&) = default;
};

inline constexpr std::array<int, base::kTracks> kDefaultChannels {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

struct MidiPortSettings // MidiSettingData Input / Output
{
    bool clock = true, startStop = true, noteCc = true, songPosition = true;
    bool programPerPattern = false; // output only
    std::array<int, base::kTracks> channels = kDefaultChannels; // per track: 1–16 (IN: 0 = OFF)
    Unknown unknown {};
    friend bool operator== (const MidiPortSettings&, const MidiPortSettings&) = default;
};

struct MidiSettings
{
    MidiPortSettings input {}, output {};
    Unknown unknown {};
    friend bool operator== (const MidiSettings&, const MidiSettings&) = default;
};

struct MidiLearn // one learnt control: a CC (or note) of a channel drives a parameter of a track
{
    int channel = 1;   // 1–16
    int controller = 0; // CC number 0–127
    std::string param {}; // parameter key
    int track = -1;       // −1 = the selected track
    Unknown unknown {};
    friend bool operator== (const MidiLearn&, const MidiLearn&) = default;
};

struct SampleRef // a sample of the pool: tracks refer to it by id
{
    std::string id {};   // content hash
    std::string path {}; // "$Lib/…", "$Bundle/…", "$Ext:<name>/…" or absolute
    std::string name {};
    Unknown unknown {};
    friend bool operator== (const SampleRef&, const SampleRef&) = default;
};

// Where an imported project came from (a later importer can re-import an unedited one).
struct ProjectOrigin
{
    std::string format {};    // "" = made here; "sp16-prj" = a stock project / resume file
    std::string file {};      // the source's file name
    std::string contentId {}; // "sha256:<hex>" of the source's bytes
    int sourceVersion = 0, sourceMinorVersion = 0;
    int importer = 0; // the importer's version
    bool nativeEnvelopeTiming = false; // a DriftOS package can carry native timing
    Unknown unknown {};
    friend bool operator== (const ProjectOrigin&, const ProjectOrigin&) = default;
    bool imported() const noexcept { return ! format.empty(); }
    // Stock 1.60 writes project format version 3. Its HOLD and RELEASE are stock knob indices.
    bool stockEnvelopeTiming() const noexcept
    {
        return format == "sp16-prj" && sourceVersion == 3 && ! nativeEnvelopeTiming;
    }
};

struct Project
{
    ProjectSettings settings {};
    ProjectOrigin origin {};
    std::array<Scene, base::kScenes> scenes;
    Arrangement arrangement {};
    RibbonSettings ribbon {};
    MidiSettings midi {};
    std::vector<MidiLearn> midiLearn {};
    std::vector<SampleRef> samples {};
    Unknown unknown {};
    friend bool operator== (const Project&, const Project&) = default;

    const SampleRef* sample(std::string_view id) const noexcept;
    bool stockEnvelopeTiming(int scene) const noexcept
    {
        return scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))].stockEnvelopeTiming.value_or(
            origin.stockEnvelopeTiming());
    }
};

// A new project as the manual describes it: the header defaults plus the per-index ones (track n and scene n take
// palette colour n).
std::unique_ptr<Project> newProject();
} // namespace model
