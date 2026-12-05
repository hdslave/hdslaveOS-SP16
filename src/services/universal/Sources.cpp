// UNIVERSAL PROJECT LOADING: the source apps and their rules files. To add an app: an App value (Universal.h), its
// folders here, a sources/<App>.cpp with its trace and rules, its row in upstreams.tsv, and a case below.
#include "services/universal/Sources.h"

#include <vector>

namespace services::universal
{
std::span<const SourceFolder> sourceFolders() noexcept
{
    // freesp16: its boot-menu id and data folder are both "freesp16"; SAVE TO USB writes <stick>/freesp16-projects
    // (its samples stay in the stick's freesp16 data folder). LiveSP16: id "livesp16", no SAVE TO USB folder. A data
    // folder bound without the app's own subfolder (<id>-data/Projects) is listed too.
    static constexpr SourceFolder kFolders[] = {
        {App::Freesp16, "freesp16-data/freesp16/Projects", "freesp16-data/freesp16"},
        {App::Freesp16, "freesp16-data/Projects", "freesp16-data"},
        {App::Freesp16, "freesp16/Projects", "freesp16"},
        {App::Freesp16, "freesp16-projects", "freesp16-data/freesp16"},
        {App::LiveSp16, "livesp16-data/livesp16/Projects", "livesp16-data/livesp16"},
        {App::LiveSp16, "livesp16-data/Projects", "livesp16-data"},
        {App::LiveSp16, "livesp16/Projects", "livesp16"},
    };
    return kFolders;
}

FolderMatch folderOf(const std::filesystem::path& bundle)
{
    const auto parent = bundle.lexically_normal().parent_path();
    for (const auto& f : sourceFolders())
    {
        // parent ends with f.projects (compared by component): the root is what comes before
        const std::filesystem::path tail(f.projects);
        auto p = parent;
        bool match = true;
        std::vector<std::filesystem::path> parts(tail.begin(), tail.end());
        for (auto it = parts.rbegin(); it != parts.rend(); ++it)
        {
            if (p.filename() != *it)
            {
                match = false;
                break;
            }
            p = p.parent_path();
        }
        if (match)
            return {&f, p};
    }
    return {};
}

std::string sceneWhere(int scene) { return "SCENE " + std::to_string(scene + 1); }
std::string trackWhere(int scene, int track) { return sceneWhere(scene) + " › TRACK " + std::to_string(track + 1); }

void convertRaw(App app, int chunk, store::cbor::Value& value, Report& report)
{
    switch (app)
    {
        case App::Freesp16:
            sources::familyRaw(chunk, value, report);
            sources::freesp16Raw(chunk, value, report);
            break;
        case App::LiveSp16:
            sources::familyRaw(chunk, value, report);
            sources::liveSp16Raw(chunk, value, report);
            break;
        case App::Freesp16Family:
            sources::familyRaw(chunk, value, report);
            sources::freesp16Raw(chunk, value, report);
            sources::liveSp16Raw(chunk, value, report);
            break;
        case App::HdslaveOs:
        case App::Sp16App:
            break;
    }
}

void convertScene(App app, model::Scene& scene, int index, Report& report)
{
    switch (app)
    {
        case App::Freesp16:
            sources::familyScene(scene, index, report);
            sources::freesp16Scene(scene, index, report);
            break;
        case App::LiveSp16:
            sources::familyScene(scene, index, report);
            sources::liveSp16Scene(scene, index, report);
            break;
        case App::Freesp16Family:
            sources::familyScene(scene, index, report);
            sources::freesp16Scene(scene, index, report);
            sources::liveSp16Scene(scene, index, report);
            break;
        case App::HdslaveOs:
        case App::Sp16App:
            break;
    }
}
} // namespace services::universal
