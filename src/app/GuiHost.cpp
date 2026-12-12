#include "app/GuiHost.h"
#include "params/Params.h"

#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "gui/popups/InputSourcesView.h"
#include "app/views/Areas.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/render/GlesRenderer.h"
#include "gui/screens/Screens.h"
#include "hal/Platform.h"
#include "model/MuteLayers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace app
{
// The renderer's pixels: an offscreen canvas-sized buffer (persistent, so damage tracking holds), copied centred into
// the surface's back buffer at present.
class GuiHost::Presenter final : public gui::PixelPresenter
{
public:
    Presenter(int w, int h) : w_(w), h_(h), px_(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u) {}
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::uint32_t* pixels() noexcept override { return px_.data(); }
    int stridePixels() const noexcept override { return w_; }
    bool present() override { return blit(); }
    bool presentRects(std::span<const gui::IRect> rects) override
    {
        if (surface_ == nullptr || ! surface_->keepsBackBuffer())
            return blit();
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888 ||
            fb->size != hal::Size{w_, h_})
            return blit(); // a full copy fills the letterbox as well
        std::array<hal::Rect, gui::DamageTracker::kMaxRects> damage{};
        std::size_t count = 0;
        for (const auto& r : rects)
        {
            for (int y = r.y0; y < r.y1; ++y)
            {
                auto* row = static_cast<std::uint8_t*>(fb->pixels) + static_cast<std::ptrdiff_t>(y) * fb->strideBytes;
                std::memcpy(row + r.x0 * sizeof(std::uint32_t), px_.data() + static_cast<std::size_t>(y) * w_ + r.x0,
                            static_cast<std::size_t>(r.x1 - r.x0) * sizeof(std::uint32_t));
            }
            damage[count++] = {r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0};
        }
        surface_->present({damage.data(), count});
        return true;
    }
    std::string describe() const override { return "offscreen canvas → surface"; }
    void setSurface(hal::RenderSurface* s) noexcept { surface_ = s; }
    const std::vector<std::uint32_t>& canvas() const noexcept { return px_; }

private:
    bool blit()
    {
        if (surface_ == nullptr)
            return false;
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888)
            return false;
        const int W = fb->size.width, H = fb->size.height;
        const int ox = (W - w_) / 2, oy = (H - h_) / 2;
        const std::uint32_t bg = px_.empty() ? 0u : px_[0]; // the canvas background fills the letterbox
        for (int y = 0; y < H; ++y)
        {
            auto* row = static_cast<std::uint32_t*>(
                static_cast<void*>(static_cast<std::uint8_t*>(fb->pixels) + static_cast<std::ptrdiff_t>(y) * fb->strideBytes));
            const int sy = y - oy;
            if (sy < 0 || sy >= h_)
            {
                std::fill(row, row + W, bg);
                continue;
            }
            const int x0 = std::max(0, ox), x1 = std::min(W, ox + w_);
            std::fill(row, row + x0, bg);
            if (x1 > x0)
                std::memcpy(row + x0, px_.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(w_) + (x0 - ox),
                            sizeof(std::uint32_t) * static_cast<std::size_t>(x1 - x0));
            std::fill(row + std::max(x1, x0), row + W, bg);
        }
        surface_->present({});
        return true;
    }
    int w_, h_;
    std::vector<std::uint32_t> px_;
    hal::RenderSurface* surface_ = nullptr;
};

