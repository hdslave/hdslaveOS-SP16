#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include "base/Limits.h"
#include "base/os/File.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <system_error>

namespace services::interop::sp16
{
namespace
{
namespace fs = std::filesystem;
using Bytes = std::vector<std::byte>;

constexpr std::string_view kUrlProp = "audioSourceUrl"; // PlaybackData: the track's sample
constexpr std::string_view kSidecarSuffix = ".dat";
constexpr int kMaxFolderTries = 999; // "<stem> (999)": then the package is refused

std::string lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool endsWithNoCase(std::string_view s, std::string_view suffix)
{
    return s.size() >= suffix.size() && lower(s.substr(s.size() - suffix.size())) == lower(suffix);
}

std::string fileNameOf(std::string_view url)
{
    const auto slash = url.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? url : url.substr(slash + 1));
}

// "kick.wav" taken → "kick (1).wav", "kick (2).wav", … (the unit's rule); case-insensitive (FAT).
std::string uniqueName(std::string name, std::set<std::string>& used)
{
    if (! isPlainEntryName(name))
        name = "sample.wav";
    if (used.insert(lower(name)).second)
        return name;
    const auto dot = name.find_last_of('.');
    const std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
    const std::string ext = dot == std::string::npos || dot == 0 ? std::string() : name.substr(dot);
    for (int n = 1;; ++n)
        if (auto c = stem + " (" + std::to_string(n) + ")" + ext; used.insert(lower(c)).second)
            return c;
}

// Calls f(node, track) for every node, `track` the index of the TrackData it is in (-1: none), with the importer's
// placement rule (the type's number suffix, else its position among the parent's TrackData children).
template <typename F>
void walk(Node& n, int track, F& f)
{
    f(n, track);
    int pos = 0;
    for (auto& c : n.children)
    {
        int t = track;
        if (const auto [base, suffix] = splitSuffix(c.type); base == "TrackData")
            t = suffix ? *suffix : pos++;
        walk(c, t, f);
    }
}

Var* urlOf(Node& n)
{
    for (auto& [name, v] : n.props)
        if (name == kUrlProp && v.t == Var::T::String)
            return &v;
    return nullptr;
}

// The scene-th SceneData child (the importer's rule), or null.
const Node* sceneNode(const Node& project, int scene, bool& suffixed)
{
    int pos = 0;
    for (const auto& c : project.children)
    {
        const auto [base, suffix] = splitSuffix(c.type);
        if (base != "SceneData")
            continue;
        const int at = suffix ? *suffix : pos;
        ++pos;
        if (at == scene)
        {
            suffixed = suffix.has_value();
            return &c;
        }
    }
    return nullptr;
}

Result<Bytes> readSmall(const fs::path& p, std::size_t max)
{
    auto r = base::os::readFile(p.string(), max);
    if (! r)
        return Result<Bytes>::failure("Could not read " + p.filename().string(), r.error().detail);
    return std::move(r.value());
}

// Does `folder` hold exactly what `package` would put there (its samples and sidecars; for a .scn the same
// uid.spid)? An empty or missing folder counts as free (the caller tells them apart).
bool sameContents(const StockPackage& package, const fs::path& folder)
{
    std::error_code ec;
    if (package.scenePack)
    {
        auto have = readSmall(folder / std::string(kScenePackIdEntry), kMaxPrjBytes);
        if (! have)
            return false;
        auto tree = readContainer(have.value());
        return tree && tree.value() == *package.scenePack;
    }
    for (const auto& f : package.files)
    {
        const auto p = folder / f.name;
        if (! fs::is_regular_file(p, ec) || fs::file_size(p, ec) != f.data.size())
            return false;
        auto have = readSmall(p, f.data.size() + 1);
        if (! have || have.value() != f.data)
            return false;
    }
    return true;
}

bool emptyOrMissing(const fs::path& folder)
{
    std::error_code ec;
    if (! fs::exists(folder, ec))
        return true;
    return fs::is_directory(folder, ec) && fs::is_empty(folder, ec);
}

std::string stemOf(const fs::path& file)
{
    auto s = file.stem().string();
    return isPlainEntryName(s) ? s : std::string("Imported");
}
} // namespace

