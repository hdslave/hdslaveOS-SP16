// The host side of every instance: clap_host_t and the host extensions (plan §10.2): log, thread-check, params,
// state, latency, audio-ports, note-ports, tail, timer-support, preset-load, remote-controls, the screen host
// extension. Each callback checks the thread CLAP gives it and counts a plug-in calling on the wrong one.
#include "plugin/clap/HostImpl.h"

#include "base/Log.h"
#include "base/rt/RealtimeContract.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/ScreenExt.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/latency.h>
#include <clap/ext/log.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/remote-controls.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/ext/thread-check.h>
#include <clap/ext/timer-support.h>

#include <algorithm>
#include <cstring>

namespace plugin::clap
{
namespace
{
constexpr const char* kTag = "clap";
} // namespace

struct HostCallbacks
{
    static Instance* self(const clap_host_t* h) noexcept
    {
        return h != nullptr ? static_cast<Instance*>(h->host_data) : nullptr;
    }
    static void wrongThread(Instance& i, const char* what) noexcept
    {
        i.pluginViolations_.fetch_add(1, std::memory_order_relaxed);
        if (base::rt::isRealtimeThread())
            APP_RTLOG(kTag, "plug-in called %s on the wrong thread", what);
        else
            APP_LOG_WARN(kTag, "%s called %s on the wrong thread", i.info_.id.c_str(), what);
    }
    static Instance* main(const clap_host_t* h, const char* what) noexcept
    {
        Instance* i = self(h);
        if (i != nullptr && ! i->onMainThread())
            wrongThread(*i, what);
        return i;
    }

    // ---- clap_host ----
    static void requestRestart(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->restartRequested_.store(true, std::memory_order_release);
    }
    static void requestProcess(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->processRequested_.store(true, std::memory_order_release);
    }
    static void requestCallback(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->callbackRequested_.store(true, std::memory_order_release);
    }

    // ---- log ----
    static void log(const clap_host_t* h, clap_log_severity severity, const char* msg) noexcept
    {
        Instance* i = self(h);
        const char* id = i != nullptr ? i->info_.id.c_str() : "?";
        if (msg == nullptr)
            msg = "";
        if (base::rt::isRealtimeThread())
        {
            APP_RTLOG(kTag, "%s", msg);
            return;
        }
        switch (severity)
        {
            case CLAP_LOG_DEBUG: APP_LOG_DEBUG(kTag, "%s: %s", id, msg); break;
            case CLAP_LOG_INFO: APP_LOG_INFO(kTag, "%s: %s", id, msg); break;
            case CLAP_LOG_WARNING: APP_LOG_WARN(kTag, "%s: %s", id, msg); break;
            default: APP_LOG_ERROR(kTag, "%s: %s", id, msg); break;
        }
    }

    // ---- thread-check ----
    static bool isMain(const clap_host_t* h) noexcept
    {
        const Instance* i = self(h);
        return i != nullptr && i->onMainThread();
    }
    static bool isAudio(const clap_host_t* h) noexcept
    {
        const Instance* i = self(h);
        return i != nullptr && i->onAudioThread();
    }

    // ---- params ----
    static void paramsRescan(const clap_host_t* h, clap_param_rescan_flags flags) noexcept
    {
        if (auto* i = main(h, "params.rescan"))
        {
            i->rescanParams_.store(true, std::memory_order_release);
            if ((flags & (CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_ALL)) != 0)
                i->remoteChanged_.store(true, std::memory_order_release);
        }
    }
    static void paramsClear(const clap_host_t* h, clap_id id, clap_param_clear_flags flags) noexcept
    {
        if (auto* i = main(h, "params.clear"))
        {
            // The app has no persistent automation or modulation assignments to CLAP parameter IDs.
            if ((flags & CLAP_PARAM_CLEAR_ALL) == 0)
                return;
            i->rescanParams_.store(true, std::memory_order_release);
            i->remoteChanged_.store(true, std::memory_order_release);
            if (! i->editsPending())
                return;
            try
            {
                i->clearedParamIds_.push_back(id);
            }
            catch (...)
            {
                APP_LOG_ERROR("clap", "%s: could not clear a queued parameter edit", i->info_.id.c_str());
                return;
            }
            if (i->activated_)
                i->requestRestart();
        }
    }
    static void paramsRequestFlush(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->flushRequested_.store(true, std::memory_order_release);
    }

    // ---- state ----
    static void markDirty(const clap_host_t* h) noexcept
    {
        if (auto* i = main(h, "state.mark_dirty"))
            i->dirty_.store(true, std::memory_order_release);
    }

    // ---- latency ----
    static void latencyChanged(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->latencyChanged_.store(true, std::memory_order_release);
    }

    // ---- audio-ports ----
    static bool portsFlagSupported(const clap_host_t*, std::uint32_t) noexcept { return true; }
    static void portsRescan(const clap_host_t* h, std::uint32_t) noexcept
    {
        if (auto* i = main(h, "audio_ports.rescan"))
            i->restartRequested_.store(true, std::memory_order_release);
    }

    // ---- note-ports ----
    static std::uint32_t supportedDialects(const clap_host_t*) noexcept
    {
        return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    }
    static void notePortsRescan(const clap_host_t* h, std::uint32_t) noexcept
    {
        if (auto* i = main(h, "note_ports.rescan"))
            i->rescanNotePorts_.store(true, std::memory_order_release);
    }