GuiHost::GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile,
                 AppContext context)
    : bus_(bus), engine_(engine), atlasDir_(std::move(atlasDir)), settings_(std::move(settingsFile)),
      context_(context), values_(bus, &pattern_)
{
    context_.bus = &bus;
    context_.engine = engine;
    if (const auto* display = context_.platform != nullptr ? context_.platform->display() : nullptr)
    {
        refreshHz_ = display->mode().refreshHz;
        textScrollCadence_ = gui::TextScrollCadence(refreshHz_);
    }
    if (context_.settings == nullptr) // the application's (shared with its subsystems), else the GUI's own
        context_.settings = &settings_;
    context_.settings->attachProject(&bus);
    values_.setFallback(&router_.values()); // the areas' keys (UiRouter::addValues), then the UTILITY settings
    router_.setValuesFallback(context_.settings);
    gui::screens::registerAll(screens_, bodies_);
    gui::screens::registerPopups(popups_);
    gui::ShellConfig cfg;
    cfg.popups = &popups_;
    cfg.screens = &screens_;
    cfg.bodies = &bodies_;
    cfg.values = &values_;
    cfg.measure = [this](gui::TextStyleId s, std::string_view t) {
        // Canvas lpx: the atlas measures surface pixels at its scale. Before the atlas exists: a rough width.
        return atlas_.loaded() ? atlas_.measure(s, t) / atlas_.scale() : 9.0f * static_cast<float>(t.size());
    };
    cfg.log = [](const std::string& line) { APP_LOG_DEBUG("gui", "%s", line.c_str()); };
    cfg.commands = [this](const gui::UiCommand& c) {
        if (router_.command(c))
            return true;
        if (! router_.hasCommand(c.id))
            APP_LOG_INFO("gui", "command %.*s (%d, %d, %d): not implemented yet", static_cast<int>(c.id.size()),
                         c.id.data(), c.a, c.b, c.c);
        return false;
    };
    cfg.views = [this](std::string_view name) { return router_.view(name); };
    shell_ = std::make_unique<gui::Shell>(std::move(cfg));
    context_.host = shell_.get();
    if (context_.plugins != nullptr)
        values_.setTrackTypeGuard([this](int scene, int track) {
            const auto& current =
                bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
            if (current.plugin.id.empty())
                return true;
            const auto allowed = context_.plugins->checkSelection(scene, false);
            if (! allowed)
                shell_->showToast(allowed.error().message);
            return static_cast<bool>(allowed);
        });
    surface_ = std::make_unique<SurfaceHost>(*shell_, bus, engine, context_.settings, context_.platform, context_.document);
    context_.stripMode = [this](int mode)
    {
        auto& performer = surface_->performer();
        performer.setStripMode(mode);
        auto& ui = shell_->state();
        ui.stripMode = performer.stripMode();
        ui.stripHold = performer.stripHold();
        ui.stripScratch = performer.stripScratch();
    };
    surface_->exitToBootmenu = context_.exitToBootmenu;
    context_.motionGesture = [this](std::string_view key, base::Scope scope, double value)
    {
        if (const auto* p = params::find(key); p && p->has(params::kStripTarget))
            context_.rememberStrip(std::string(key));
        surface_->motionGesture(key, scope, value);
    };
    values_.motionGesture = context_.motionGesture;
    values_.muteMemory = [this] {
        return model::mutes::memoryOf(static_cast<int>(std::lround(context_.settings->get("seq.muteMemory", 0))));
    };
    context_.motionMoving = [this](int scene, int pattern, int track, std::string_view key) {
        return surface_->recorder().moving(scene, pattern, track, key);
    };
    values_.motionMoving = context_.motionMoving;
    values_.motionTaken = [this](int scene, int pattern, int track, std::string_view key) {
        return surface_->recorder().takenOver(scene, pattern, track, key);
    };
    registerAreas(router_, context_);
}

GuiHost::~GuiHost() = default;

bool GuiHost::admit(const hal::ControlEvent& e, double nowMs)
{
    if (context_.power == nullptr)
        return true;
    using K = hal::ControlEvent::Kind;
    if (e.kind == K::Touch)
    {
        if (e.value == gui::touch::kDown)
        {
            swallowTouch_ = ! context_.power->operation(nowMs);
            return ! swallowTouch_;
        }
        if (swallowTouch_) // the rest of the touch that woke the screen
        {
            if (e.value == gui::touch::kUp)
                swallowTouch_ = false;
            return false;
        }
        return true;
    }
    if (e.kind == K::Release)
    {
        if (e.control == swallowControl_)
        {
            swallowControl_ = hal::Control::Count;
            return false; // the release of the press that woke the screen
        }
        return true;
    }
    if (e.kind == K::Pressure)
        return e.control != swallowControl_;
    if (! context_.power->operation(nowMs))
    {
        if (e.kind == K::Press)
            swallowControl_ = e.control;
        return false; // the operation that ends the screen saver does nothing else (manual p.43)
    }
    return true;
}

