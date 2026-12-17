#include <edrt/hash.hpp>
#include <edrt/stamp.hpp>

#include "edrt_test.hpp"

// Expected values come from an independent Python implementation (FNV-1 order: multiply by the prime first, then XOR, seed 0),
// matching EDAA's shader_hash; this is not standard FNV-1 (which uses an offset basis).
EDRT_TEST(hash_empty_is_seed) {
    EDRT_CHECK_EQ(edrt::shader_hash("", 0), 0x0000000000000000ull);
}

EDRT_TEST(hash_single_byte) {
    const char byte = 0x41;
    EDRT_CHECK_EQ(edrt::shader_hash(&byte, 1), 0x0000000000000041ull);
}

EDRT_TEST(hash_four_bytes) {
    const unsigned char bytes[] = {0x4d, 0x5a, 0x90, 0x00};
    EDRT_CHECK_EQ(edrt::shader_hash(bytes, sizeof(bytes)), 0x99fdf30178f0fae5ull);
}

// Two bytes, specifically to distinguish "multiply then XOR" from "XOR then multiply"
EDRT_TEST(hash_two_bytes_multiply_order) {
    const unsigned char bytes[] = {0x41, 0x42};
    EDRT_CHECK_EQ(edrt::shader_hash(bytes, sizeof(bytes)), 0x0000410000006e31ull);
}

// Hot reload: the shader is unchanged only if both file size and modification time are unchanged
EDRT_TEST(stamp_unchanged) {
    EDRT_CHECK_TRUE(!edrt::shader_stamp_changed(1024, 123456, 1024, 123456));
}

EDRT_TEST(stamp_size_changed) {
    EDRT_CHECK_TRUE(edrt::shader_stamp_changed(2048, 123456, 1024, 123456));
}

EDRT_TEST(stamp_mtime_changed) {
    EDRT_CHECK_TRUE(edrt::shader_stamp_changed(1024, 123457, 1024, 123456));
}
