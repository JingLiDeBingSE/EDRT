// Base path in the logic module: only trust the copy handed down by the host's init() (already registered with ReShade).
// Returns an empty string while the host has not injected; paths built by callers then point at missing files and
// each falls back to its default.
#include "paths.hpp"

#include "logic_services.hpp"

namespace edrt {

std::string addon_base_path() {
    const HostServices* host = detail::host_services();
    if (host == nullptr || host->base_path == nullptr) {
        return {};
    }
    return host->base_path;
}

}  // namespace edrt