void GuiHost::control(const hal::ControlEvent& e, double nowMs)
{
    if (! admit(e, nowMs))
        return;
    surface_->control(e, nowMs); // the physical UI decides what reaches the engine and the shell
}

void GuiHost::touch(const hal::TouchEvent& t, double nowMs)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = t.kind == hal::TouchEvent::Kind::Down ? gui::touch::kDown
              : t.kind == hal::TouchEvent::Kind::Move ? gui::touch::kDrag
                                                      : gui::touch::kUp;
    e.x = static_cast<std::int16_t>(t.x);
    e.y = static_cast<std::int16_t>(t.y);
    e.timeNs = t.timeNs;
    e.source = hal::kSourceVirtual;
    if (! admit(e, nowMs))
        return;
    surface_->control(e, nowMs); // update direct-pad capture as soon as a touch opens or closes an editor
}

bool GuiHost::ensureRenderer(hal::RenderSurface& surface, std::string& error)
{
    if (renderer_ && surface.size() == surfaceSize_)
        return true;
    surfaceSize_ = surface.size();
    // The largest canvas scale with an offline atlas that fits the surface.
    const float scale = surfaceSize_.width >= 1280 && surfaceSize_.height >= 768 ? 1.0f : 0.625f;
    if (! atlas_.loaded() || atlas_.scale() != scale)
        if (! atlas_.loadFrom(atlasDir_, scale, error))
            return false;
    canvasW_ = static_cast<int>(1280 * scale + 0.5f); // lint-ok: the canvas size
    canvasH_ = static_cast<int>(768 * scale + 0.5f);  // lint-ok: the canvas size
    if (surface.backend() == hal::RenderBackend::Gles2)
    {
        presenter_ = nullptr;
        renderer_ = gui::makeGlesRenderer(surface, atlas_, error);
        if (! renderer_)
            return false;
        APP_LOG_INFO("gui", "%s", renderer_->describe().c_str());
        return true;
    }
    auto presenter = std::make_unique<Presenter>(canvasW_, canvasH_);
    presenter_ = presenter.get();
    renderer_ = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas_), std::move(presenter), &atlas_);
    if (! renderer_)
    {
        error = "no software renderer";
        return false;
    }
    renderer_->setDamageTracking(false); // enabled for small text updates in frame()
    APP_LOG_INFO("gui", "canvas %d x %d (atlas %.3f) in a %d x %d surface", canvasW_, canvasH_,
                 static_cast<double>(scale), surfaceSize_.width, surfaceSize_.height);
    return true;
}

