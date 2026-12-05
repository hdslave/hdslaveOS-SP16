// UNIVERSAL PROJECT LOADING: the report, the other apps' folders and OPEN's import of a bundle another app saved.
#include "services/universal/Universal.h"

#include "services/store/AtomicWriter.h"
#include "services/universal/Sources.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <system_error>

namespace services::universal
{
namespace fs = std::filesystem;

std::string_view displayName(App a) noexcept
{
    switch (a)
    {
        case App::HdslaveOs:
            return "hdslaveOS-SP16";
        case App::Freesp16:
            return "freesp16";
        case App::LiveSp16:
            return "LiveSP16";
        case App::Freesp16Family:
            return "freesp16 or LiveSP16";
        case App::Sp16App:
            break;
    }
    return "SP-16 APP";
}

std::string_view badge(App a) noexcept
{
    switch (a)
    {
        case App::HdslaveOs:
            return "HDSLAVEOS";
        case App::Freesp16:
        case App::Freesp16Family:
            return "FREESP16";
        case App::LiveSp16:
            return "LIVESP16";
        case App::Sp16App:
            break;
    }
    return "SP-16 APP";
}

void Report::add(Severity severity, std::string where, std::string what)
{
    if (notes.size() >= kMaxNotes)
    {
        ++dropped;
        return;
    }
    notes.push_back({severity, std::move(where), std::move(what)});
}

void Report::merge(const Report& other)
{
    for (const auto& n : other.notes)
        add(n.severity, n.where, n.what);
    dropped += other.dropped;
}

int Report::count(Severity severity) const noexcept
{
    return static_cast<int>(std::count_if(notes.begin(), notes.end(),
                                          [&](const Note& n) { return n.severity == severity; }));
}

std::string Report::text() const
{
    std::string out = "UNIVERSAL PROJECT LOADING\n";
    if (! converted())
        return out + "Read as this app's project: nothing converted.\n";
    out += "Saved by " + std::string(displayName(source)) + " (decided by " + basis + "). Converted parts: " +
           std::to_string(convertedChunks) + ".\n";
    out += std::to_string(count(Severity::Lost)) + " lost, " + std::to_string(count(Severity::Approx)) +
           " approximate, " + std::to_string(count(Severity::Info)) + " kept differently.\n\n";
    for (const auto severity : {Severity::Lost, Severity::Approx, Severity::Info})
        for (const auto& n : notes)
            if (n.severity == severity)
            {
                out += severity == Severity::Lost ? "LOST    " : (severity == Severity::Approx ? "APPROX  " : "INFO    ");
                out += n.where.empty() ? n.what : n.where + ": " + n.what;
                out += '\n';
            }
    if (dropped > 0)
        out += "(" + std::to_string(dropped) + " more notes not listed)\n";
    return out;
}

std::string Report::summary() const
{
    if (! converted())
        return "nothing converted";
    return "saved by " + std::string(displayName(source)) + " (" + basis + "), " + std::to_string(convertedChunks) +
           " parts converted: " + std::to_string(count(Severity::Lost)) + " lost, " +
           std::to_string(count(Severity::Approx)) + " approximate, " + std::to_string(count(Severity::Info)) +
           " kept differently";
}

std::optional<App> appOfFolder(const fs::path& bundle)
{
    const auto m = folderOf(bundle);
    return m.folder != nullptr ? std::optional<App>(m.folder->app) : std::nullopt;
}

namespace
{
std::int64_t modifiedSeconds(const fs::path& p)
{
    std::error_code ec;
    const auto when = fs::last_write_time(p, ec);
    if (ec)
        return 0;
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::file_clock::to_sys(when).time_since_epoch())
        .count();
}
bool sameFolder(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    return fs::equivalent(a, b, ec) && ! ec;
}
} // namespace

