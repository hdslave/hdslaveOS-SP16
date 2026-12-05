#include "domain/LibraryFiles.h"

#include "base/os/File.h"
#include "domain/Projects.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"
#include "services/library/FileOps.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>

namespace domain::libraryFiles
{
namespace
{
namespace lib = services::library;
namespace sp = services::interop::sp16;
namespace store = services::store;
using base::Result;

constexpr std::string_view kTrash = ".hdslave-trash";
constexpr std::string_view kOrigin = "original-path";
constexpr std::string_view kData = "file";

fs::path normalized(const fs::path& p)
{
    std::error_code ec;
    auto canonical = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : canonical;
}

std::string_view sidecar(const fs::path& p)
{
    if (projects::extensionIs(p, ".prj"))
        return sp::kProjectSidecarSuffix;
    if (lib::isAudioFileName(p.filename().string()))
        return ".dat";
    return {};
}

fs::path pairOf(const fs::path& p, std::string_view suffix) { return p.string() + std::string(suffix); }

Result<void> removePair(const fs::path& p)
{
    std::error_code ec;
    if (! fs::remove(p, ec) || ec)
        return Result<void>::failure("Could not remove " + p.filename().string(), ec.message());
    if (const auto suffix = sidecar(p); ! suffix.empty())
    {
        const auto extra = pairOf(p, suffix);
        std::error_code statusError;
        if (fs::is_regular_file(fs::symlink_status(extra, statusError)))
            fs::remove(extra, ec);
        if (ec)
            return Result<void>::failure("The file moved but its old sidecar could not be removed", ec.message());
    }
    return base::os::syncDirectory(p.parent_path().string());
}

using Paths = std::set<fs::path>;
void add(Paths& paths, std::span<const model::SampleRef> refs, const lib::SampleRoots& roots)
{
    for (const auto& ref : refs)
        if (const auto path = lib::resolveSamplePath(ref.path, roots))
            paths.insert(normalized(*path));
}

Result<std::vector<fs::path>> nativeProjects(const fs::path& dir)
{
    std::vector<fs::path> out;
    std::error_code ec;
    if (! fs::exists(dir, ec) && ! ec)
        return out;
    for (auto it = fs::directory_iterator(dir, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
        if (projects::extensionIs(it->path(), projects::kExtension) && fs::is_directory(it->symlink_status(ec)))
            out.push_back(it->path());
    if (ec)
        return Result<std::vector<fs::path>>::failure("Could not inspect the Projects folder", ec.message());
    std::sort(out.begin(), out.end());
    return out;
}

Result<std::vector<fs::path>> savedProjects(const Catalog& c)
{
    auto dirs = c.nativeRoots;
    dirs.push_back(c.projects);
    Paths paths;
    for (const auto& dir : dirs)
    {
        const auto files = nativeProjects(dir);
        if (! files)
            return files.error();
        for (const auto& file : files.value())
            paths.insert(normalized(file));
    }
    std::error_code ec;
    if (! c.roots.bundle.empty() && fs::is_directory(c.roots.bundle, ec))
        paths.insert(normalized(c.roots.bundle));
    else if (ec && ec != std::errc::no_such_file_or_directory)
        return Result<std::vector<fs::path>>::failure("Could not inspect the open project's bundle", ec.message());
    return std::vector<fs::path>(paths.begin(), paths.end());
}

Result<std::vector<fs::path>> stockProjects(const Catalog& c)
{
    Paths unique;
    for (const auto& root : c.stockRoots)
    {
        const auto files = sp::findStockProjects(root);
        if (! files)
            return files.error();
        if (files.value().truncated)
            return Result<std::vector<fs::path>>::failure("Too many stock project folders to verify sample references");
        for (const auto& file : files.value().projects)
        {
            const auto withinBundle = std::any_of(file.begin(), file.end(), [](const auto& component) {
                return projects::extensionIs(component, projects::kExtension);
            });
            if (! withinBundle)
                unique.insert(file);
        }
    }
    return std::vector<fs::path>(unique.begin(), unique.end());
}

using Recovery = std::pair<fs::path, fs::path>; // recovery bundle, original bundle

Result<std::vector<Recovery>> recoverableProjects(const Catalog& catalog)
{
    auto paths = nativeProjects(catalog.roots.library / "System" / "autosave");
    if (! paths)
        return paths.error();
    std::vector<Recovery> copies;
    for (const auto& path : paths.value())
        if (const auto header = store::Autosave::readHeader(path);
            header && header->base == store::Autosave::stampOf(header->project))
            copies.emplace_back(path, header->project);
    return copies;
}

Result<store::OpenedProject> openNative(const fs::path& p)
{
    auto r = store::openBundle(p, {.threads = 1});
    if (! r || ! r.value().report.warnings.empty())
        return Result<store::OpenedProject>::failure("Could not check sample references in " + p.filename().string());
    return r;
}

void stockUrls(const sp::Node& node, std::set<std::string>& urls)
{
    if (node.type == "PlaybackData")
    {
        if (const auto* url = node.prop("audioSourceUrl"); url != nullptr && url->t == sp::Var::T::String &&
            ! url->s.empty())
            urls.insert(url->s);
    }
    if (node.type == "P")
    {
        const auto* key = node.prop("k");
        const auto* url = node.prop("v");
        if (key != nullptr && key->t == sp::Var::T::String && key->s == "audioSourceUrl" &&
            url != nullptr && url->t == sp::Var::T::String && ! url->s.empty())
            urls.insert(url->s);
    }
    for (const auto& child : node.children)
        stockUrls(child, urls);
}

Result<Paths> stockSamples(const fs::path& p)
{
    auto b = base::os::readFile(p.string(), sp::kMaxPrjBytes);
    if (! b)
        return b.error();
    auto tree = sp::readContainer(b.value());
    if (! tree)
        return Result<Paths>::failure("Could not check stock references in " + p.filename().string());
    std::set<std::string> urls;
    stockUrls(tree.value(), urls);
    const auto sidecarFile = pairOf(p, sp::kProjectSidecarSuffix);
    std::error_code ec;
    const auto status = fs::symlink_status(sidecarFile, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return Result<Paths>::failure("Could not check the sidecar for " + p.filename().string(), ec.message());
    if (fs::is_regular_file(status))
    {
        auto extra = base::os::readFile(sidecarFile.string(), sp::kMaxProjectSidecarBytes);
        if (! extra)
            return extra.error();
        if (sp::hasContainerMagic(extra.value()))
        {
            auto sidecarTree = sp::readContainer(extra.value(), {.maxChildren = sp::kTristanSidecarMaxChildren});
            if (! sidecarTree)
                return Result<Paths>::failure("Could not check stock sidecar references in " + p.filename().string());
            if (sidecarTree.value().type == "Sp16xSidecar")
                stockUrls(sidecarTree.value(), urls);
        }
    }
    sp::StockDiskOptions options;
    options.diskRoot = sp::inferDiskRoot(p);
    options.searchByName = false;
    sp::StockDisk disk(std::move(options));
    sp::MigrationReport report;
    Paths used;
    // Protect paths named by extensions, including ones this app does not play.
    for (const auto& url : urls)
        if (const auto sample = disk.locate(url, report))
            used.insert(normalized(sample->file));
    return used;
}

bool contains(const Paths& paths, std::span<const Change> changes)
{
    return std::any_of(changes.begin(), changes.end(), [&](const auto& change) {
        return paths.contains(normalized(change.source));
    });
}

bool safeOrigin(const fs::path& root, const fs::path& path)
{
    const auto relative = normalized(path).lexically_relative(normalized(root));
    return lib::safeRelativePath(relative.generic_string()) && *relative.begin() != kTrash;
}
} // namespace

bool reachableDrivePath(const fs::path& root, const fs::path& path)
{
    if (root.empty() || ! root.is_absolute() || root == root.root_path())
        return false;
    const auto relative = path.lexically_relative(root);
    if (path != root && ! lib::safeRelativePath(relative.generic_string()))
        return false;
    std::error_code ec;
    const auto resolvedRoot = fs::canonical(root, ec);
    if (ec)
        return false;
    const auto resolved = fs::weakly_canonical(path, ec);
    // Reject links below the browse root, including a link to another folder on the same drive.
    return ! ec && resolved == (path == root ? resolvedRoot : resolvedRoot / relative);
}

Protection driveProtection(const fs::path& root, DriveKind kind, const fs::path& path, const fs::path& source)
{
    const auto relative = path.lexically_relative(root);
    if (root.empty() || root == root.root_path() || relative.empty())
        return {WriteLock::Tree, "Outside the drive"};
    if (relative == ".")
        return {WriteLock::Item, "Top of this location"};
    if (! lib::safeRelativePath(relative.generic_string()))
        return {WriteLock::Tree, "Outside the drive"};
    const auto lower = [](const fs::path& part) {
        auto name = part.string();
        for (auto& c : name)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        return name;
    };
    auto it = relative.begin();
    const auto first = lower(*it++);
    const bool sampler = first == "pioneer dj sampler" || first == "toraiz";
    if (first.starts_with('.'))
        return {WriteLock::Tree, "Hidden application or drive data"};
    if (kind == DriveKind::Library || sampler)
    {
        if (sampler && it == relative.end())
            return {WriteLock::Item, "Sampler library folder"};
        const auto name = sampler ? lower(*it++) : first;
        if (name == "system" || name.starts_with('.'))
            return {WriteLock::Tree, "Sampler settings and recovery data"};
        if (it == relative.end() && (name == "samples" || name == "projects" || name == "midi" || name == "scenes"))
            return {WriteLock::Item, "The sampler expects this folder here"};
        return {};
    }
    if (first == "autoexec.bin" || first == "apps" || first.starts_with("bootmenu"))
        return {WriteLock::Tree, "Boot menu files"};
    if (first.ends_with("-data") || first.ends_with("-gui") || first.ends_with(".conf"))
        return {WriteLock::Tree, "Application settings or resources"};
    if (first == "system volume information" || first == "lost+found")
        return {WriteLock::Tree, "Drive maintenance data"};
    if (it == relative.end())
    {
        const auto& input = source.empty() ? path : source;
        std::error_code ec;
        if (fs::is_regular_file(fs::symlink_status(input, ec)))
        {
            char magic[4];
            std::ifstream file(input, std::ios::binary);
            if (file.read(magic, sizeof(magic)) && std::string_view(magic, sizeof(magic)) == "\x7f" "ELF")
                return {WriteLock::Tree, "Boot menu application"};
        }
    }
    return {};
}

bool uses(std::span<const model::SampleRef> samples, const lib::SampleRoots& roots, std::span<const Change> changes)
{
    Paths paths;
    add(paths, samples, roots);
    return contains(paths, changes);
}

bool rebind(std::vector<model::SampleRef>& samples, const lib::SampleRoots& roots, std::span<const Change> changes)
{
    std::map<fs::path, fs::path> moves;
    for (const auto& change : changes)
        moves.emplace(normalized(change.source), change.target);
    bool changed = false;
    for (auto& sample : samples)
    {
        const auto file = lib::resolveSamplePath(sample.path, roots);
        if (! file)
            continue;
        const auto it = moves.find(normalized(*file));
        if (it == moves.end())
            continue;
        if (sample.name == it->first.filename().string())
            sample.name = it->second.filename().string();
        sample.path = lib::modelPathOf(it->second, roots);
        changed = true;
    }
    return changed;
}

Result<References> references(const Catalog& catalog, std::span<const Change> changes)
{
    References found;
    if (std::none_of(changes.begin(), changes.end(), [](const Change& c) {
            return lib::isAudioFileName(c.source.filename().string());
        }))
        return found;
    auto paths = savedProjects(catalog);
    if (! paths)
        return paths.error();
    for (const auto& path : paths.value())
    {
        auto project = openNative(path);
        if (! project)
            return project.error();
        auto roots = catalog.roots;
        roots.bundle = path;
        if (uses(project.value().project->samples, roots, changes))
        {
            if (project.value().readOnly)
                return Result<References>::failure(path.filename().string() + " uses the sample and is read-only");
            found.native.push_back(path);
        }
    }
    const auto recovery = recoverableProjects(catalog);
    if (! recovery)
        return recovery.error();
    for (const auto& [copy, original] : recovery.value())
    {
        auto saved = openNative(copy);
        if (! saved)
            return saved.error();
        auto roots = catalog.roots;
        roots.bundle = original;
        // Rewriting a saved bundle also changes the stamp an unsaved recovery copy belongs to.
        if (std::find(found.native.begin(), found.native.end(), normalized(original)) != found.native.end() ||
            uses(saved.value().project->samples, roots, changes))
            found.recovery.push_back(copy);
    }
    auto stock = stockProjects(catalog);
    if (! stock)
        return stock.error();
    for (const auto& path : stock.value())
    {
        const auto used = stockSamples(path);
        if (! used)
            return used.error();
        if (contains(used.value(), changes))
            found.stock.push_back(path);
    }
    return found;
}

Result<void> copy(const Change& change)
{
    std::error_code ec;
    if (! fs::is_regular_file(fs::symlink_status(change.source, ec)))
        return Result<void>::failure("The source file is unavailable");
    if (change.source == change.target)
        return Result<void>::failure("Choose a different destination");
    const auto suffix = sidecar(change.source);
    const auto extra = pairOf(change.source, suffix);
    const bool paired = ! suffix.empty() && fs::is_regular_file(fs::symlink_status(extra, ec));
    ec.clear();
    if (! suffix.empty() && fs::exists(fs::symlink_status(pairOf(change.target, suffix), ec)))
        return Result<void>::failure("A sidecar already exists at the destination");
    const lib::FileOps ops({});
    const auto main = ops.copyAs(change.source, change.target);
    if (! main)
        return main.error();
    if (paired)
    {
        auto result = ops.copyAs(extra, pairOf(change.target, suffix));
        if (! result)
        {
            fs::remove(change.target, ec);
            return result.error();
        }
    }
    return {};
}

Result<void> relocate(const Catalog& catalog, std::span<const Change> changes, const References& confirmed)
{
    const auto current = references(catalog, changes);
    if (! current)
        return current.error();
    if (current.value() != confirmed || ! current.value().stock.empty() || ! current.value().recovery.empty())
        return Result<void>::failure("Project references changed. Review the move again.");
    std::vector<Change> copied;
    for (const auto& c : changes)
    {
        if (auto result = copy(c); ! result)
        {
            for (const auto& done : copied)
                (void) removePair(done.target);
            return result;
        }
        copied.push_back(c);
    }
    for (const auto& path : confirmed.native)
    {
        auto p = openNative(path);
        if (! p || p.value().readOnly)
            return Result<void>::failure("Both file copies were kept because a project could not be updated");
        auto roots = catalog.roots;
        roots.bundle = path;
        if (! rebind(p.value().project->samples, roots, changes))
            continue;
        store::SaveOptions opts;
        opts.dirty = store::Dirty::none();
        opts.dirty.project = true;
        if (! store::saveBundle(*p.value().project, path, opts))
            return Result<void>::failure("Both file copies were kept because a project could not be saved");
    }
    for (const auto& c : changes)
        if (auto removed = removePair(c.source); ! removed)
            return removed.error();
    return {};
}

Result<TrashSource> inspectTrashSource(const fs::path& root, const fs::path& file)
{
    using R = Result<TrashSource>;
    if (! safeOrigin(root, file))
        return R::failure("This file is outside its library location");
    std::error_code ec;
    if (! fs::is_regular_file(fs::symlink_status(file, ec)))
        return R::failure("The file is unavailable");
    const auto size = fs::file_size(file, ec);
    if (ec)
        return R::failure("Could not read the file size", ec.message());
    const auto time = fs::last_write_time(file, ec);
    if (ec)
        return R::failure("Could not read the file timestamp", ec.message());
    return TrashSource {root, file, size, time};
}

Result<void> trash(const fs::path& root, const fs::path& file)
{
    const auto source = inspectTrashSource(root, file);
    return source ? trash(source.value()) : Result<void>(source.error());
}

Result<void> trash(const TrashSource& source)
{
    const auto& root = source.root;
    const auto& file = source.file;
    const auto unchanged = [&] {
        const auto current = inspectTrashSource(root, file);
        return current && current.value() == source;
    };
    if (! unchanged())
        return Result<void>::failure("The file changed. Review the move to Trash again.");
    const auto relative = normalized(file).lexically_relative(normalized(root)).generic_string();
    std::error_code ec;
    const auto storage = root / kTrash;
    fs::create_directories(storage, ec);
    if (ec || ! fs::is_directory(fs::symlink_status(storage, ec)))
        return Result<void>::failure("Could not open this location's Trash");
    const lib::FileOps ops({});
    const auto entry = ops.newFolder(storage, "Item");
    if (! entry)
        return entry.error();
    const auto data = entry.value() / std::string(kData) / file.filename();
    fs::create_directory(data.parent_path(), ec);
    if (ec)
        return Result<void>::failure("Could not create the Trash entry", ec.message());
    const auto bytes = std::as_bytes(std::span(relative.data(), relative.size()));
    if (auto result = store::AtomicWriter::writeFileAtomically(entry.value() / kOrigin, bytes); ! result)
        return result;
    if (auto result = copy({file, data}); ! result)
        return result;
    if (! unchanged())
        return Result<void>::failure("The file changed during copying. The original was kept.");
    return removePair(file);
}

Result<std::vector<TrashItem>> trashed(const fs::path& root)
{
    std::vector<TrashItem> items;
    std::error_code ec;
    const auto storage = root / kTrash;
    if (! fs::exists(storage, ec) && ! ec)
        return items;
    if (! fs::is_directory(fs::symlink_status(storage, ec)))
        return Result<std::vector<TrashItem>>::failure("Could not open this location's Trash");
    for (auto it = fs::directory_iterator(storage, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
    {
        std::error_code e;
        if (! fs::is_directory(it->symlink_status(e)))
            continue;
        auto b = base::os::readFile((it->path() / kOrigin).string(), 4096);
        if (! b)
            continue;
        const auto relative = std::string(reinterpret_cast<const char*>(b.value().data()), b.value().size());
        const auto original = root / relative;
        if (lib::safeRelativePath(relative) && safeOrigin(root, original) &&
            fs::is_regular_file(fs::symlink_status(it->path() / kData / original.filename(), e)))
            items.push_back({it->path(), original});
    }
    if (ec)
        return Result<std::vector<TrashItem>>::failure("Could not list this location's Trash", ec.message());
    return items;
}

fs::path TrashItem::savedFile() const { return entry / kData / original.filename(); }

Result<void> restore(const fs::path& root, const TrashItem& item)
{
    if (! safeOrigin(root, item.original) || item.entry.parent_path() != root / kTrash)
        return Result<void>::failure("The original path is unavailable");
    const auto saved = item.savedFile();
    std::error_code ec;
    if (! fs::is_directory(fs::symlink_status(item.entry, ec)) ||
        ! fs::is_directory(fs::symlink_status(saved.parent_path(), ec)))
        return Result<void>::failure("The Trash entry is unavailable");
    if (auto result = copy({saved, item.original}); ! result)
        return result;
    if (auto result = removePair(saved); ! result)
        return result;
    fs::remove(saved.parent_path(), ec);
    fs::remove(item.entry / kOrigin, ec);
    fs::remove(item.entry, ec);
    return {};
}

Result<EmptiedTrash> emptyTrashOlderThan(const fs::path& root, int days, std::chrono::system_clock::time_point now)
{
    using namespace std::chrono;
    EmptiedTrash out;
    const system_clock::time_point clockFloor {seconds {1767225600}}; // 2026-01-01T00:00:00Z
    if (days <= 0 || now < clockFloor || root.empty() || ! root.is_absolute() || root == root.root_path())
        return out;
    const auto items = trashed(root);
    if (! items)
        return items.error();
    const auto storage = root / kTrash;
    const auto keep = hours {24} * days;
    for (const auto& item : items.value())
    {
        std::error_code ec;
        if (item.entry.parent_path() != storage || ! fs::is_directory(fs::symlink_status(item.entry, ec)) ||
            ! fs::is_regular_file(fs::symlink_status(item.entry / kOrigin, ec)))
            continue;
        const auto written = fs::last_write_time(item.entry / kOrigin, ec);
        if (ec)
            continue;
        const auto when = time_point_cast<system_clock::duration>(file_clock::to_sys(written));
        if (when < clockFloor || when >= now || now - when <= keep)
            continue;
        fs::remove_all(item.entry, ec);
        if (ec)
            ++out.failed;
        else
            out.removed.push_back(item.original);
    }
    return out;
}

Result<std::vector<fs::path>> unused(const Catalog& catalog, const fs::path& folder,
                                     std::span<const model::SampleRef> open)
{
    Paths used;
    add(used, open, catalog.roots);
    auto native = savedProjects(catalog);
    if (! native)
        return native.error();
    for (const auto& path : native.value())
    {
        auto project = openNative(path);
        if (! project)
            return project.error();
        auto roots = catalog.roots;
        roots.bundle = path;
        add(used, project.value().project->samples, roots);
    }
    const auto recovery = recoverableProjects(catalog);
    if (! recovery)
        return recovery.error();
    for (const auto& [copy, original] : recovery.value())
    {
        auto saved = openNative(copy);
        if (! saved)
            return saved.error();
        auto roots = catalog.roots;
        roots.bundle = original;
        add(used, saved.value().project->samples, roots);
    }
    auto stock = stockProjects(catalog);
    if (! stock)
        return stock.error();
    for (const auto& path : stock.value())
    {
        const auto samples = stockSamples(path);
        if (! samples)
            return samples.error();
        used.insert(samples.value().begin(), samples.value().end());
    }
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); ! ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        const auto path = it->path();
        const auto status = it->symlink_status(ec);
        if (fs::is_directory(status) && (path.filename().string().starts_with('.') ||
                                        projects::extensionIs(path, projects::kExtension)))
            it.disable_recursion_pending();
        if (fs::is_regular_file(status) && lib::isAudioFileName(path.filename().string()) && ! used.contains(normalized(path)))
            files.push_back(path);
    }
    if (ec)
        return Result<std::vector<fs::path>>::failure("Could not finish scanning this folder", ec.message());
    std::sort(files.begin(), files.end());
    return files;
}
} // namespace domain::libraryFiles
