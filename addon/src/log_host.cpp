// Logging outlet in the host: ReShade only recognizes the host's module handle, so logs from the logic module
// all go through HostServices::log, are forwarded here, and finally land in ReShade.log.
#include <edrt/log.hpp>

#include <cstdarg>
#include <cstdio>

#include <reshade.hpp>

namespace edrt {

void edrt_log(const char* fmt, ...) {
    char buffer[512];

    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    reshade::log::message(reshade::log::level::info, buffer);
}

}  // namespace edrt
