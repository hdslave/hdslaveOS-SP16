#include "services/interop/sp16/PrjBundle.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/store/ModelCodec.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <map>
#include <optional>
#include <vector>

namespace services::interop::sp16
{
namespace
{
constexpr std::string_view kOriginalSidecarFile = "source/original.prj.sp16x";
std::vector<std::byte> bytesOf(std::string_view s)
{
    const auto b = std::as_bytes(std::span(s.data(), s.size()));
    return {b.begin(), b.end()};
}

std::string textOf(std::span<const std::byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

// A pool entry the importer could not find: its path is the stock URL itself ("sp16:<url>", "<url>").
bool missing(const model::SampleRef& s) { return s.id.starts_with("sp16:") && s.path == s.id.substr(5); }

Result<void> save(const model::Project& p, const MigrationReport& report, const fs::path& bundle,
                  const PrjBundleOptions& options, const std::vector<std::byte>* original,
                  std::vector<std::byte> sidecar = {})
{
    store::SaveOptions so;
    so.appVersion = options.appVersion;
    if (original != nullptr)
    {
        so.extraFiles.emplace_back(std::string(kOriginalPrjFile), *original);
        // Bundle saves preserve unspecified source files. An empty entry replaces any older sidecar atomically.
        so.extraFiles.emplace_back(std::string(kOriginalSidecarFile), std::move(sidecar));
    }
    so.extraFiles.emplace_back(std::string(kImportReportFile), bytesOf(report.toJson()));
    so.extraFiles.emplace_back(std::string(kImportStateFile), bytesOf(projectState(p)));
    return store::saveBundle(p, bundle, so);
}

// The origin of an import of `bytes` read from a file named `file`.
void setOrigin(model::Project& p, const std::string& file, std::span<const std::byte> bytes)
{
    p.origin.file = file;
    p.origin.contentId = base::Sha256::contentId(bytes);
}
} // namespace

std::string projectState(const model::Project& project)
{
    const auto bytes = store::cbor::encode(store::toCbor(project));
    return base::Sha256::contentId({bytes.data(), bytes.size()});
}

Result<PrjBundleImport> importPrjFile(const fs::path& prj, const fs::path& bundle, const PrjBundleOptions& options)
{
    auto bytes = base::os::readFile(prj.string(), kMaxPrjBytes);
    if (! bytes)
        return Result<PrjBundleImport>::failure("Could not read " + prj.filename().string(), bytes.error().detail);
    auto o = options;
    if (o.disk.diskRoot.empty())
        o.disk.diskRoot = inferDiskRoot(fs::absolute(prj));
    auto sidecar = base::os::readFile(prj.string() + std::string(kProjectSidecarSuffix), kMaxProjectSidecarBytes);
    const auto extra = sidecar ? std::span<const std::byte>(sidecar.value()) : std::span<const std::byte> {};
    return importPrjBytes(bytes.value(), prj.filename().string(), bundle, o, extra);
}

Result<PrjBundleImport> importPrjBytes(std::span<const std::byte> bytes, const std::string& file, const fs::path& bundle,
                                       const PrjBundleOptions& options, std::span<const std::byte> sidecar,
                                       const Node* sidecarTree)
{
    StockDisk disk(options.disk);
    ImportOptions io;
    io.samples = disk.resolver();
    auto tree = readContainer(bytes);
    if (! tree)
        return tree.error();
    auto im = importTree(tree.value(), io);
    if (! im)
        return im.error();
    auto& p = *im.value().project;
    setOrigin(p, file, bytes);
    const auto& extensionTree = sidecarTree != nullptr ? *sidecarTree : tree.value();
    bool extensions = restoreTristanInline(extensionTree, p) > 0;
    if (! sidecar.empty())
    {
        const auto applied = restoreProjectSidecar(sidecar, extensionTree, p);
        if (applied)
            extensions = true;
        im.value().report.add(Severity::Info, "Project sidecar", "extra settings", applied ? "restored" : "ignored",
                              applied ? "verified against the stock project" : applied.error().message, Evidence::Observed);
    }
    std::vector<std::byte> extra;
    if (extensions)
    {
        auto rebased = makeProjectSidecar(p, tree.value());
        if (! rebased)
            return rebased.error();
        extra = std::move(rebased.value());
    }
    const std::vector<std::byte> original(bytes.begin(), bytes.end());
    if (auto r = save(p, im.value().report, bundle, options, &original, std::move(extra)); ! r)
        return r.error();
    return PrjBundleImport {std::move(im.value().project), std::move(im.value().report)};
}

Result<Refreshed> refreshImport(store::OpenedProject& opened, const fs::path& bundle, const PrjBundleOptions& options)
{
    Refreshed out;
    const auto& old = *opened.project;
    if (old.origin.format != "sp16-prj")
        return out;
    out.what = Refresh::Current;
    if (old.origin.importer >= kImporterVersion)
        return out;
    out.what = Refresh::ReadOnly;
    if (opened.readOnly)
        return out;
    out.what = Refresh::NoOriginal;
    const auto state = base::os::readFile((bundle / kImportStateFile).string(), 256);
    auto original = base::os::readFile((bundle / kOriginalPrjFile).string(), kMaxPrjBytes);
    if (! state || ! original)
        return out;
    out.what = Refresh::Edited;
    if (textOf(state.value()) != projectState(old))
        return out;

    // The first import's pool: a URL it found keeps its entry (the disk it was on may be gone). Two URLs may share
    // one entry (the same file), so each track's URL comes from an import without samples ("sp16:<url>" ids), its
    // entry from the same track of the first import.
    auto probe = importPrj(original.value(), {});
    if (! probe)
        return probe.error();
    std::map<std::string, model::SampleRef> pool;
    for (std::size_t sc = 0; sc < old.scenes.size(); ++sc)
        for (std::size_t t = 0; t < old.scenes[sc].tracks.size(); ++t)
        {
            const auto& id = probe.value().project->scenes[sc].tracks[t].playback.sample;
            if (const auto* ref = old.sample(old.scenes[sc].tracks[t].playback.sample);
                ref != nullptr && ! missing(*ref) && id.starts_with("sp16:"))
                pool.emplace(id, *ref);
        }
    std::optional<StockDisk> disk;
    if (! options.disk.diskRoot.empty())
        disk.emplace(options.disk);
    auto fromDisk = disk ? disk->resolver() : SampleResolver {};
    ImportOptions io;
    io.samples = [&](const std::string& url, MigrationReport& report) -> std::optional<model::SampleRef>
    {
        if (const auto it = pool.find("sp16:" + url); it != pool.end())
            return it->second;
        return fromDisk ? fromDisk(url, report) : std::nullopt;
    };
    auto im = importPrj(original.value(), io);
    if (! im)
        return im.error();
    auto& p = *im.value().project;
    setOrigin(p, old.origin.file, original.value());
    if (auto sidecar = base::os::readFile((bundle / kOriginalSidecarFile).string(), kMaxProjectSidecarBytes);
        sidecar && ! sidecar.value().empty())
    {
        auto tree = readContainer(original.value());
        if (! tree)
            return tree.error();
        if (auto restored = restoreProjectSidecar(sidecar.value(), tree.value(), p); ! restored)
            return restored.error(); // leave the saved native project and its settings intact
    }
    if (auto r = save(p, im.value().report, bundle, options, nullptr); ! r)
        return r.error();
    opened.project = std::move(im.value().project);
    out.what = Refresh::Reimported;
    out.report = std::move(im.value().report);
    return out;
}
} // namespace services::interop::sp16