Result<StockPackage> readPackage(std::span<const std::byte> bytes)
{
    auto zip = readZip(bytes, kMaxPackageBytes);
    if (! zip)
        return zip.error();
    StockPackage out;
    bool haveProject = false;
    for (auto& e : zip.value())
    {
        if (! haveProject && endsWithNoCase(e.name, ".prj"))
        {
            auto tree = readContainer(e.data);
            if (! tree)
                return Result<StockPackage>::failure("The package's project cannot be read", tree.error().message);
            if (tree.value().type != "ProjectData")
                return Result<StockPackage>::failure("The package holds no project",
                                                     "the tree is a " + tree.value().type);
            out.projectEntry = e.name;
            out.project = std::move(tree.value());
            haveProject = true;
        }
        else if (! out.scenePack && e.name == kScenePackIdEntry)
        {
            auto tree = readContainer(e.data);
            if (! tree || tree.value().type != "ScenePackId")
                return Result<StockPackage>::failure("The scene package is damaged", "uid.spid");
            out.scenePack = std::move(tree.value());
        }
        else
            out.files.push_back(std::move(e));
    }
    if (! haveProject)
        return Result<StockPackage>::failure("The package holds no project"); // the unit's error 1
    const auto sidecar = out.projectEntry + std::string(kProjectSidecarSuffix);
    if (const auto it = std::find_if(out.files.begin(), out.files.end(),
                                    [&](const ZipEntry& entry) { return entry.name == sidecar; });
        it != out.files.end())
    {
        out.projectSidecar = std::move(it->data);
        out.files.erase(it);
    }
    return out;
}

Result<Bytes> writePackage(const StockPackage& package)
{
    std::vector<ZipEntry> entries;
    entries.reserve(package.files.size() + 3);
    entries.push_back({package.projectEntry, writeContainer(package.project), 0});
    if (package.scenePack)
        entries.push_back({std::string(kScenePackIdEntry), writeContainer(*package.scenePack), 0});
    if (! package.projectSidecar.empty())
        entries.push_back({package.projectEntry + std::string(kProjectSidecarSuffix), package.projectSidecar,
                           kSidecarLevel});
    entries.insert(entries.end(), package.files.begin(), package.files.end());
    return writeZip(entries);
}

Result<StockPackage> packTree(const Node& project, std::string_view name, const PackLocate& locate, int scene,
                              MigrationReport* report)
{
    StockPackage out;
    out.projectEntry = std::string(name) + ".prj";
    if (! isPlainEntryName(out.projectEntry))
        return Result<StockPackage>::failure("This name cannot be used for a package", std::string(name));
    if (scene >= 0)
    {
        bool suffixed = false;
        const Node* s = sceneNode(project, scene, suffixed);
        if (s == nullptr)
            return Result<StockPackage>::failure("The project has no scene " + std::to_string(scene + 1));
        out.project.type = project.type;
        out.project.props = project.props;
        out.project.children.push_back(*s);
        out.project.children.back().type = suffixed ? "SceneData0" : "SceneData";
    }
    else
        out.project = project;

    struct Packed
    {
        std::string entry; // "" = missing
        std::int32_t size = 0, adjunct = 0;
    };
    std::map<std::string, Packed> packed; // original URL → what it became
    std::set<std::string> used {lower(out.projectEntry), lower(kScenePackIdEntry)};
    struct Source
    {
        std::string url;
        std::int32_t size = 0, adjunct = 0;
    };
    std::array<std::optional<Source>, base::kTracks> sources;
    std::optional<Result<StockPackage>> failure;
    auto visit = [&](Node& n, int track) {
        Var* url = urlOf(n);
        if (url == nullptr || url->s.empty() || failure)
            return;
        const std::string original = url->s;
        auto it = packed.find(original);
        if (it == packed.end())
        {
            Packed p;
            if (auto sample = locate ? locate(original) : std::nullopt)
            {
                if (sample->data.size() > static_cast<std::size_t>(INT32_MAX))
                {
                    failure = Result<StockPackage>::failure("A sample is too large for a package", original);
                    return;
                }
                p.entry = uniqueName(fileNameOf(original), used);
                p.size = static_cast<std::int32_t>(sample->data.size());
                out.files.push_back({p.entry, std::move(sample->data), kSampleLevel});
                if (sample->sidecar)
                {
                    auto datName = p.entry + std::string(kSidecarSuffix);
                    used.insert(lower(datName));
                    p.adjunct = static_cast<std::int32_t>(sample->sidecar->size());
                    out.files.push_back({std::move(datName), std::move(*sample->sidecar), kSidecarLevel});
                }
            }
            else if (report != nullptr)
                report->add(Severity::Lost, "Package › " + original, "string \"" + original + "\"", "—",
                            "sample not found: left out (its track has no sample in the package)", Evidence::Firmware);
            it = packed.emplace(original, std::move(p)).first;
        }
        url->s = it->second.entry.empty() ? std::string() : std::string(kTempUrlPrefix) + it->second.entry;
        url->unterminated = false;
        if (track >= 0 && track < base::kTracks && ! sources[static_cast<std::size_t>(track)] &&
            ! it->second.entry.empty())
            sources[static_cast<std::size_t>(track)] = Source {original, it->second.size, it->second.adjunct};
    };
    walk(out.project, -1, visit);
    if (failure)
        return std::move(*failure);
    if (scene >= 0)
    {
        Node id;
        id.type = "ScenePackId";
        for (int t = 0; t < base::kTracks; ++t)
        {
            Node c;
            c.type = "SourceId" + std::to_string(t);
            const auto& s = sources[static_cast<std::size_t>(t)];
            c.props.emplace_back("size", Var::ofInt(s ? s->size : 0));
            c.props.emplace_back("adjunctSize", Var::ofInt(s ? s->adjunct : 0));
            c.props.emplace_back("url", Var::ofString(s ? s->url : std::string()));
            id.children.push_back(std::move(c));
        }
        out.scenePack = std::move(id);
    }
    return out;
}

