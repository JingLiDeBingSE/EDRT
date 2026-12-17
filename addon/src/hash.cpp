#include <edrt/hash.hpp>

namespace edrt {

uint64_t shader_hash(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint64_t hash = 0;
    for (std::size_t i = 0; i < size; ++i) {
        hash *= 0x100000001B3ull;
        hash ^= bytes[i];
    }
    return hash;
}

}  // namespace edrt
