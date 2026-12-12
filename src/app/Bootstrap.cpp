#include "app/Bootstrap.h"

#include "app/AnalogFilterCv.h"

#include "app/ControllerHost.h"
#include "app/DevConsole.h"
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/FirstFrameReceipt.h"
#include "app/PowerHost.h"
#include "audio/bridge/MasterRateConverter.h"
#include "app/GuiHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SpanteRoute.h"
#include "app/SampleVolumes.h"
#include "app/SettingsValues.h"
#include "app/StandbyHandoff.h"
#include "app/ThermalWatch.h"
#include "app/StripLive.h"
#include "app/Loop.h"
#include "app/Settings.h"
#include "app/TestTone.h"
#include "app/UtilitySync.h"
#include "app/WaveTables.h"
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/os/Os.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"
#include "plugin/clap/Instance.h"
#include "plugin/lv2/Metadata.h"

#include <charconv>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <string>
#include <utility>

namespace app
{
namespace
{
std::string get(const hal::PlatformSettings& s, const std::string& key, std::string fallback = {})
{
    const auto it = s.find(key);
    return it == s.end() ? std::move(fallback) : it->second;
}

double getNumber(const hal::PlatformSettings& s, const std::string& key, double fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    double v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc {} ? v : fallback;
}

base::LogLevel levelFrom(const std::string& name)
{
    if (name == "debug")
        return base::LogLevel::Debug;
    if (name == "warn")
        return base::LogLevel::Warn;
    if (name == "error")
        return base::LogLevel::Error;
    return base::LogLevel::Info;
}

void listAudio(hal::Platform& platform)
{
    for (const auto& d : platform.audio().list())
    {
        std::printf("%-32s %s\n", d.id.c_str(), d.name.c_str());
        for (const auto& l : d.layouts)
            std::printf("    %8.0f Hz  in %2d  out %2d\n", l.rate, l.inputChannels, l.outputChannels);
    }
}

std::string describeMidi(hal::Platform& platform)
{
    std::string out;
    for (const auto& p : platform.midi().list())
        out += p.id + "  " + p.name + (p.input ? "  in" : "") + (p.output ? "  out" : "") + "\n";
    return out.empty() ? std::string("no MIDI ports\n") : out;
}

const char* defaultAudioDevice(const hal::Platform& platform)
{
    return platform.id() == "headless" ? "null" : "default";
}

// The glyph atlases: the "resources" setting, else resources/ next to the program or up to three levels above it (an
// installed tree, a build tree), else the working directory's.
std::string atlasDirectory(const hal::PlatformSettings& settings)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto r = get(settings, "resources"); ! r.empty())
        return (fs::path(r) / "atlas").string();
    if (const auto exe = base::os::executablePath(); ! exe.empty())
    {
        auto dir = fs::path(exe).parent_path();
        for (int up = 0; up < 5 && ! dir.empty(); ++up, dir = dir.parent_path())
        {
            for (const char* sub : {"resources/atlas", "share/driftos/resources/atlas"})
                if (fs::is_directory(dir / sub, ec))
                    return (dir / sub).string();
            if (dir == dir.parent_path())
                break;
        }
    }
    return "resources/atlas";
}
} // namespace

