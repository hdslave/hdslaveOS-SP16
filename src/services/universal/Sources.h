// UNIVERSAL PROJECT LOADING: what each source app's rules file provides (sources/*.cpp, one file per app) and the one
// table that ties them together (Sources.cpp). README.md beside this file says how to update a file when its app
// changes. Internal to services/universal.
#pragma once

#include "model/Scene.h"
#include "services/store/Cbor.h"
#include "services/universal/Universal.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace services::universal
{
// What a chunk's content shows of the app that wrote it last (Detect.cpp asks every app's file).
struct Trace
{
    bool hdslaveOs = false;     // a member only this app writes
    bool family = false;        // a shape only freesp16 and LiveSP16 write (a save by this app would have dropped it)
    bool familyCarried = false; // a member of theirs this app keeps unread (this app may have saved the chunk since)
    bool freesp16 = false;      // a shape only freesp16 writes
    bool liveSp16 = false;      // a shape only LiveSP16 writes
    bool strong() const noexcept { return family || freesp16 || liveSp16; }
};
Trace traceOf(int chunk, const store::cbor::Value& value); // chunk -1: project.cbor
void hdslaveOsTrace(int chunk, const store::cbor::Value& value, Trace& trace);

// Where an app keeps its bundles, relative to a root (a volume's mount point, the folder the apps' desktop data folders
// share), and the data folder its "$Lib/" sample paths are relative to: its data folder as the boot menu binds it
// (<id>-data/<id>), as a desktop build keeps it (<id>), and its SAVE TO USB folder.
struct SourceFolder
{
    App app;
    std::string_view projects; // a folder of <name>.sixteen bundles
    std::string_view library;  // the app's data folder ($Lib) for those bundles
};
std::span<const SourceFolder> sourceFolders() noexcept;
// The folder entry `bundle` is in, and the root it is below.
struct FolderMatch
{
    const SourceFolder* folder = nullptr;
    std::filesystem::path root;
};
FolderMatch folderOf(const std::filesystem::path& bundle);

// Report texts, as the screens name things: "SCENE 3", "SCENE 3 › TRACK 5".
std::string sceneWhere(int scene);
std::string trackWhere(int scene, int track);

namespace sources
{
// freesp16 and LiveSP16 together (sources/Freesp16Family.cpp): what both changed the same way.
void familyTrace(int chunk, const store::cbor::Value&, Trace&);
void familyRaw(int chunk, store::cbor::Value&, Report&);
void familyScene(model::Scene&, int scene, Report&);
// freesp16 alone (sources/Freesp16.cpp).
void freesp16Trace(int chunk, const store::cbor::Value&, Trace&);
void freesp16Raw(int chunk, store::cbor::Value&, Report&);
void freesp16Scene(model::Scene&, int scene, Report&);
// LiveSP16 alone (sources/LiveSp16.cpp).
void liveSp16Trace(int chunk, const store::cbor::Value&, Trace&);
void liveSp16Raw(int chunk, store::cbor::Value&, Report&);
void liveSp16Scene(model::Scene&, int scene, Report&);
} // namespace sources

// The rules for a chunk `app` wrote (Sources.cpp). The chunk's tree is converted before it is decoded (tags and shapes
// the apps put in different places), the decoded scene after (laws: values whose meaning changed). Freesp16Family runs
// both apps' own rules too: each acts only on shapes its app writes. HdslaveOs and Sp16App change nothing here.
void convertRaw(App, int chunk, store::cbor::Value&, Report&);
void convertScene(App, model::Scene&, int scene, Report&);
} // namespace services::universal