std::vector<OtherProject> otherAppProjects(std::span<const fs::path> roots, const fs::path& ownProjects)
{
    std::vector<OtherProject> out;
    std::set<fs::path> seen;
    for (const auto& root : roots)
        for (const auto& f : sourceFolders())
        {
            const auto folder = root / fs::path(f.projects);
            std::error_code ec;
            if (! fs::is_directory(folder, ec) || sameFolder(folder, ownProjects))
                continue;
            for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
            {
                const auto& p = it->path();
                const auto name = p.filename().string();
                if (name.empty() || name[0] == '.' || p.extension() != store::AtomicWriter::kBundleExtension)
                    continue;
                std::error_code e2;
                if (! it->is_directory(e2) || ! fs::is_regular_file(p / "manifest.cbor", e2))
                    continue;
                const auto key = fs::weakly_canonical(p, e2);
                if (! seen.insert(e2 ? p : key).second)
                    continue;
                out.push_back({p.stem().string(), p, f.app, modifiedSeconds(p / "manifest.cbor")});
            }
        }
    std::stable_sort(out.begin(), out.end(),
                     [](const auto& a, const auto& b) { return a.modifiedSeconds > b.modifiedSeconds; });
    return out;
}

namespace
{
// The other app's library samples ("$Lib/…" of its own data folder) where they are now: a path in this app's roots
// ($Ext:<volume>/…, $Lib/… when the file is in this app's library) or the absolute path. A sample that is not in
// their library stays as it was (this app's library may hold the same path).
void relinkLibrarySamples(model::Project& project, const fs::path& theirLibrary, const library::SampleRoots& roots,
                          Report& report)
{
    for (auto& ref : project.samples)
    {
        auto loc = library::splitLocation(ref.path);
        if (loc.kind != library::LocationKind::Library || ! library::safeRelativePath(loc.path))
            continue;
        std::error_code ec;
        const auto theirs = theirLibrary / fs::path(loc.path);
        if (fs::is_regular_file(theirs, ec))
        {
            ref.path = library::modelPathOf(theirs, roots);
            continue;
        }
        const auto ours = library::resolveSamplePath(ref.path, roots);
        if (! ours || ! fs::is_regular_file(*ours, ec))
            report.add(Severity::Lost, "SAMPLES", "not found in the other app's library: " + loc.path);
    }
}

base::Result<Report> failed(const fs::path& dest, std::string message, std::string detail = {})
{
    std::error_code ec;
    fs::remove_all(dest, ec);
    return base::Result<Report>::failure(std::move(message), std::move(detail));
}
} // namespace

base::Result<Report> importBundle(const fs::path& source, const fs::path& dest, const ImportOptions& options)
{
    std::error_code ec;
    if (! fs::is_regular_file(source / "manifest.cbor", ec))
        return base::Result<Report>::failure("Not a project: " + source.filename().string());
    if (fs::exists(dest, ec))
        return base::Result<Report>::failure("A project named " + dest.stem().string() + " already exists");
    fs::create_directories(dest.parent_path(), ec);
    fs::copy(source, dest, fs::copy_options::recursive, ec);
    if (ec)
        return failed(dest, "The project could not be copied", ec.message());

    const auto match = folderOf(source);
    const auto hint = options.hint ? options.hint : appOfFolder(source);
    OpenAdapter adapter(hint);
    auto opened = store::openBundle(dest, {.adapter = &adapter});
    if (! opened)
        return failed(dest, opened.error().message, opened.error().detail);
    if (opened.value().readOnly)
        return failed(dest, "The project needs a newer version of this app", opened.value().readOnlyReason);
    auto report = adapter.report();
    auto& project = *opened.value().project;

    if (match.folder != nullptr)
    {
        auto roots = options.roots;
        roots.bundle = dest;
        relinkLibrarySamples(project, match.root / fs::path(match.folder->library), roots, report);
    }
    if (auto r = store::saveBundle(project, dest, {.dirty = store::Dirty::all()}); ! r)
        return failed(dest, r.error().message, r.error().detail);

    const auto file = dest / fs::path(kReportFile);
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary) << report.text();
    return report;
}
} // namespace services::universal
