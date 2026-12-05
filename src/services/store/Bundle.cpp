#include "services/store/Bundle.h"

#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Thread.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <map>
#include <optional>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr std::string_view kManifest = "manifest.cbor";
constexpr std::string_view kProjectChunk = "project.cbor";
constexpr int kScenesTag = 3; // Project::scenes in fields.def
constexpr std::array kAssetFolders {"samples", "source"};

struct ChunkEntry
{
    std::string file;
    int schema = 0;
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    cbor::Value raw; // the entry as read (keeps a newer build's extra keys)
};

struct Manifest
{
    int schema = 0;
    std::string app;
    std::vector<ChunkEntry> chunks;
    const ChunkEntry* find(std::string_view file) const
    {
        for (const auto& c : chunks)
            if (c.file == file)
                return &c;
        return nullptr;
    }
};

cbor::Value entryValue(const ChunkEntry& e)
{
    cbor::Value v = e.raw.isMap() ? e.raw : cbor::Value(cbor::Map {});
    v.set(1, e.file);
    v.set(2, e.schema);
    v.set(3, static_cast<unsigned long long>(e.size));
    v.set(4, static_cast<unsigned long long>(e.crc));
    return v;
}

base::Result<Manifest> readManifest(const fs::path& bundle)
{
    auto bytes = base::os::readFile((bundle / kManifest).string(), 1 << 20);
    if (! bytes)
        return base::Result<Manifest>::failure("This is not a project (no manifest)", bytes.error().detail);
    auto v = cbor::decode(bytes.value());
    if (! v)
        return base::Result<Manifest>::failure("The project's manifest is damaged", v.error().detail);
    const auto& root = v.value();
    const auto* format = root.find(1);
    if (format == nullptr || format->asText() != kBundleFormat)
        return base::Result<Manifest>::failure("This is not a freesp16 project", (bundle / kManifest).string());
    Manifest m;
    m.schema = static_cast<int>(root.find(2) ? root.find(2)->asInt() : 0);
    m.app = root.find(3) ? root.find(3)->asText() : std::string();
    if (const auto* chunks = root.find(4))
        for (const auto& c : chunks->asArray())
        {
            ChunkEntry e;
            e.file = c.find(1) ? c.find(1)->asText() : std::string();
            e.schema = static_cast<int>(c.find(2) ? c.find(2)->asInt() : 0);
            e.size = static_cast<std::uint64_t>(c.find(3) ? c.find(3)->asInt() : 0);
            e.crc = static_cast<std::uint32_t>(c.find(4) ? c.find(4)->asInt() : 0);
            e.raw = c;
            // A chunk name from the volume never leaves the bundle.
            if (e.file.empty() || e.file.find_first_of("/\\") != std::string::npos || e.file[0] == '.')
                continue;
            m.chunks.push_back(std::move(e));
        }
    return m;
}

std::span<const std::byte> view(const cbor::Bytes& b) { return {b.data(), b.size()}; }

struct Chunk
{
    std::string file;
    int schema;
    cbor::Bytes bytes;
};
} // namespace

bool writtenByThisApp(const cbor::Value& entry) noexcept
{
    const auto* writer = entry.isMap() ? entry.find(kEntryWriterKey) : nullptr;
    return writer != nullptr && writer->isText() && writer->asText() == kWriter;
}

