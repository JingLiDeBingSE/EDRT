#pragma once

#include <string>

namespace edrt {

// ReShade's base path, with a trailing separator (ReShade 6.8's copy lacks it; appending directly yields
// "...elite-dangerous-odyssey-64edrt_motion.hlsl").
//
// The host and the logic module each have their own implementation: the host builds paths_host.cpp and
// uses reshade::get_reshade_base_path, the logic module builds paths_logic.cpp and uses
// HostServices::base_path passed in by the host's init().
std::string addon_base_path();

}  // namespace edrt
