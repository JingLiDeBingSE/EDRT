// Base path in the host: only it is registered with ReShade, so it can ask for the real directory.
#include "paths.hpp"

#include <reshade.hpp>

namespace edrt {

std::string addon_base_path() {
    char base[512] = {};
    size_t size = sizeof(base);
    reshade::get_reshade_base_path(base, &size);

    std::string path(base);
    if (!path.empty() && path.back() != '\\' && path.back() != '/') {
        path += '\\';
    }
    return path;
}

}  // namespace edrt
