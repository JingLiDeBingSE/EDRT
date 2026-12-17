#include <edrt/stamp.hpp>

namespace edrt {

bool shader_stamp_changed(uint64_t size, uint64_t mtime, uint64_t prev_size, uint64_t prev_mtime) {
    return size != prev_size || mtime != prev_mtime;
}

}  // namespace edrt
