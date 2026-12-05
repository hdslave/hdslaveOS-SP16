// The native project bundle (plan §11.1):
//
//   <name>.sixteen/
//     manifest.cbor            {1: format "freesp16-bundle", 2: bundle schema, 3: app version,
//                               4: [{1: chunk file, 2: chunk schema, 3: size, 4: crc32c}]}
//     project.cbor             the Project without its scenes
//     scene-01.cbor … scene-16.cbor
//     plugins/ samples/ source/ and any file a newer build added: carried over by every save, never read here
//
// Saves go through AtomicWriter (one complete bundle at every instant). A save names the dirty chunks: the others are
// hard-linked from the bundle as it is (autosave rewrites only what changed). A chunk whose schema is newer than this
// build opens the project read-only, with the reason. A chunk that fails its checksum or does not decode keeps the
// defaults for what it holds (one scene, not the project) and is reported. Worker threads only.
//
// freesp16, LiveSP16 and this app write the same manifest, so each chunk this app writes carries its writer in its
// manifest entry (5: "hdslaveOS-SP16", 6: the writer's chunk revision). The other apps keep an entry's extra keys when
// they carry a chunk over and drop them when they rewrite it, so an entry without the mark is a chunk another app (or a
// build before the mark) wrote last. A save rewrites every carried chunk that lacks the mark, from the open project.
// OpenOptions::adapter lets services/universal (UNIVERSAL PROJECT LOADING) read and convert those chunks.
#pragma once

#include "base/Result.h"
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <bitset>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace services::store
{
inline constexpr std::string_view kBundleFormat = "freesp16-bundle";
inline constexpr int kBundleSchema = 1;  // the manifest's layout
inline constexpr int kProjectSchema = 2; // project.cbor (2: SWING in % of a step, 0–75)
inline constexpr int kSceneSchema = 1;   // scene-NN.cbor
inline constexpr int kEntryWriterKey = 5;         // a manifest entry's writer
inline constexpr int kEntryWriterRevisionKey = 6; // … and the revision of its chunks' meaning
inline constexpr std::string_view kWriter = "hdslaveOS-SP16";
inline constexpr int kWriterRevision = 1;

// True when a manifest entry (as read) carries this app's writer mark.
bool writtenByThisApp(const cbor::Value& entry) noexcept;

// Reads and converts the chunks of a bundle another app wrote (services/universal). openBundle calls it with every
// chunk whose entry lacks this app's writer mark ("foreign" below): observe() on each (any thread, one call per chunk,
// never two at once for the same chunk; marked() instead for a chunk with the mark), then decide() once, then
// convert() on each foreign chunk right before it is decoded (any thread), then finish() with the decoded project. A
// chunk is -1 for project.cbor, else its scene. Nothing is called for a bundle without a foreign chunk but marked().
class ChunkAdapter
{
public:
    virtual ~ChunkAdapter() = default;
    virtual void marked(int chunk) = 0;
    virtual void observe(int chunk, const cbor::Value& value) = 0;
    virtual void decide() = 0;
    virtual void convert(int chunk, cbor::Value& value) = 0;
    virtual void finish(model::Project& project) = 0;
};

struct Dirty
{
    bool project = true;
    std::bitset<base::kScenes> scenes = std::bitset<base::kScenes>().set();
    static Dirty all() { return {}; }
    static Dirty none() { return {false, {}}; }
};

struct SaveOptions
{
    Dirty dirty = Dirty::all();
    std::string appVersion = "2";
    // Files written into the bundle beside the chunks (not in the manifest): the autosave copy's header.
    std::vector<std::pair<std::string, std::vector<std::byte>>> extraFiles {};
    // SAVE AS replaces samples and import files. An empty source means the project has never been saved.
    std::optional<std::filesystem::path> copyAssetsFrom {};
};

struct OpenedProject
{
    std::unique_ptr<model::Project> project;
    DecodeReport report;
    bool readOnly = false;      // a chunk is newer than this build: saving would lose what it does not understand
    std::string readOnlyReason; // for the user
    std::vector<std::string> recovery; // what start-of-open recovery did (an interrupted save finished)
};

std::string sceneChunkName(int scene); // "scene-01.cbor" … "scene-16.cbor"

base::Result<void> saveBundle(const model::Project& project, const std::filesystem::path& bundle,
                              const SaveOptions& options = {});
struct OpenOptions
{
    int threads = 0; // scene chunks decode on up to this many threads (0: the cores, at most 4)
    ChunkAdapter* adapter = nullptr; // reads the chunks another app wrote (nullptr: decoded as they are)
};
base::Result<OpenedProject> openBundle(const std::filesystem::path& bundle, const OpenOptions& options = {});

// The CRC-32C (Castagnoli) of a chunk, as the manifest stores it.
std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept;
} // namespace services::store