int run(hal::PlatformSettings settings)
{
    if (settings.contains("help"))
    {
        std::fputs(usage(), stdout);
        return 0;
    }
    mergeSettingsEnvironment(settings);
    if (const auto config = get(settings, "config"); ! config.empty())
        if (auto r = mergeConfigFile(config, settings); ! r)
        {
            std::fprintf(stderr, "driftos: %s: %s\n", r.error().message.c_str(), config.c_str());
            return 2;
        }

    // Before any thread exists: termination signals become a pollable handle for the UI loop.
    base::os::TerminationRequests termination;
    auto& log = base::Log::instance();
    log.setLevel(levelFrom(get(settings, "log_level", "info")));
    static const char* crashContext = "start-up";
    base::os::installCrashReporter(2, &crashContext);

    auto created = hal::createPlatform(settings);
    if (! created)
    {
        APP_LOG_ERROR("app", "%s (%s)", created.error().message.c_str(), created.error().detail.c_str());
        return 1;
    }
    auto& platform = *created.value();
    const auto paths = platform.storage().paths();
    // The UTILITY settings (machine preferences; the project-stored ones through the bus), shared by the GUI and the
    // subsystems that follow them (read before the audio opens: AFS RETURN asks for inputs).
    const auto settingsFile = paths.data.empty() || get(settings, "document", "1") == "0"
                                  ? std::filesystem::path {}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile);

    const bool unit = platform.id() == "imx6";
    std::map<std::string, std::string, std::less<>> audioOverrides;
    if (unit)
    {
        for (const std::string key : {"audio_filter_return_headroom", "audio_aux_headroom", "dsp_threads",
                                      "dsp_adaptive", "dither", "audio_diagnostics"})
        {
            if (const auto it = settings.find(key); it != settings.end())
                audioOverrides.emplace(key, it->second);
            else
            {
                const bool enabled = utility.get(key, 0) >= 0.5f;
                // ON permits the normal pinned-core / compatible-device policy for the helper and adaptive split.
                if (! enabled || (key != "dsp_threads" && key != "dsp_adaptive"))
                    settings.emplace(key, enabled ? "1" : "0");
            }
        }
        platform.configureInternalAudio(settings);
    }
    if (unit && get(settings, "audio_diagnostics") == "1")
        settings.try_emplace("log_file", "1");
    if (! paths.logs.empty() && settings.contains("log_file"))
        log.openFile(get(settings, "log_file") == "1" ? paths.logs + "/driftos.log" : get(settings, "log_file"));

    APP_LOG_INFO("app", "DriftOS %s on %s: %s", APP_VERSION, base::os::osName(), platform.describe().c_str());
    APP_LOG_INFO("app", "cpu: %s, %d cores, simd %s", base::os::cpuModel().c_str(), base::os::coreCount(),
                 base::simd::backendName());

    if (settings.contains("list_audio"))
    {
        listAudio(platform);
        return 0;
    }
    if (settings.contains("list_midi"))
    {
        std::fputs(describeMidi(platform).c_str(), stdout);
        return 0;
    }

    // System tuning, then every thread is spawned with the fitted map.
    auto& map = platform.threadMap();
    map = platform.tuning().threadMap();
    const auto tuning = platform.tuning().apply(map);
    if (map[base::threads::Role::Ui].cores != 0)
    {
        const auto ui = base::threads::adopt(map, base::threads::Role::Ui);
        APP_LOG_DEBUG("tuning", "UI thread (pinned=%d niced=%d)", ui.pinned ? 1 : 0, ui.niced ? 1 : 0);
    }
    for (std::string_view text = tuning.text; ! text.empty();)
    {
        const auto nl = text.find('\n');
        const auto line = text.substr(0, nl);
        APP_LOG_INFO("tuning", "%.*s", static_cast<int>(line.size()), line.data());
        text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
    }
    APP_LOG_DEBUG("tuning", "thread map: %s", map.describe().c_str());

    // Audio.
    hal::AudioRequest request;
    request.id = get(settings, "audio_device", defaultAudioDevice(platform));
    // Keep the hardware-tested buffer profile for the internal codecs. Larger profiles are explicit settings.
    const bool internalCodecs = unit && (request.id == "default" || request.id == "int");
    const bool djs1000 = platform.board().id == "djs1000";
    const bool sp16Codecs = internalCodecs && ! djs1000;
    request.rate = getNumber(settings, "audio_rate", 44100.0);
    request.periodFrames = static_cast<int>(getNumber(settings, "audio_period", sp16Codecs ? 64 : 256));
    request.periods = static_cast<int>(getNumber(settings, "audio_periods", sp16Codecs ? 2 : 3));
    // Inputs: on the unit (a board with LINE IN) all of them (LINE IN, the filter's return); on a desktop (a
    // microphone) only when asked for.
    const bool boardInputs = unit && platform.board().has(hal::InputPort::LineIn);
    // On a computer the analog filter's return (UTILITY AFS RETURN with AFS SEND, both set) needs them too.
    const bool loopInputs = utility.get("audio.in.afsReturn", 0) > 0.5f && utility.get("audio.out.afsSend", 0) > 0.5f;
    request.inputChannels = static_cast<int>(getNumber(settings, "audio_inputs", boardInputs || loopInputs ? -1 : 0));
    request.outputChannels = static_cast<int>(getNumber(settings, "audio_outputs", -1));
    // The device callback: the engine, or a sine for a quick output check (test_tone=<Hz>).
    const double toneHz = getNumber(settings, "test_tone", 0.0);
    TestTone tone(toneHz);
    std::unique_ptr<spante::Route> ethernet;
    std::optional<std::string> networkOverride;
    if (settings.contains("spante"))
    {
        networkOverride = get(settings, "spante");
        audioOverrides.emplace("spante.mode", networkOverride->empty() ? "off" : *networkOverride);
    }
    std::unique_ptr<hal::AudioDevice> audio;
    // The samples (declared before the engine: the pool outlives the engine's references). $Bundle follows the
    // document, which exists only further down.
    std::unique_ptr<Document> document;
    SampleHost samples(map, std::filesystem::path(paths.data), // $Lib = the data root (Samples/, Recordings/, …)
                       [&document]
                       { return document ? document->bundle() : std::filesystem::path {}; });
    // The CLAP libraries (app/PluginHost) outlive the engine: its queues may still hold plug-ins to release.
    plugin::clap::DsoRegistry clapLibraries;
    std::unique_ptr<EngineHost> engine;
    hal::AudioFormat format;
    if (auto opened = platform.audio().open(request))
    {
        audio = std::move(opened.value());
        format = audio->format();
    }
    else
        APP_LOG_ERROR("audio", "%s: %s (%s) — running without sound", request.id.c_str(),
                      opened.error().message.c_str(), opened.error().detail.c_str());
    // A master off 44.1 kHz (a 48 kHz-only card, a JACK server at 48/96 kHz) gets the fixed-ratio converter in front of
    // the engine (plan §8.6), which then runs at 44.1 kHz as everywhere.
    std::unique_ptr<audio::MasterRateConverter> converter;
    const bool convert = audio && audio::MasterRateConverter::needed(format.rate);
    // Without a device the engine still runs the model (the GUI's state), only not the sound.
    auto channelMap = EngineHost::ChannelMap::Desktop;
    if (audio && audio->info().kind == hal::AudioDeviceKind::Internal)
        channelMap = djs1000 ? EngineHost::ChannelMap::MainPhones : EngineHost::ChannelMap::UnitCodecs;
    const double loopLatency = getNumber(settings, "afs_loop_latency_frames", 0.0);
    const int loopLatencyFrames = loopLatency > 0 && loopLatency <= 65536 ? static_cast<int>(loopLatency) : 0;
    engine = std::make_unique<EngineHost>(audio ? format.outputChannels : 2, audio ? format.inputChannels : 0,
                                          convert ? base::kEngineRate : (audio ? format.rate : request.rate),
                                          channelMap, loopLatencyFrames, audio && audio->analogLoop() != nullptr);
    auto& stretchBank = engine->engine().stretchBank();
    auto stretchRevision = utility.revision();
    const auto syncStretch = [&] {
        const auto name = stretchBackend(&utility);
        if (name != stretchBank.selected())
            stretchBank.select(name);
    };
    syncStretch();
    const auto sceneProgram = get(settings, "as1_scene_program", "changed");
    using engine::midi_rt::As1SceneProgram;
    if (sceneProgram == "hold")
        engine->engine().midi().setAs1SceneProgram(As1SceneProgram::Hold);
    else if (sceneProgram == "always")
        engine->engine().midi().setAs1SceneProgram(As1SceneProgram::Always);
    if (convert)
    {
        converter = std::make_unique<audio::MasterRateConverter>(*engine);
        APP_LOG_INFO("audio", "the device runs at %.0f Hz: fixed-ratio converter to the %.0f Hz engine", format.rate,
                     base::kEngineRate);
    }
    samples.attach(*engine);
    // TIME STRETCH WAVE's tables: built on the samples' workers, installed per scene and track (app/WaveTables.h).
    WaveTables waveTables(samples.workers(), samples.tracks(), engine->bridge());
    // BROWSE's INTERNAL and USB sample folders (the unit's stock disk, sticks), before the resumed project loads its
    // samples; the frame below follows plugged / pulled volumes.
    samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), nullptr);
    double volumesAtMs = 0;

    if (auto* panel = platform.panel())
        if (auto r = engine->attachPanel(*panel); ! r) // the pads' fast path to the engine (plan §7.3)
            APP_LOG_WARN("input", "panel: %s", r.error().message.c_str());

    // The document: the last project (resume), autosave, the save at shutdown. Every applied change reaches the engine
    // (EngineSync), the opened project first. Without a document (document=0): a new project in a bare command bus.
    // BAR MODE (a machine preference): the first install already plays 4 BARS' 64 steps when it is chosen.
    engine->sync().startMaxPatternSteps(maxPatternSteps(&utility));
    std::unique_ptr<edit::CommandBus> scratchBus;
    const auto engineHook = [&](edit::CommandBus& bus)
    {
        bus.setApplyHook([sync = &engine->sync()](const edit::ChangeSet& c, const model::Project& p)
                         { sync->apply(c, p); });
    };
    if (get(settings, "document", "1") != "0" && ! paths.data.empty())
    {
        Document::Config dc;
        dc.dataDir = paths.data;
        dc.resume = get(settings, "resume", "1") != "0";
        dc.autosave = get(settings, "autosave", "1") != "0";
        dc.autosaveIdleMs = getNumber(settings, "autosave_interval", 60.0) * 1000.0;
        dc.threads = &map;
        document = std::make_unique<Document>(std::move(dc));
        engineHook(document->bus());
        const auto nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
        for (const auto& line : document->start(nowMs))
            APP_LOG_INFO("doc", "%s", line.c_str());
    }
    else
        scratchBus = std::make_unique<edit::CommandBus>();
    auto& bus = document ? document->bus() : *scratchBus;
    if (! document)
        engineHook(bus);
    if (engine->sync().stats().scenes == 0) // start() opened nothing through the bus: install the project as it is
        engine->sync().installProject(bus.project());

    if (audio)
    {
        const bool timing = internalCodecs && get(settings, "audio_diagnostics", "0") == "1";
        plugin::clap::Instance::setProcessTiming(timing); // before any plug-in is mounted (the host comes later)
        const char* renderMode = "test tone";
        if (toneHz <= 0)
        {
            renderMode = "engine, helper off";
            engine->engine().setDspTiming(timing);
            const bool helperPinned = map[base::threads::Role::Dsp].cores != 0;
            if (getNumber(settings, "dsp_threads", unit && helperPinned ? 1.0 : 0.0) >= 1.0)
            {
                const bool adaptiveCompatible = sp16Codecs && ! converter;
                const bool adaptive = get(settings, "dsp_adaptive", adaptiveCompatible ? "1" : "0") == "1";
                if (engine->startDspHelper(map, adaptive && adaptiveCompatible, timing))
                {
                    renderMode = "engine, helper started";
                    if (adaptive && ! adaptiveCompatible)
                        APP_LOG_INFO("dsp", "adaptive scheduling unavailable for this audio device; using the alternating split");
                }
                else
                {
                    renderMode = "engine, helper unavailable";
                    APP_LOG_WARN("dsp", "track render helper unavailable; rendering on one core");
                }
            }
        }
        if (toneHz <= 0 && (unit || networkOverride))
        {
            ethernet = std::make_unique<spante::Route>(format.periodFrames, map, get(settings, "spante_interface"),
                                                       get(settings, "spante_tai_offset"), unit);
            ethernet->frame(utility, networkOverride);
            engine->engine().setTrackTap(&ethernet->tap);
        }
        hal::AudioCallback& callback = toneHz > 0   ? static_cast<hal::AudioCallback&>(tone)
                                       : converter ? static_cast<hal::AudioCallback&>(*converter)
                                                   : *engine;
        if (auto started = audio->start(callback))
        {
            APP_LOG_INFO("audio", "%s: %.0f Hz, %d frames x %d, in %d out %d", audio->info().name.c_str(),
                         format.rate, format.periodFrames, format.periods, format.inputChannels, format.outputChannels);
            if (timing)
                APP_LOG_INFO("audio", "diagnostic render: %s", renderMode);
            // The frames from a rendered frame to the speaker: the playhead and a pad hit's recorded step use it.
            engine->setOutputLatency(static_cast<int>(audio->stats().outputLatencyFrames));
        }
        else
        {
            APP_LOG_ERROR("audio", "%s: %s (%s)", request.id.c_str(), started.error().message.c_str(),
                          started.error().detail.c_str());
            audio.reset();
            engine->engine().setTrackTap(nullptr);
            ethernet.reset();
            engine->stopDspHelper();
        }
    }

    crashContext = "running";
    LoopOptions loopOptions;
    loopOptions.runSeconds = getNumber(settings, "run_seconds", 0.0);
    loopOptions.backend = get(settings, "render", unit ? "gles2" : "soft") == "gles2"
                              ? hal::RenderBackend::Gles2
                              : hal::RenderBackend::Soft;
    // Let the launcher's transition own the screen until the first GUI frame when it requests a receipt.
    FirstFrameReceipt firstFrame(base::os::environment(FirstFrameReceipt::kVariable).value_or(""));
    loopOptions.showStartupFrame = unit && ! firstFrame.wanted();
    Loop loop(platform, loopOptions, &termination);
    loop.setFirstFrameHook([&firstFrame] { firstFrame.send(); });

    utility.attachProject(&bus);
    UtilitySync utilitySync(engine->bridge(), utility, &bus); // the strip's USER sets, metronome volume, …
    // The external audio interface as a secondary of the master device (only with a master).
    std::unique_ptr<ExtAudioHost> extAudio;
    if (audio)
    {
        audio::MasterInfo master;
        master.rate = format.rate;
        master.period = format.periodFrames;
        if (converter) // the bridges run inside the engine's callback: the engine's rate, ~ the period in its frames
        {
            master.rate = base::kEngineRate;
            master.period = static_cast<int>(std::lround(format.periodFrames * base::kEngineRate / format.rate));
        }
        extAudio = std::make_unique<ExtAudioHost>(platform.audio(), *engine, utility, &bus, master, audio->info().id);
        extAudio->describeMaster({audio->info().id, audio->info().name, format, audio->analogLoop() != nullptr});
    }
    // MIDI ports and PRO DJ LINK (midi=0: none).
    std::unique_ptr<MidiHost> midi;
    if (get(settings, "midi", "1") != "0")
        midi = std::make_unique<MidiHost>(platform.midi(), *engine, map, utility, &bus);
    // The MIDI controllers (ports whose ROLE is CONTROLLER drive the logical controls).
    ControllerHost controllers(midi.get(), utility);
    // KEYBOARD MAP: the user's key bindings live in the preferences.
    auto* keys = platform.keyBindings();
    if (keys != nullptr)
        keys->restore(utility.text("keyboard.map"));
    std::uint64_t keysSaved = keys != nullptr ? keys->revision() : 0;

    // PLUGIN tracks' CLAP plug-ins (plugins=0: none). The scan runs when the first PLUGIN track needs it.
    std::unique_ptr<PluginHost> plugins;
    if (get(settings, "plugins", "1") != "0")
    {
        PluginHost::Options o;
        o.lv2Paths = plugin::lv2::defaultSearchPaths();
        const double ceiling = getNumber(settings, "plugin_dsp_ceiling", unit ? 80.0 : 0.0);
        const double maxActive = getNumber(settings, "plugin_max_active", unit ? 8.0 : 0.0);
        if (ceiling > 0.0 && ceiling <= 100.0)
            o.dspCeiling = static_cast<float>(ceiling / 100.0);
        if (maxActive > 0.0 && maxActive <= 1024.0)
            o.maxActive = static_cast<int>(maxActive);
        o.audioLoad = [&audio] { return audio ? audio->stats().load : 0.0f; };
        o.scan.workDir = paths.temp;
        o.scan.probeExe = base::os::executablePath(); // Main.cpp answers the probe flag
        o.scan.abi.unit = unit;
        // <shared>/Plugins first (named after no app: on the unit the stick's root under the boot menu, else
        // /root/data; the desktop's data folder), then the CLAP paths. User presets: <shared>/Presets/Plugins (the
        // same standard, created when the first one is saved).
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
        {
            const auto folder = std::filesystem::path(root) / "Plugins";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            o.installFolder = folder.string();
            o.searchPaths.insert(o.searchPaths.begin(), o.installFolder);
            o.lv2Paths.insert(o.lv2Paths.begin(), o.installFolder);
            o.scan.documentationFolder = std::filesystem::path(root) / "PluginDocs";
            o.presetsFolder = (std::filesystem::path(root) / "Presets" / "Plugins").string();
        }
        if (! settingsFile.empty())
            o.scan.cacheFile = (settingsFile.parent_path() / "plugin-scan.cache").string();
        if (document) // the states the session writes, beside the document's autosave and resume state
            o.sessionFolder = (document->systemDir() / "plugin-session").string();
        plugins = std::make_unique<PluginHost>(
            clapLibraries, engine->bridge(), engine->engine().sampleRate(), bus,
            [&document] { return document ? document->bundle() : std::filesystem::path {}; }, std::move(o));
        if (document) // a user SAVE writes the live plug-in states first, then the bundle gets the ones it names
            plugins->attach(*document);
    }
    // A track exchange moves the two tracks' plug-ins with them (the engine moves their instruments in the same block).
    int pluginExchange = 0;
    if (plugins)
        pluginExchange = engine->sync().addExchangeHook(
            [p = plugins.get()](int scene, int a, int b) { p->exchange(scene, a, b); });

    // The GUI (gui=0: none, the loop's plain frame).
    StripLive strip; // the strip's live contact, for TOUCH STRIP SETTING
    // The standby (the POWER key, AUTO STANDBY): saved and checked, then the boot menu switches the unit off.
    StandbyHandoff standby(base::os::environment(StandbyHandoff::kVariable).value_or(""),
                           djs1000 ? "" : base::os::environment(StandbyHandoff::kKeepTimerVariable).value_or(""));
    const auto bootStick = base::os::environment("BOOTMENU_STICK").value_or("");
    // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (declared before the GUI, which calls it).
    PowerHost power(&platform, &utility, static_cast<double>(base::os::monotonicNs()) / 1e6);
    power.setStandbyHook([&standby] { standby.request(); });
    power.setSources({
        [&midi] { return midi && midi->wanted().pdjl; },
        [&platform, &extAudio, &bootStick]
        {
            if (! bootStick.empty())
                return true; // the launcher may mount the stick outside the browser's removable volumes
            for (const auto& v : platform.storage().volumes())
                if (v.removable)
                    return true;
            if (extAudio)
                for (const auto& c : extAudio->choices())
                    if (c.connected)
                        return true;
            return false;
        },
        {}, // USB MASS STORAGE MODE: not on these platforms yet
    });
    bool exitToBootmenu = false;
    AnalogFilterCv filterCv;
    auto* filterBoard = audio ? audio->analogLoop() : nullptr;
    const bool hasCvWriter = filterBoard && filterCv.start(map, engine->engine(), *filterBoard);
    std::unique_ptr<GuiHost> gui;
    if (get(settings, "gui", "1") != "0")
    {
        const auto atlas = atlasDirectory(settings);
        AppContext context;
        const auto guide = std::filesystem::path("MIDI") / "presets.tsv";
        const auto packagedPresets = std::filesystem::path(paths.data) / guide;
        const auto upgradePresets = std::filesystem::path(bootStick) / "driftos-data" / "driftos" / guide;
        std::error_code presetError;
        if (! paths.data.empty() && std::filesystem::is_regular_file(packagedPresets, presetError))
            context.synthPresetFile = packagedPresets;
        else if (unit && ! bootStick.empty() && std::filesystem::is_regular_file(upgradePresets, presetError))
            context.synthPresetFile = upgradePresets;
        else
            context.synthPresetFile = std::filesystem::path(atlas).parent_path() / "midi-guide" / "presets.tsv";
        context.samples = &samples;
        context.document = document.get();
        context.platform = &platform;
        context.settings = &utility;
        context.audioOverrides = std::move(audioOverrides);
        context.spanteStatus = [&ethernet] { return ethernet ? ethernet->status() : std::string("NO ENGINE"); };
        context.midi = midi.get();
        context.extAudio = extAudio.get();
        context.controllers = &controllers;
        context.keys = keys;
        context.strip = &strip;
        context.power = &power;
        context.plugins = plugins.get();
        // Built-in effect presets live beside the shared plug-in presets.
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
            context.fxPresetsFolder = (std::filesystem::path(root) / "Presets" / "FX").string();
        context.analogLoop = filterBoard;
        context.analogCv = hasCvWriter ? &filterCv : nullptr;
        if (unit && ! bootStick.empty())
            context.exitToBootmenu = [&exitToBootmenu] { exitToBootmenu = true; };
        gui = std::make_unique<GuiHost>(bus, engine.get(), atlas, settingsFile, context);
        gui->setFrameDiagnostics(get(settings, "audio_diagnostics", "0") == "1"); // the "gui" lines at quit
        const auto now = [] { return static_cast<double>(base::os::monotonicNs()) / 1e6; };
        if (extAudio)
            extAudio->setNotice([&gui](const std::string& text) { gui->shell().showToast(text); });
        loop.setTouchHook([&gui, now](const hal::TouchEvent& t) { gui->touch(t, now()); });
        loop.setDrawHook([&gui, now](hal::RenderSurface& s) { return gui->frame(s, now()); });
        loop.setIdlePredicate([&gui] { return gui->canIdle(); });
        gui->shell().setDspLoadSource(
            [&audio]
            {
                gui::Shell::DspLoad d;
                if (audio)
                {
                    d.load = audio->takeLoad();
                    d.xruns = audio->stats().xruns;
                }
                return d;
            });
    }

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) asks for the standby, which the frame hook runs. Elsewhere Control::Power goes to the GUI like any key
    // (nothing binds it).
    const bool powerKey = platform.caps().standby;
    bool standbyByKey = false;
    bool standbyWithoutWrites = false;
    loop.setControlHook(
        [&gui, &strip, &standby, &standbyByKey, powerKey](const hal::ControlEvent& e)
        {
            if (powerKey && e.control == hal::Control::Power && e.kind == hal::ControlEvent::Kind::Press)
            {
                APP_LOG_INFO("app", "POWER key: saving, then standby");
                standbyByKey = true;
                standby.request();
                return;
            }
            strip.observe(e);
            if (gui)
                gui->control(e, static_cast<double>(base::os::monotonicNs()) / 1e6);
        });
    if (auto* s = platform.strip())
        if (auto r = s->start(); ! r)
            APP_LOG_WARN("input", "touch strip: %s", r.error().message.c_str());

    DevConsole console;
    console.add("quit", "quit the program", [&](std::string_view) {
        loop.quit();
        return std::string("bye\n");
    });
    console.add("audio", "the audio device and its counters", [&](std::string_view) {
        if (! audio)
            return std::string("no audio device\n");
        const auto s = audio->stats();
        char text[256];
        std::snprintf(text, sizeof text, "%s: %.0f Hz, %d x %d, periods %llu, xruns %llu, load %.1f %%%s\n",
                      audio->info().id.c_str(), audio->format().rate, audio->format().periodFrames,
                      audio->format().periods, static_cast<unsigned long long>(s.periods),
                      static_cast<unsigned long long>(s.xruns), static_cast<double>(s.load) * 100.0, audio->lost() ? " (lost)" : "");
        return std::string(text);
    });
    console.add("devices", "list the audio devices", [&](std::string_view) {
        std::string out;
        for (const auto& d : platform.audio().list())
            out += d.id + "  " + d.name + "\n";
        return out;
    });
    console.add("midi", "the MIDI ports", [&](std::string_view) {
        return midi ? midi->describe() : describeMidi(platform);
    });
    console.add("doc", "the open project", [&](std::string_view) {
        return document ? document->describe() : std::string("no document\n");
    });
    console.add("save", "save the project", [&](std::string_view) {
        if (! document)
            return std::string("no document\n");
        const auto r = document->save();
        return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n";
    });
    console.add("engine", "the engine's sync counters", [&](std::string_view) {
        const auto st = engine->sync().stats();
        const auto f = engine->feed();
        char text[256];
        std::snprintf(text, sizeof text,
                      "blocks %llu, %s, %.2f bpm, scene %d pattern %d; sent params %llu scenes %llu patterns %llu "
                      "failed %llu\n",
                      static_cast<unsigned long long>(f.blocks), f.playing ? "playing" : "stopped",
                      static_cast<double>(f.bpm), f.scene + 1, f.pattern + 1,
                      static_cast<unsigned long long>(st.params), static_cast<unsigned long long>(st.scenes),
                      static_cast<unsigned long long>(st.patterns), static_cast<unsigned long long>(st.failed));
        return std::string(text);
    });
    console.add("shot", "shot <file.ppm>: write the last GUI frame", [&](std::string_view file) {
        if (! gui)
            return std::string("no GUI\n");
        return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n");
    });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level", [&](std::string_view level) {
        log.setLevel(levelFrom(std::string(level)));
        return std::string("ok\n");
    });
    const bool consoleOn = get(settings, "console") == "1";
    if (consoleOn)
        if (auto r = console.start(map); ! r)
            APP_LOG_WARN("console", "%s", r.error().message.c_str());
    // Everything a standby writes, each write checked: the plug-in states (as a SAVE writes them: PluginHost::saveFor
    // into the session store, with the knob turns still queued for the audio thread, their ids into the project), the
    // unsaved changes and the resume state (Document::prepareStandby), the preferences.
    const auto saveForHandoff = [&]() -> base::Result<void>
    {
        if (document)
            document->waitForSave(); // a SAVE in flight first (its result, then the standby's own writes)
        if (plugins)
            if (auto r = plugins->saveFor(document ? document->bundle() : std::filesystem::path {}); ! r)
            {
                const auto& e = r.error();
                return base::Result<void>::failure("Could not write the plug-in states",
                                                   e.detail.empty() ? e.message : e.message + ": " + e.detail);
            }
        if (document)
            if (auto r = document->prepareStandby(); ! r)
                return r;
        if (! utility.save())
            return base::Result<void>::failure("Could not write the preferences", settingsFile.string());
        return {};
    };
    ThermalWatch thermal;
    bool idleInhibited = false; // the screensaver is held off while the transport runs (plan §13.2 Power)
    loop.setFrameHook(
        [&]
        {
            if (const bool playing = engine->feed().playing; playing != idleInhibited)
            {
                idleInhibited = playing;
                platform.power().inhibitIdle(playing);
            }
            if (consoleOn)
                console.poll();
            const bool saving = document && document->saving();
            if (document)
                document->frame(static_cast<double>(base::os::monotonicNs()) / 1e6, false);
            if (saving && ! document->saving())
            {
                auto roots = samples.tracks().roots();
                roots.bundle = document->bundle();
                samples.tracks().setRoots(std::move(roots));
                samples.tracks().retryBundleLoads(bus.project(), base::kEngineRate);
            }
            const double nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
            if (unit && gui)
                if (const auto notice = thermal.poll(nowMs, [&] { return platform.sensors().socTemperatureC(); }))
                    gui->shell().showToast(*notice);
            const bool standbyRequested = standby.takeRequest();
            const bool menuRequested = std::exchange(exitToBootmenu, false);
            if (standbyRequested || menuRequested)
            {
                const bool byKey = std::exchange(standbyByKey, false);
                const bool force = std::exchange(standbyWithoutWrites, false);
                bool persistFailed = false;
                const auto persist = [&]()
                {
                    if (auto check = platform.storage().checkStandby(); ! check)
                        return check;
                    if (force)
                    {
                        if (document)
                            document->waitForSave();
                        return base::Result<void>{};
                    }
                    auto result = saveForHandoff();
                    persistFailed = ! result;
                    // The UI thread cannot consume a release event while it is saving. The reader still can.
                    if (result && byKey && standby.preservePanel())
                    {
                        const auto* panel = platform.panel();
                        if (! panel || ! panel->powerHeld())
                            return base::Result<void>::failure("POWER released during save");
                    }
                    return result;
                };
                const auto r = standbyRequested ? standby.prepare(persist, byKey) : saveForHandoff();
                if (r)
                {
                    if (! standbyRequested)
                        platform.storage().syncAll();
                    loop.quit();
                    return;
                }
                APP_LOG_WARN("app", "%s cancelled: %s (%s)", standbyRequested ? "standby" : "exit to boot menu",
                             r.error().message.c_str(), r.error().detail.c_str());
                if (gui && byKey && persistFailed)
                {
                    gui::MessageRequest message;
                    message.icon = gui::glyph::Kind::Caution;
                    message.title = "POWER";
                    message.lines = {"Could not save before switching off:", r.error().message,
                                     "Switch off anyway? Unsaved changes will be lost."};
                    message.buttons = {{"CANCEL", gui::ButtonStyle::Plain},
                                       {"SWITCH OFF", gui::ButtonStyle::Destructive}};
                    message.defaultButton = 0;
                    message.onResult = [&standby, &standbyWithoutWrites](int button)
                    {
                        if (button == 1)
                        {
                            standbyWithoutWrites = true;
                            standby.request();
                        }
                    };
                    gui->shell().showMessage(std::move(message));
                }
                else if (gui)
                    gui->shell().showToast(r.error().message);
                if (standbyRequested)
                    power.woke(nowMs); // AUTO STANDBY's four hours start again
            }
            // Controller ports first: their taps follow into this frame's MIDI settings.
            controllers.frame([&gui, &strip, nowMs](const hal::ControlEvent& e) {
                strip.observe(e);
                if (gui)
                    gui->control(e, nowMs);
            });
            if (keys != nullptr && keys->revision() != keysSaved)
            {
                keysSaved = keys->revision();
                utility.setText("keyboard.map", keys->save());
            }
            if (midi)
                midi->frame(nowMs);
            if (extAudio)
                extAudio->frame(nowMs);
            if (stretchRevision != utility.revision())
            {
                syncStretch();
                stretchRevision = utility.revision();
            }
            stretchBank.collect();
            utilitySync.frame();
            if (ethernet && ! networkOverride)
                ethernet->frame(utility, networkOverride);
            if (plugins)
            {
                const auto f = engine->feed();
                plugins->frame(static_cast<std::uint32_t>(static_cast<std::uint64_t>(nowMs)), f.scene, f.pendingScene);
            }
            if (! gui)
                engine->collect(); // the GUI's frame collects otherwise
            if (nowMs - volumesAtMs >= 2000.0)
            {
                volumesAtMs = nowMs;
                samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), &bus.project());
            }
            samples.frame();
            waveTables.frame(bus.project());
        });

    const auto result = loop.run();
    // The boot menu switches the unit off only on the receipt and exit status 76 (a signal since then: a plain quit).
    const bool powerOff = standby.ready() && result.signal == 0;
    if (powerOff && ! standby.preservePanel())
        platform.power().muteOutputs(true); // older launchers use a fixed, muted standby frame
    if (const auto shot = get(settings, "screenshot"); gui && ! shot.empty())
    {
        if (gui->writeScreenshot(shot))
            APP_LOG_INFO("gui", "screenshot %s", shot.c_str());
        else
            APP_LOG_WARN("gui", "screenshot %s: no frame or not writable", shot.c_str());
    }
    console.stop();
    crashContext = "shut-down";
    if (document)
        document->waitForSave(); // a SAVE in flight first (the GUI is still there for its completion)
    if (plugins && ! powerOff)
        plugins->save(true); // the changed plug-in states (knob turns still queued too), recorded before the autosave
    if (document)
    {
        if (! powerOff)
            document->shutdown();
        if (plugins)
            plugins->detach(*document); // the plug-in host goes before the document
    }

    if (auto* s = platform.strip())
        s->stop();
    if (idleInhibited)
        platform.power().inhibitIdle(false);
    const bool keepTimer = powerOff && standby.keepTimer();
    bool panelHandoffFailed = keepTimer;
    if (auto* panel = platform.panel())
    {
        if (keepTimer && standby.savePanel(panel->releaseForStandby()))
            panelHandoffFailed = false;
        else
            panel->stop();
    }
    if (panelHandoffFailed)
        APP_LOG_ERROR("app", "standby cancelled: could not hand off the running panel link");
    else if (keepTimer)
        APP_LOG_INFO("app", "standby: leaving the panel link running for Boot menu");
    if (audio)
    {
        audio->stop();
        const auto s = audio->stats();
        APP_LOG_INFO("audio", "stopped after %llu periods, %llu xruns", static_cast<unsigned long long>(s.periods),
                     static_cast<unsigned long long>(s.xruns));
    }
    filterCv.stop();
    audio.reset(); // the device is closed before the engine it called goes
    engine->stopDspHelper();
    engine->engine().setTrackTap(nullptr);
    ethernet.reset();
    engine->reportDspTiming();
    if (gui)
        gui->reportFrameStats();
    extAudio.reset(); // the master is stopped: the bridges can go, then the secondaries close
    if (engine)
        engine->sync().removeExchangeHook(pluginExchange);
    plugins.reset();  // nothing renders them now
    converter.reset();
    gui.reset();
    midi.reset(); // the port threads end before the engine's MIDI hub goes
    samples.detach();
    if (document)
        document->bus().setApplyHook({});
    else
        scratchBus->setApplyHook({});
    engine.reset();
    const char* why = result.signal != 0    ? "signal"
                      : result.windowClosed ? "window closed"
                      : panelHandoffFailed  ? "standby cancelled"
                      : powerOff            ? "standby"
                                            : "done";
    APP_LOG_INFO("app", "quit (%s) after %llu frames", why, static_cast<unsigned long long>(result.frames));
    platform.tuning().restore();
    log.drainRealtime();
    log.sync();
    if (panelHandoffFailed)
        return 1;
    return powerOff ? StandbyHandoff::kExitCode : 0;
}
} // namespace app