    // ---- tail ----
    static void tailChanged(const clap_host_t* h) noexcept
    {
        if (auto* i = self(h))
            i->tailChanged_.store(true, std::memory_order_release);
    }

    // ---- timer-support ----
    static bool registerTimer(const clap_host_t* h, std::uint32_t periodMs, clap_id* id) noexcept
    {
        auto* i = main(h, "timer_support.register_timer");
        if (i == nullptr || id == nullptr)
            return false;
        *id = i->nextTimer_++;
        try
        {
            i->timers_.push_back({*id, std::max<std::uint32_t>(periodMs, 1), 0});
        }
        catch (...)
        {
            return false;
        }
        return true;
    }
    static bool unregisterTimer(const clap_host_t* h, clap_id id) noexcept
    {
        auto* i = main(h, "timer_support.unregister_timer");
        if (i == nullptr)
            return false;
        const auto n = i->timers_.size();
        std::erase_if(i->timers_, [id](const Instance::Timer& t) { return t.id == id; });
        return i->timers_.size() != n;
    }

    // ---- preset-load ----
    static void presetError(const clap_host_t* h, std::uint32_t, const char*, const char*, std::int32_t,
                            const char* msg) noexcept
    {
        if (auto* i = main(h, "preset_load.on_error"))
        {
            try
            {
                i->presetError_ = msg != nullptr ? msg : "the plug-in could not load the preset";
            }
            catch (...)
            {
            }
        }
    }
    static void presetLoaded(const clap_host_t* h, std::uint32_t, const char*, const char*) noexcept
    {
        if (auto* i = main(h, "preset_load.loaded"))
            i->presetLoaded_.store(true, std::memory_order_release);
    }

    // ---- remote-controls ----
    static void remoteChanged(const clap_host_t* h) noexcept
    {
        if (auto* i = main(h, "remote_controls.changed"))
            i->remoteChanged_.store(true, std::memory_order_release);
    }
    static void suggestPage(const clap_host_t* h, clap_id page) noexcept
    {
        if (auto* i = main(h, "remote_controls.suggest_page"))
        {
            i->suggestedPage_.store(page, std::memory_order_relaxed);
            i->pageSuggestionSerial_.fetch_add(1, std::memory_order_release);
        }
    }

    // ---- org.sixteen.screen-host/2 ----
    static void requestRedraw(const void* h) noexcept
    {
        if (auto* i = self(static_cast<const clap_host_t*>(h)))
            i->redraw_.store(true, std::memory_order_release);
    }

    static const void* extension(const clap_host_t*, const char* id) noexcept
    {
        static const clap_host_log_t kLog {&log};
        static const clap_host_thread_check_t kThreadCheck {&isMain, &isAudio};
        static const clap_host_params_t kParams {&paramsRescan, &paramsClear, &paramsRequestFlush};
        static const clap_host_state_t kState {&markDirty};
        static const clap_host_latency_t kLatency {&latencyChanged};
        static const clap_host_audio_ports_t kPorts {&portsFlagSupported, &portsRescan};
        static const clap_host_note_ports_t kNotePorts {&supportedDialects, &notePortsRescan};
        static const clap_host_tail_t kTail {&tailChanged};
        static const clap_host_timer_support_t kTimers {&registerTimer, &unregisterTimer};
        static const clap_host_preset_load_t kPresets {&presetError, &presetLoaded};
        static const clap_host_remote_controls_t kRemote {&remoteChanged, &suggestPage};
        static const sixteen_host_screen_t kScreen {sizeof(sixteen_host_screen_t), SIXTEEN_SCREEN_VERSION,
                                                    &requestRedraw};
        if (id == nullptr)
            return nullptr;
        const auto is = [id](const char* x) { return std::strcmp(id, x) == 0; };
        if (is(CLAP_EXT_LOG))
            return &kLog;
        if (is(CLAP_EXT_THREAD_CHECK))
            return &kThreadCheck;
        if (is(CLAP_EXT_PARAMS))
            return &kParams;
        if (is(CLAP_EXT_STATE))
            return &kState;
        if (is(CLAP_EXT_LATENCY))
            return &kLatency;
        if (is(CLAP_EXT_AUDIO_PORTS))
            return &kPorts;
        if (is(CLAP_EXT_NOTE_PORTS))
            return &kNotePorts;
        if (is(CLAP_EXT_TAIL))
            return &kTail;
        if (is(CLAP_EXT_TIMER_SUPPORT))
            return &kTimers;
        if (is(CLAP_EXT_PRESET_LOAD) || is(CLAP_EXT_PRESET_LOAD_COMPAT))
            return &kPresets;
        if (is(CLAP_EXT_REMOTE_CONTROLS) || is(CLAP_EXT_REMOTE_CONTROLS_COMPAT))
            return &kRemote;
        if (is(SIXTEEN_EXT_SCREEN_HOST))
            return &kScreen;
        return nullptr;
    }
};

void initHost(clap_host_t& host, Instance& owner, const HostInfo& info) noexcept
{
    host.clap_version = CLAP_VERSION;
    host.host_data = &owner;
    host.name = info.name.c_str();
    host.vendor = info.vendor.c_str();
    host.url = info.url.c_str();
    host.version = info.version.c_str();
    host.get_extension = &HostCallbacks::extension;
    host.request_restart = &HostCallbacks::requestRestart;
    host.request_process = &HostCallbacks::requestProcess;
    host.request_callback = &HostCallbacks::requestCallback;
}
} // namespace plugin::clap
