#pragma once

#include <cstdint>

namespace edrt {

// Change detection for HLSL / config files: unchanged only if both size and mtime are the same.
// The caller is responsible for reading size and mtime; this stays a pure function for unit testing.
bool shader_stamp_changed(uint64_t size, uint64_t mtime, uint64_t prev_size, uint64_t prev_mtime);

}  // namespace edrt