std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept
{
    static const auto table = []
    {
        std::array<std::uint32_t, 256> t {};
        for (std::uint32_t i = 0; i < 256; ++i)
        {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) != 0 ? 0x82F63B78u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto b : bytes)
        crc = table[(crc ^ static_cast<std::uint32_t>(b)) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string sceneChunkName(int scene)
{
    char name[24];
    std::snprintf(name, sizeof name, "scene-%02d.cbor", scene + 1);
    return name;
}

Result<void> saveBundle(const model::Project& project, const fs::path& bundle, const SaveOptions& options)
{
    // What the bundle holds now: chunks that are not dirty are carried over (when they are really there).
    Manifest old;
    bool haveOld = false;
    if (fs::is_directory(bundle))
        if (auto m = readManifest(bundle); m.ok() && m.value().schema <= kBundleSchema)
        {
            old = std::move(m.value());
            haveOld = true;
        }
    // A chunk another app (or a build before the writer mark) wrote is rewritten from the open project, so every chunk
    // of a bundle this app saved carries the mark (services/universal tells the others apart by it).
    const auto carried = [&](std::string_view file)
    {
        const auto* e = haveOld ? old.find(file) : nullptr;
        std::error_code ec;
        return e != nullptr && writtenByThisApp(e->raw) && fs::file_size(bundle / file, ec) == e->size && ! ec;
    };

    std::vector<Chunk> chunks;
    if (options.dirty.project || ! carried(kProjectChunk))
        chunks.push_back({std::string(kProjectChunk), kProjectSchema,
                          cbor::encode(toCbor<model::Project, kScenesTag>(project))});
    for (int s = 0; s < base::kScenes; ++s)
        if (options.dirty.scenes.test(static_cast<std::size_t>(s)) || ! carried(sceneChunkName(s)))
            chunks.push_back({sceneChunkName(s), kSceneSchema,
                              cbor::encode(toCbor(project.scenes[static_cast<std::size_t>(s)]))});

    // A first save into a folder that does not exist yet (Projects/ on a new stick): create it, durably.
    if (const auto parent = bundle.parent_path(); ! parent.empty() && ! fs::is_directory(parent))
    {
        auto existing = parent;
        while (! existing.empty() && existing != existing.parent_path() && ! fs::is_directory(existing))
            existing = existing.parent_path();
        std::error_code ec;
        fs::create_directories(parent, ec);
        if (ec)
            return Result<void>::failure("Could not create " + parent.string(), ec.message());
        // Each new directory's entry, from the deepest up to the one that existed.
        for (auto p = parent; p != existing && ! p.empty(); p = p.parent_path())
            (void) base::os::syncDirectory(p.parent_path().string());
    }

    AtomicWriter writer(bundle);
    if (options.copyAssetsFrom && ! options.copyAssetsFrom->empty())
        for (const auto* folder : kAssetFolders)
            if (auto r = writer.copyFolder(*options.copyAssetsFrom, folder); ! r)
                return r;
    std::vector<ChunkEntry> entries;
    for (const auto& c : chunks)
    {
        if (auto r = writer.writeFile(c.file, view(c.bytes)); ! r)
            return r;
        cbor::Value mark(cbor::Map {});
        mark.set(kEntryWriterKey, kWriter);
        mark.set(kEntryWriterRevisionKey, kWriterRevision);
        entries.push_back({c.file, c.schema, c.bytes.size(), crc32c(view(c.bytes)), std::move(mark)});
    }
    for (const auto& [file, bytes] : options.extraFiles)
        if (auto r = writer.writeFile(file, view(bytes)); ! r)
            return r;
    if (haveOld)
        for (const auto& e : old.chunks)
        {
            const bool rewritten =
                std::any_of(chunks.begin(), chunks.end(), [&](const Chunk& c) { return c.file == e.file; });
            if (! rewritten && fs::exists(bundle / e.file))
                entries.push_back(e); // unchanged, or a newer build's chunk: kept as it is
        }
    // Ordinary saves keep the bundle's assets. SAVE AS takes samples and import files from the open project.
    if (auto r = writer.carryOver(bundle,
                                  [&](const fs::path& rel)
                                  {
                                      const auto name = rel.generic_string();
                                      if (name == kManifest)
                                          return true;
                                      if (options.copyAssetsFrom &&
                                          std::any_of(kAssetFolders.begin(), kAssetFolders.end(),
                                                      [&](const char* folder) { return *rel.begin() == folder; }))
                                          return true;
                                      for (const auto& extra : options.extraFiles)
                                          if (extra.first == name)
                                              return true;
                                      return std::any_of(chunks.begin(), chunks.end(),
                                                         [&](const Chunk& c) { return c.file == name; });
                                  });
        ! r)
        return r;

    cbor::Value manifest(cbor::Map {});
    manifest.set(1, kBundleFormat);
    manifest.set(2, kBundleSchema);
    manifest.set(3, options.appVersion);
    cbor::Array list;
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.file < b.file; });
    for (const auto& e : entries)
        list.push_back(entryValue(e));
    manifest.set(4, std::move(list));
    const auto manifestBytes = cbor::encode(manifest);
    if (auto r = writer.writeFile(std::string(kManifest), view(manifestBytes)); ! r)
        return r;
    return writer.commit();
}

