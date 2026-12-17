#include "config.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <edrt/log.hpp>
#include <edrt/stamp.hpp>
#include "paths.hpp"

namespace edrt {

namespace {

Config g_config;
uint64_t g_stamp_size = 0;
uint64_t g_stamp_time = 0;
bool g_read_once = false;

// One `Key=Value` per line; unrecognized keys are ignored (so adding a parameter later needs no logic changes outside here).
void read_config(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return;
    }

    char line[256];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        // Skip the UTF-8 BOM: in files written with a BOM the first line's key fails to parse (observed: DebugView=0 was swallowed)
        const char* text = line;
        if (static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF) {
            text += 3;
        }

        char key[64] = {};
        int value_at = 0;
        if (std::sscanf(text, " %63[A-Za-z0-9_] = %n", key, &value_at) != 1 || value_at <= 0) {
            continue;
        }

        // HudShaderHash's value is a semicolon-separated list of hex hashes, parsed separately; other keys use numeric parsing.
        if (std::strcmp(key, "HudShaderHash") == 0) {
            g_config.hud_hash_count = 0;
            const char* cursor = text + value_at;
            while (*cursor != '\0' && g_config.hud_hash_count < kMaxHudHashes) {
                while (*cursor == ';' || std::isspace(static_cast<unsigned char>(*cursor)) != 0) {
                    ++cursor;
                }
                if (std::isxdigit(static_cast<unsigned char>(*cursor)) == 0) {
                    break;
                }
                char* end = nullptr;
                const unsigned long long hash = std::strtoull(cursor, &end, 16);
                if (end == cursor) {
                    break;
                }
                if (hash != 0) {
                    g_config.hud_hashes[g_config.hud_hash_count++] = hash;
                }
                cursor = end;
            }
            continue;
        }

        // VelocityResolution's value is a string (half / full), parsed separately; other keys use numeric parsing.
        if (std::strcmp(key, "VelocityResolution") == 0) {
            char word[16] = {};
            if (std::sscanf(text + value_at, " %15[A-Za-z]", word) == 1) {
                g_config.velocity_full = word[0] == 'f' || word[0] == 'F';
            }
            continue;
        }

        float value = 0.0f;
        if (std::sscanf(text, " %63[A-Za-z0-9_] = %f", key, &value) != 2) {
            continue;
        }

        if (std::strcmp(key, "VelocityScale") == 0) {
            g_config.velocity_scale = value;
        } else if (std::strcmp(key, "DebugView") == 0) {
            g_config.debug_view = value != 0.0f;
        } else if (std::strcmp(key, "BlurTaps") == 0) {
            g_config.blur_taps = value;
        } else if (std::strcmp(key, "BlurStrength") == 0) {
            g_config.blur_strength = value;
        } else if (std::strcmp(key, "CockpitMaskMeters") == 0) {
            g_config.cockpit_mask_meters = value;
        } else if (std::strcmp(key, "HudBlur") == 0) {
            g_config.hud_blur = value != 0.0f;
        } else if (std::strcmp(key, "LogPipelines") == 0) {
            g_config.log_pipelines = value != 0.0f;
        } else if (std::strcmp(key, "CameraShift") == 0) {
            g_config.camera_shift = static_cast<int>(value);
            g_config.camera_shift_set = true;
        } else if (std::strcmp(key, "DepthFormat") == 0) {
            g_config.depth_format = static_cast<int>(value);
        }
    }
    std::fclose(file);

    edrt_log("EDRT: edrt.cfg read (VelocityScale=%.2f DebugView=%d BlurTaps=%.0f BlurStrength=%.2f "
             "CockpitMaskMeters=%.1f HudBlur=%d HudShaderHash=%d VelocityResolution=%s LogPipelines=%d)",
             g_config.velocity_scale, g_config.debug_view ? 1 : 0, g_config.blur_taps,
             g_config.blur_strength, g_config.cockpit_mask_meters, g_config.hud_blur ? 1 : 0,
             g_config.hud_hash_count, g_config.velocity_full ? "full" : "half", g_config.log_pipelines ? 1 : 0);
}

// Take the key name from a line (skipping BOM, leading whitespace, and whitespace around the equals sign); non-Key=... lines return an empty string.
std::string key_of_line(const std::string& line) {
    std::size_t i = 0;
    if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
        static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
        i = 3;
    }
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
        ++i;
    }
    const std::size_t start = i;
    while (i < line.size() && (std::isalnum(static_cast<unsigned char>(line[i])) != 0 || line[i] == '_')) {
        ++i;
    }
    if (i == start) {
        return {};
    }
    std::string key = line.substr(start, i - start);
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
        ++i;
    }
    if (i >= line.size() || line[i] != '=') {
        return {};
    }
    return key;
}

