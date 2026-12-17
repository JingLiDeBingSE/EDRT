#pragma once

#include <edrt/logic_api.hpp>

// For the logic module only: the services table the host passes in at init(). log_logic.cpp and paths_logic.cpp
// both get it from here -- the logic module has no other way to obtain its module handle or ReShade's base path.
namespace edrt::detail {

inline const HostServices* g_host_services = nullptr;

inline const HostServices* host_services() { return g_host_services; }

}  // namespace edrt::detail