Result<OpenedProject> openBundle(const fs::path& bundle, const OpenOptions& options)
{
    OpenedProject out;
    out.recovery = AtomicWriter::recover(bundle).actions; // an interrupted save of this bundle is finished first
    auto manifest = readManifest(bundle);
    if (! manifest)
        return base::Result<OpenedProject>::failure(manifest.error().message, manifest.error().detail);
    const auto& m = manifest.value();
    const auto newer = [&](const std::string& what)
    {
        if (! out.readOnly)
            out.readOnly = true, out.readOnlyReason = "This project was saved by a newer freesp16 (" +
                                                      (m.app.empty() ? std::string("unknown version") : m.app) +
                                                      "): it opens read-only (" + what + ")";
    };
    if (m.schema > kBundleSchema)
        newer("bundle schema " + std::to_string(m.schema));

    // Every member at its own default, not newProject(): the chunks are sparse against those defaults (a track set
    // back to palette colour 0 is stored as "nothing", and must not reopen with newProject()'s colour).
    out.project = std::make_unique<model::Project>();

    // One chunk into its target, with its own report (chunks decode in parallel). A chunk without this app's writer mark
    // goes to the adapter first (services/universal): its bytes are kept and decoded again once the adapter has seen
    // every such chunk and decided what wrote them, so no more than one chunk's tree is held per thread.
    struct Part
    {
        DecodeReport report;
        std::string newer; // the chunk's schema is newer than this build
        cbor::Bytes held;  // a foreign chunk's bytes, for the second pass
        bool foreign = false;
    };
    const auto read = [&](std::string_view file, int knownSchema, const std::string& path,
                          Part& part) -> std::optional<cbor::Value>
    {
        const auto* e = m.find(file);
        if (e == nullptr)
        {
            part.report.warn(path, std::string(file) + " is missing (defaults kept)");
            return std::nullopt;
        }
        if (e->schema > knownSchema)
            part.newer = std::string(file) + " schema " + std::to_string(e->schema);
        auto bytes = base::os::readFile((bundle / file).string(), 64u << 20);
        if (! bytes)
        {
            part.report.warn(path, std::string(file) + " cannot be read (defaults kept): " + bytes.error().detail);
            return std::nullopt;
        }
        if (bytes.value().size() != e->size || crc32c(bytes.value()) != e->crc)
            part.report.warn(path, std::string(file) + " does not match its checksum (damaged)");
        auto v = cbor::decode(bytes.value());
        if (! v)
        {
            part.report.warn(path, std::string(file) + " is damaged (defaults kept): " + v.error().detail);
            return std::nullopt;
        }
        if (options.adapter != nullptr && ! writtenByThisApp(e->raw))
        {
            part.foreign = true;
            part.held = std::move(bytes.value());
        }
        return std::move(v.value());
    };
    const auto load = [&](int chunk, std::string_view file, int knownSchema, const std::string& path, auto& target,
                          Part& part)
    {
        auto v = read(file, knownSchema, path, part);
        if (! v)
            return;
        if (part.foreign)
            options.adapter->observe(chunk, *v);
        else
        {
            if (options.adapter != nullptr)
                options.adapter->marked(chunk);
            fromCbor(*v, target, part.report, path);
        }
    };
    const auto convert = [&](int chunk, const std::string& path, auto& target, Part& part)
    {
        if (! part.foreign)
            return;
        auto v = cbor::decode(part.held);
        part.held = {};
        if (! v)
            return; // decoded once already: cannot fail
        options.adapter->convert(chunk, v.value());
        fromCbor(v.value(), target, part.report, path);
    };

    // project.cbor first (it is small), then the scenes, each into its own Scene, on up to `threads` threads.
    std::array<Part, 1 + base::kScenes> parts {};
    load(-1, kProjectChunk, kProjectSchema, "", *out.project, parts[0]);
    const auto sceneLoop = [&](auto&& each)
    {
        std::atomic<int> next {0};
        const auto work = [&]
        {
            for (int s; (s = next.fetch_add(1)) < base::kScenes;)
                each(s, "scenes[" + std::to_string(s) + "]", out.project->scenes[static_cast<std::size_t>(s)],
                     parts[static_cast<std::size_t>(s) + 1]);
        };
        const int threads = std::clamp(options.threads > 0 ? options.threads : base::os::coreCount(), 1, 4);
        std::vector<base::os::Thread> helpers;
        for (int i = 1; i < threads; ++i)
            if (auto t = base::os::Thread::start({.name = "open"}, work))
                helpers.push_back(std::move(t.value()));
        work();
        for (auto& h : helpers)
            h.join();
    };
    sceneLoop([&](int s, const std::string& path, model::Scene& scene, Part& part)
              { load(s, sceneChunkName(s), kSceneSchema, path, scene, part); });
    const bool anyForeign = std::any_of(parts.begin(), parts.end(), [](const Part& p) { return p.foreign; });
    if (anyForeign)
    {
        options.adapter->decide();
        convert(-1, "", *out.project, parts[0]);
        sceneLoop([&](int s, const std::string& path, model::Scene& scene, Part& part) { convert(s, path, scene, part); });
    }
    // Schema 1 kept SWING as 50–75 (50 = straight, the default, so never stored): now the shown 0–75.
    if (const auto* e = m.find(kProjectChunk); e != nullptr && e->schema < 2 && out.project->settings.swing > 0)
        out.project->settings.swing = std::max(0, 2 * (out.project->settings.swing - 50));
    if (anyForeign)
        options.adapter->finish(*out.project);

    for (auto& part : parts)
    {
        if (! part.newer.empty())
            newer(part.newer);
        for (auto& w : part.report.warnings)
            if (out.report.warnings.size() < 200)
                out.report.warnings.push_back(std::move(w));
        out.report.unknownFields += part.report.unknownFields;
    }
    return out;
}
} // namespace services::store
