#pragma once

namespace edrt {

// Write an INFO line to ReShade.log. Variadic arguments are formatted internally; ReShade's log::message only takes a finished string.
void edrt_log(const char* fmt, ...);

}  // namespace edrt