fs::path importFolder(const StockPackage& package, const fs::path& samplesRoot, std::string_view stem)
{
    const fs::path base = samplesRoot / std::string(kImportedFolder);
    for (int n = 0; n <= kMaxFolderTries; ++n)
    {
        const auto name = n == 0 ? std::string(stem) : std::string(stem) + " (" + std::to_string(n) + ")";
        const auto folder = base / name;
        if (emptyOrMissing(folder) || sameContents(package, folder))
            return folder;
    }
    return {};
}

Result<Node> unpackSamples(const StockPackage& package, const fs::path& folder)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec)
        return Result<Node>::failure("Could not create the folder " + folder.filename().string(), ec.message());
    for (const auto& f : package.files)
        if (auto w = base::os::writeFileSynced((folder / f.name).string(), f.data); ! w)
            return Result<Node>::failure("Could not write " + f.name, w.error().detail);
    if (package.scenePack)
        if (auto w = base::os::writeFileSynced((folder / std::string(kScenePackIdEntry)).string(),
                                               writeContainer(*package.scenePack));
            ! w)
            return Result<Node>::failure("Could not write the scene package's id", w.error().detail);
    std::set<std::string> present;
    for (const auto& f : package.files)
        present.insert(f.name);
    Node tree = package.project;
    const std::string prefix = "$Int0/%Smp/" + std::string(kImportedFolder) + "/" + folder.filename().string() + "/";
    auto visit = [&](Node& n, int) {
        if (Var* url = urlOf(n); url != nullptr && ! url->s.empty())
        {
            const auto file = fileNameOf(url->s);
            url->s = present.count(file) != 0 ? prefix + file : std::string();
            url->unterminated = false;
        }
    };
    walk(tree, -1, visit);
    return tree;
}

namespace
{
struct Unpacked
{
    Node tree;
    fs::path folder;
};

Result<Unpacked> unpackFile(const fs::path& file, const fs::path& diskRoot, StockPackage& package)
{
    auto bytes = base::os::readFile(file.string(), kMaxPackageBytes);
    if (! bytes)
        return Result<Unpacked>::failure("Could not read " + file.filename().string(), bytes.error().detail);
    auto p = readPackage(bytes.value());
    if (! p)
        return p.error();
    package = std::move(p.value());
    const auto folder = importFolder(package, diskRoot / "Samples", stemOf(file));
    if (folder.empty())
        return Result<Unpacked>::failure("Too many imported folders named " + stemOf(file));
    auto tree = unpackSamples(package, folder);
    if (! tree)
        return tree.error();
    return Unpacked {std::move(tree.value()), folder};
}
} // namespace

Result<PrjBundleImport> openPackageFile(const fs::path& tpkg, const fs::path& diskRoot, const fs::path& bundle,
                                        const PrjBundleOptions& options)
{
    StockPackage package;
    auto u = unpackFile(tpkg, diskRoot, package);
    if (! u)
        return u.error();
    auto o = options;
    o.disk.diskRoot = diskRoot;
    o.disk.searchByName = false; // the package's samples are where the URLs say
    return importPrjBytes(writeContainer(u.value().tree), tpkg.filename().string(), bundle, o,
                          package.projectSidecar, &package.project);
}

Result<ImportedScene> importScenePackageFile(const fs::path& scn, const fs::path& diskRoot)
{
    StockPackage package;
    auto u = unpackFile(scn, diskRoot, package);
    if (! u)
        return u.error();
    StockDiskOptions d;
    d.diskRoot = diskRoot;
    d.searchByName = false;
    StockDisk disk(d);
    ImportOptions io;
    io.samples = disk.resolver();
    auto im = importTree(u.value().tree, io);
    if (! im)
        return im.error();
    restoreTristanInline(package.project, *im.value().project);
    if (! package.projectSidecar.empty())
        if (auto restored = restoreProjectSidecar(package.projectSidecar, package.project, *im.value().project); ! restored)
            im.value().report.add(Severity::Info, "Project sidecar", "native settings", "ignored",
                                  restored.error().message, Evidence::Observed);
    ImportedScene out;
    out.folder = u.value().folder.filename().string();
    out.project = std::move(im.value().project);
    out.report = std::move(im.value().report);
    out.project->scenes[0].name = out.folder; // the unit names the scene after its folder
    return out;
}
} // namespace services::interop::sp16
