#include "app/Document.h"

#include "base/Log.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/universal/Universal.h"

#include <system_error>

namespace app
{
namespace fs = std::filesystem;
namespace store = services::store;

namespace
{
// A save into a bundle that was not there before it, failed: what the before-save hook wrote into it (the plug-in
// states) goes too, so no folder is left that looks like a project.
bool fresh(const fs::path& bundle)
{
    std::error_code ec;
    return ! fs::exists(bundle, ec) && ! ec;
}
void dropFresh(bool wasFresh, const fs::path& bundle)
{
    std::error_code ec;
    if (wasFresh)
        fs::remove_all(bundle, ec);
}
// Every open goes through UNIVERSAL PROJECT LOADING (services/universal): a part another app wrote (freesp16,
// LiveSP16) is read by that app's rules, and a project of this app's is read as it is. What was converted goes to the
// log; the next save writes it as this app's.
base::Result<store::OpenedProject> openAny(const fs::path& bundle)
{
    services::universal::OpenAdapter adapter(services::universal::appOfFolder(bundle));
    auto opened = store::openBundle(bundle, {.adapter = &adapter});
    if (opened && adapter.report().converted())
        APP_LOG_INFO("doc", "%s: %s", bundle.filename().string().c_str(), adapter.report().summary().c_str());
    return opened;
}
// A standby's failed write: `what` for the screen, the cause for the log.
base::Result<void> standbyFailure(const char* what, const base::Error& e)
{
    return base::Result<void>::failure(what, e.detail.empty() ? e.message : e.message + ": " + e.detail);
}
} // namespace

Document::Document(Config config)
    : config_(std::move(config)), resume_({systemDir(), systemDir() / "autosave"}),
      autosave_(bus_, {.folder = systemDir() / "autosave",
                       .idleIntervalMs = config_.autosaveIdleMs,
                       .threads = config_.threads})
{
    autosave_.setEnabled(config_.autosave);
    autosave_.onWritten = [](const base::Result<void>& r)
    {
        if (r)
            APP_LOG_DEBUG("doc", "autosaved");
    };
}

Document::~Document() = default;

void Document::target(fs::path bundle)
{
    bundle_ = std::move(bundle);
    name_ = bundle_.empty() ? std::string("Untitled") : bundle_.stem().string();
    autosave_.setTarget(name_, bundle_);
}

std::vector<std::string> Document::start(double nowMs)
{
    std::vector<std::string> log;
    startedMs_ = nowMs;
    std::error_code ec;
    fs::create_directories(projectsDir(), ec);
    store::AtomicWriter::recoverLeftovers(projectsDir()); // a save the last session did not finish
    const auto d = resume_.atStartup(config_.resume);
    if (! d.message.empty())
        log.push_back(d.message);
    if (d.kind != store::StartupDecision::Kind::Resume)
    {
        newProject();
        settled_ = true;
        log.push_back("new project");
        return log;
    }
    if (auto r = resume_.beginLoad(); ! r)
        log.push_back(r.error().message);
    auto opened = openAny(d.source);
    resume_.endLoad(opened.ok());
    if (! opened)
    {
        resume_.setAside();
        newProject();
        settled_ = true;
        log.push_back("the last project did not open (" + opened.error().message + "): new project");
        return log;
    }
    readOnly_ = opened.value().readOnly;
    target(d.identity); // the project change synchronously loads $Bundle samples
    bus_.replaceProject(std::move(opened.value().project));
    selection_ = d.selection;
    log.push_back("resumed " + (d.identity.empty() ? name_ : d.identity.string()));
    if (d.identity.empty())
        bus_.markModified(edit::DirtyChunks::all());
    for (const auto& w : opened.value().report.warnings)
        log.push_back(w);
    if (d.newerAutosave)
        if (auto copy = openAny(*d.newerAutosave); copy.ok())
        {
            bus_.replaceProject(std::move(copy.value().project));
            bus_.markModified(edit::DirtyChunks::all());
            log.push_back("restored the unsaved changes of the last session (autosave)");
        }
    return log;
}

void Document::frame(double nowMs, bool playing)
{
    bus_.flush();
    if (! fileEditInProgress_)
        autosave_.tick(nowMs, playing);
    if (! settled_ && nowMs - startedMs_ >= store::Resume::kSettleMs)
    {
        resume_.settle();
        settled_ = true;
    }
}

void Document::newProject()
{
    readOnly_ = false;
    selection_ = {};
    target({});
    bus_.replaceProject(nullptr);
}

base::Result<void> Document::open(const fs::path& bundle)
{
    auto opened = openAny(bundle);
    if (! opened)
        return base::Result<void>::failure(opened.error().message, opened.error().detail);
    readOnly_ = opened.value().readOnly;
    target(bundle);
    bus_.replaceProject(std::move(opened.value().project));
    selection_ = {};
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::save()
{
    if (readOnly_)
        return base::Result<void>::failure("This project is read-only (saved by a newer freesp16)");
    auto path = bundle_;
    if (path.empty())
    {
        path = projectsDir() / (name_ + ".sixteen");
        for (int n = 2; fs::exists(path); ++n)
            path = projectsDir() / (name_ + " " + std::to_string(n) + ".sixteen");
    }
    const bool first = fresh(path);
    if (beforeSave_)
        if (auto r = beforeSave_(path); ! r)
        {
            dropFresh(first, path);
            return r; // the project would name what is not there: nothing written, still to save
        }
    bus_.flush();
    const auto chunks = bus_.takeDirtyChunks();
    store::SaveOptions options;
    options.dirty = {chunks.project, chunks.scenes};
    if (auto r = store::saveBundle(bus_.project(), path, options); ! r)
    {
        bus_.markModified(chunks); // still to write
        dropFresh(first, path);
        return r;
    }
    if (bundle_.empty())
        target(path);
    bus_.checkpoint();
    autosave_.onSaved();
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::saveAs(const fs::path& bundle)
{
    if (readOnly_)
        return base::Result<void>::failure("This project is read-only (saved by a newer freesp16)");
    const bool first = fresh(bundle);
    if (beforeSave_)
        if (auto r = beforeSave_(bundle); ! r) // while bundle() is still the open file
        {
            dropFresh(first, bundle);
            return r;
        }
    bus_.flush();
    const auto chunks = bus_.takeDirtyChunks();
    store::SaveOptions options;
    if (bundle_.lexically_normal() != bundle.lexically_normal())
        options.copyAssetsFrom = bundle_;
    if (auto r = store::saveBundle(bus_.project(), bundle, options); ! r) // every chunk: a new file
    {
        bus_.markModified(chunks);
        dropFresh(first, bundle);
        return r;
    }
    target(bundle);
    bus_.checkpoint();
    autosave_.onSaved();
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::create(const fs::path& bundle)
{
    newProject();
    return saveAs(bundle);
}

void Document::moved(const fs::path& bundle)
{
    target(bundle);
    (void) resume_.markLoaded(bundle_, selection_);
}

void Document::shutdown()
{
    if (bus_.dirty())
    {
        bus_.flush();
        if (auto r = autosave_.writeBlocking(); ! r)
            APP_LOG_ERROR("doc", "autosave at shutdown: %s", r.error().message.c_str());
        else
            APP_LOG_INFO("doc", "unsaved changes kept in %s", autosave_.file().string().c_str());
    }
    if (auto r = resume_.updateSelection(selection_); ! r)
        APP_LOG_WARN("doc", "resume state at shutdown: %s", r.error().message.c_str());
    resume_.settle(); // a clean exit is not an early one
}

void Document::setFileEditInProgress(bool active)
{
    if (active)
        autosave_.waitForWrite();
    else
        autosave_.refreshBase();
    fileEditInProgress_ = active;
}

base::Result<void> Document::prepareStandby()
{
    if (fileEditInProgress_)
        return base::Result<void>::failure("A file operation is still in progress");
    bus_.flush();
    if (bus_.dirty())
        if (auto r = autosave_.writeBlocking(); ! r)
            return standbyFailure("Could not write the unsaved changes", r.error());
    if (auto r = resume_.saveForStandby(bundle_, selection_, bus_.dirty()); ! r)
        return standbyFailure("Could not write the resume state", r.error());
    return {};
}

std::string Document::describe() const
{
    return name_ + (bundle_.empty() ? std::string(" (never saved)") : " at " + bundle_.string()) +
           (bus_.dirty() ? ", unsaved changes" : ", saved") + (readOnly_ ? ", read-only" : "") + ", undo " +
           std::to_string(bus_.history().undoDepth()) + "\n";
}
} // namespace app