bool GuiHost::frame(hal::RenderSurface& surface, double nowMs)
{
    // Diagnostics: the frame's start, and whether the tick before drew (an interval only between consecutive frames).
    const std::int64_t startNs = frameStats_ ? base::os::monotonicNs() : 0;
    const bool tickBeforeDrew = lastTickDrew_;
    lastTickDrew_ = false;
    auto& state = shell_->state();
    const bool wasPlaying = state.playing;
    engine::UiFeed feed {};
    const bool live = engine_ != nullptr;
    if (live)
    {
        engine_->collect();
        feed = engine_->feed();
        supplyFeeds(shell_->feeds(), feed);
        shell_->feeds().pollMidi(nowMs);
    }
    const auto* plugins = context_.plugins;
    const auto pluginScan = plugins != nullptr ? plugins->scanGeneration() : 0;
    fillUiState(state, bus_.project(), live ? &feed : nullptr,
                static_cast<const gui::popups::InputSourcesView*>(router_.view(gui::popups::kInputSourcesView)),
                plugins != nullptr ? plugins->scanner() : nullptr);
    pattern_ = state.pattern - 1;
    for (int t = 0; t < base::kTracks; ++t) // a tile's M badge: REC colour while a move records, dim while taken over
        if (auto& s = state.tracks[static_cast<std::size_t>(t)]; s.motion != 0)
        {
            const auto& rec = surface_->recorder();
            s.motion = rec.moving(state.scene - 1, pattern_, t, {})     ? 3
                       : rec.takenOver(state.scene - 1, pattern_, t, {}) ? 4
                                                                         : s.motion;
        }
    const bool input = surface_->frame(nowMs, live ? &feed : nullptr);
    router_.frame(nowMs);
    if (context_.power != nullptr)
        context_.power->frame(nowMs, live ? &feed : nullptr);
    // SCREEN SAVER: one dark frame, then nothing until an operation wakes the screen (redrawn in full).
    const bool blank = context_.power != nullptr && context_.power->dimmed();
    if (blank && blanked_)
        return false;
    const bool unblank = ! blank && blanked_;
    const bool moving = live && (feed.playing || wasPlaying); // draw the frame that clears playback
    // Count opportunities before the dirty check. A delayed UI loop cannot skip pixels to catch up.
    const auto scrollTick = textScrollCadence_.atFrame(visibleFrame_);
    if (! blank)
        ++visibleFrame_;
    // A completed scan can resolve a HOME plug-in name while the display is idle.
    if (! blank && ! unblank && pluginScan == drawnPluginScan_ && ! shell_->dirty(nowMs, scrollTick) && ! moving &&
        ! input && drawn_ > 0)
        return false;
    std::string error;
    if (! ensureRenderer(surface, error))
    {
        if (! atlasFailed_)
            APP_LOG_ERROR("gui", "renderer: %s", error.c_str());
        atlasFailed_ = true;
        return false;
    }
    dl_.clear();
    if (blank)
        dl_.fill({0, 0, 1280, 768}, 0xFF000000u); // lint-ok: the canvas
    else
        shell_->frame(dl_, nowMs, atlas_.scale(), scrollTick);
    if (unblank)
        renderer_->invalidate();
    blanked_ = blank;
    if (presenter_ != nullptr)
    {
        presenter_->setSurface(&surface);
        renderer_->setDamageTracking(dl_.scrollingText());
    }
    const std::int64_t renderNs = frameStats_ ? base::os::monotonicNs() : 0;
    gui::FrameTiming timing;
    renderer_->render(dl_, timing);
    if (! blank)
        drawnPluginScan_ = pluginScan;
    ++drawn_;
    if (frameStats_)
    {
        FrameSample sample;
        sample.intervalNs = tickBeforeDrew ? static_cast<std::int64_t>(std::llround((nowMs - lastDrawnMs_) * 1e6)) : -1;
        sample.buildNs = renderNs - startNs;
        sample.totalNs = base::os::monotonicNs() - startNs;
        sample.screenPixels = static_cast<long>(renderer_->width()) * renderer_->height();
        frameStats_->add(sample, timing);
    }
    lastTickDrew_ = true;
    lastDrawnMs_ = nowMs;
    return true;
}

void GuiHost::setFrameDiagnostics(bool on)
{
    if (on && ! frameStats_)
        frameStats_ = std::make_unique<FrameStats>(refreshHz_);
    else if (! on)
        frameStats_.reset();
}

void GuiHost::reportFrameStats() const
{
    if (! frameStats_)
        return;
    const auto renderer = renderer_ ? renderer_->name() : std::string_view("none");
    for (const auto& line : frameStats_->summary(renderer))
        APP_LOG_INFO("gui", "%s", line.c_str());
}

bool GuiHost::canIdle() const noexcept
{
    return ! surface_->lampsAnimating() && (blanked_ || ! shell_->textScrollPending());
}

bool GuiHost::writeScreenshot(const std::string& path) const // rt-ok: message thread, on request
{
    if (! renderer_ || drawn_ == 0)
        return false;
    // Soft: the canvas; GLES2: the whole surface, read back from the GPU.
    std::vector<std::uint32_t> gpu;
    int w = canvasW_, h = canvasH_;
    const std::vector<std::uint32_t>* px = nullptr;
    if (presenter_ != nullptr)
        px = &presenter_->canvas();
    else
    {
        if (! renderer_->readPixels(gpu))
            return false;
        w = renderer_->width();
        h = renderer_->height();
        px = &gpu;
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t c = (*px)[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<unsigned char>(c >> 16);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<unsigned char>(c >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<unsigned char>(c);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    return std::fclose(f) == 0 && ok;
}
} // namespace app
