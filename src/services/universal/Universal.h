// UNIVERSAL PROJECT LOADING (services/universal, README.md beside this file): opens the projects other SP-16 apps
// saved. freesp16, LiveSP16 and this app write the same native bundle (.sixteen, store/Bundle.h) and the same manifest,
// but their field tables and value laws have drifted apart since they forked, so a bundle another app saved is read
// here through that app's rules (sources/*.cpp, one file per app, each pinned to the upstream revision it was written
// against). SP-16 APP's projects are stock .prj files with its own extras: the stock importer reads them and hands its
// extras to sp16app/TristanSidecar.h.
//
//   OpenAdapter       store::ChunkAdapter for openBundle: the chunks without this app's writer mark are recognised
//                     (the folder they were found in, else their content) and converted before they are decoded
//   importBundle      OPEN of a bundle in another app's folder: copied into this app's projects folder as a new
//                     project, converted, saved as this app's (every chunk marked), its library samples relinked
//   otherAppProjects  the bundles in the other apps' folders on the volumes, for OPEN's list
//
// Everything here runs on a worker or the message thread (file I/O), never on the audio thread.
#pragma once

#include "base/Result.h"
#include "services/library/Locations.h"
#include "services/store/Bundle.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace services::universal
{
// What wrote a chunk. Freesp16Family: freesp16 or LiveSP16 when nothing tells which (they share every rule but the
// ones that leave their own trace, so both sets apply).
enum class App : std::uint8_t { HdslaveOs, Freesp16, LiveSp16, Freesp16Family, Sp16App };

std::string_view displayName(App) noexcept; // "freesp16", "LiveSP16", "hdslaveOS-SP16", "freesp16 or LiveSP16", "SP-16 APP"
std::string_view badge(App) noexcept;       // OPEN's location badge: "FREESP16", "LIVESP16", …

// One thing a conversion did not carry over one to one.
enum class Severity : std::uint8_t
{
    Info,   // kept differently but exactly (moved to another field, recomputed in this app's units)
    Approx, // the nearest value this app has
    Lost    // this app has nothing for it
};
struct Note
{
    Severity severity = Severity::Info;
    std::string where; // "Scene 3 › Track 5"
    std::string what;  // "ATTACK 1.00 s plays 0.99 s"
};

struct Report
{
    App source = App::HdslaveOs; // what wrote the converted chunks (HdslaveOs: nothing was converted)
    std::string basis;           // how that was decided, for the report ("the folder it was in", "its content")
    int convertedChunks = 0;
    std::vector<Note> notes;     // the first kMaxNotes; `dropped` counts the rest
    int dropped = 0;
    static constexpr std::size_t kMaxNotes = 400;

    void add(Severity, std::string where, std::string what);
    void merge(const Report& other); // other's notes after these (the cap applies to the sum)
    int count(Severity) const noexcept;
    bool converted() const noexcept { return convertedChunks > 0; }
    std::string text() const; // the whole report, one note a line (source/universal-import.txt)
    std::string summary() const; // one line for the log: who wrote it and how many notes of each kind
};

// openBundle's adapter. `hint`: what wrote the bundle, when the caller knows (the other app's folder it was in); a hint
// of HdslaveOs reads every chunk as it is. Without one the chunks' content decides (Detect.cpp); a bundle that shows no
// other app's trace reads as this app's, as every bundle did before this facility.
class OpenAdapter final : public store::ChunkAdapter
{
public:
    explicit OpenAdapter(std::optional<App> hint = std::nullopt);
    ~OpenAdapter() override;
    OpenAdapter(const OpenAdapter&) = delete;
    OpenAdapter& operator= (const OpenAdapter&) = delete;

    void marked(int chunk) override;
    void observe(int chunk, const store::cbor::Value& value) override;
    void decide() override;
    void convert(int chunk, store::cbor::Value& value) override;
    void finish(model::Project& project) override;

    const Report& report() const noexcept { return report_; }
    App chunkSource(int chunk) const noexcept; // after decide(): what chunk -1 (project) / 0–15 (scenes) was read as

private:
    struct State;
    std::unique_ptr<State> state_;
    Report report_;
};

// A bundle in another app's folder.
struct OtherProject
{
    std::string name;
    std::filesystem::path path;
    App app = App::Freesp16;
    std::int64_t modifiedSeconds = 0;
};
// The bundles in the other apps' folders below each root (a volume's mount point, the folder the apps' desktop data
// folders share), newest first. `ownProjects` (this app's projects folder) is never listed.
std::vector<OtherProject> otherAppProjects(std::span<const std::filesystem::path> roots,
                                           const std::filesystem::path& ownProjects);
// The app whose folder `bundle` is in (sources' folder table), nullopt for any other place.
std::optional<App> appOfFolder(const std::filesystem::path& bundle);

struct ImportOptions
{
    std::optional<App> hint {};     // what wrote it (appOfFolder when not given)
    library::SampleRoots roots {};  // this app's sample roots: a relinked library sample gets its model path in them
};
// OPEN of a bundle another app saved: `source` is copied to `dest` (which must not exist), read through OpenAdapter,
// saved as this app's bundle and its report written to dest/source/universal-import.txt. The other app's library
// samples ($Lib/… of its own data folder) are relinked to where they are. `source` is never written.
base::Result<Report> importBundle(const std::filesystem::path& source, const std::filesystem::path& dest,
                                  const ImportOptions& options = {});

inline constexpr std::string_view kReportFile = "source/universal-import.txt";
} // namespace services::universal
