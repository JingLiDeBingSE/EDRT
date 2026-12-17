#pragma once
#include <cstddef>
#include <cstdint>

namespace edrt {

// 3Dmigoto shader hash: FNV-1 order (multiply by 0x100000001B3 first, then XOR the single byte), seed 0.
// Note this is not standard FNV-1 (which starts from the offset basis); we must keep this convention
// to match ED shader hashes (e.g. the cockpit HUD's 0xb4523c39a461fd35).
uint64_t shader_hash(const void* data, std::size_t size);

}  // namespace edrt
