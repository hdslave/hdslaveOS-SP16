// UNIVERSAL PROJECT LOADING › SP-16 APP (tristantinus's SP-16 APP; revision in ../upstreams.tsv): its projects are
// stock .prj files whose nodes carry its extras as extra properties and children, with a copy of those extras in
// <name>.prj.sp16x when it saved any. The stock importer (services/interop/sp16) reads the stock tree and calls these
// with it; they live in that importer's namespace because they extend its tree. Only SP-16 APP's own-design features
// are read (ported with its author's permission).
#pragma once

#include "services/interop/sp16/ProjectSidecar.h"

namespace services::interop::sp16
{
inline constexpr std::size_t kTristanSidecarMaxChildren = 16384;

// Returns the count of supported extensions restored to the native project.
Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project&);
int restoreTristanInline(const Node& stock, model::Project&);
}
