// Logging outlet in the logic module. Formatting stays here; the host only writes the finished string to ReShade.log.
// Silently dropped while the host has not injected (or injection failed): losing a log line is far better than
// letting a pass blow up over logging.
#include <edrt/log.hpp>

#include <cstdarg>
#include <cstdio>

#include "logic_services.hpp"

namespace edrt {

void edrt_log(const char* fmt, ...) {
    const HostServices* host = detail::host_services();
    if (host == nullptr || host->log == nullptr) {
        return;
    }

    char buffer[512];

    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    host->log(buffer);
}

}  // namespace edrt