// Known keys are re-serialized from current in-memory values; unknown keys return false (kept as-is in the file).
bool serialize_key(const std::string& key, std::string& out) {
    char buf[64] = {};
    if (key == "VelocityScale") {
        std::snprintf(buf, sizeof(buf), "%.3f", g_config.velocity_scale);
        out = std::string("VelocityScale=") + buf;
    } else if (key == "DebugView") {
        out = std::string("DebugView=") + (g_config.debug_view ? "1" : "0");
    } else if (key == "BlurTaps") {
        std::snprintf(buf, sizeof(buf), "%.0f", g_config.blur_taps);
        out = std::string("BlurTaps=") + buf;
    } else if (key == "BlurStrength") {
        std::snprintf(buf, sizeof(buf), "%.3f", g_config.blur_strength);
        out = std::string("BlurStrength=") + buf;
    } else if (key == "CockpitMaskMeters") {
        std::snprintf(buf, sizeof(buf), "%.1f", g_config.cockpit_mask_meters);
        out = std::string("CockpitMaskMeters=") + buf;
    } else if (key == "HudBlur") {
        out = std::string("HudBlur=") + (g_config.hud_blur ? "1" : "0");
    } else if (key == "HudShaderHash") {
        out = "HudShaderHash=";
        for (int i = 0; i < g_config.hud_hash_count; ++i) {
            std::snprintf(buf, sizeof(buf), "%s0x%016llx", i == 0 ? "" : ";",
                          static_cast<unsigned long long>(g_config.hud_hashes[i]));
            out += buf;
        }
    } else if (key == "VelocityResolution") {
        out = std::string("VelocityResolution=") + (g_config.velocity_full ? "full" : "half");
    } else if (key == "LogPipelines") {
        out = std::string("LogPipelines=") + (g_config.log_pipelines ? "1" : "0");
    } else if (key == "CameraShift") {
        if (!g_config.camera_shift_set) {
            return false;  // never configured, so don't append it to the file
        }
        std::snprintf(buf, sizeof(buf), "%d", g_config.camera_shift);
        out = std::string("CameraShift=") + buf;
    } else if (key == "DepthFormat") {
        std::snprintf(buf, sizeof(buf), "%d", g_config.depth_format);
        out = std::string("DepthFormat=") + buf;
    } else {
        return false;
    }
    return true;
}

}  // namespace

const Config& config() { return g_config; }

Config& mutable_config() { return g_config; }

void config_save() {
    const std::string path = addon_base_path() + "edrt.cfg";
    std::vector<std::string> lines;
    std::vector<std::string> present;

    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file != nullptr) {
        char line[512];
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            std::string text(line);
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            const std::string key = key_of_line(text);
            std::string replacement;
            if (!key.empty() && serialize_key(key, replacement)) {
                text = replacement;
                present.push_back(key);
            }
            lines.push_back(text);
        }
        std::fclose(file);
    }

    // Known keys not yet in the file are appended at the end (yielding a complete config). CameraShift is written only if it was configured.
    static const char* const kKeys[] = {"VelocityScale",    "DebugView",  "BlurTaps",   "BlurStrength",
                                        "CockpitMaskMeters", "HudBlur",   "HudShaderHash", "VelocityResolution",
                                        "LogPipelines",    "CameraShift", "DepthFormat"};
    for (const char* key : kKeys) {
        bool found = false;
        for (const std::string& k : present) {
            if (k == key) {
                found = true;
                break;
            }
        }
        std::string replacement;
        if (!found && serialize_key(key, replacement)) {
            lines.push_back(replacement);
        }
    }

    std::FILE* out = std::fopen(path.c_str(), "wb");
    if (out == nullptr) {
        edrt_log("EDRT: cannot write %s", path.c_str());
        return;
    }
    for (const std::string& l : lines) {
        std::fputs(l.c_str(), out);
        std::fputc('\n', out);
    }
    std::fclose(out);

    // We wrote the file ourselves: refresh the stamp so the next frame's config_poll sees "unchanged" and
    // does not re-read the values just written (avoids the "panel edit -> poll overwrites -> write again" jitter).
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (!ec) {
        const auto time = std::filesystem::last_write_time(path, ec);
        if (!ec) {
            g_stamp_size = static_cast<uint64_t>(size);
            g_stamp_time = static_cast<uint64_t>(time.time_since_epoch().count());
            g_read_once = true;
        }
    }
}

void config_poll() {
    const std::string path = addon_base_path() + "edrt.cfg";

    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        return;  // no config file: keep the defaults
    }

    const auto time = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return;
    }
    const uint64_t mtime = static_cast<uint64_t>(time.time_since_epoch().count());

    if (g_read_once && !shader_stamp_changed(size, mtime, g_stamp_size, g_stamp_time)) {
        return;
    }

    g_read_once = true;
    g_stamp_size = size;
    g_stamp_time = mtime;
    read_config(path);
}

}  // namespace edrt
