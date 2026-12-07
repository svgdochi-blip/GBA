#include "TexturePack.h"

#include <android/log.h>
#include <dirent.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr const char* kTag = "aGBA";
constexpr size_t kMaxDumpPerFrame = 64;

uint32_t hashTile(const uint8_t* data) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < TexturePack::kTileBytes; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

bool isBlank(const uint8_t* data) {
    uint64_t words[4];
    memcpy(words, data, sizeof(words));
    return (words[0] | words[1] | words[2] | words[3]) == 0;
}

bool parseName(const char* name, uint32_t* out) {
    if (strlen(name) != 12 || strcmp(name + 8, ".bin") != 0) {
        return false;
    }
    uint32_t value = 0;
    for (int i = 0; i < 8; ++i) {
        char c = name[i];
        uint32_t digit;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint32_t>(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | digit;
    }
    *out = value;
    return true;
}

std::vector<uint32_t> listHashes(const std::string& path) {
    std::vector<uint32_t> result;
    DIR* dir = opendir(path.c_str());
    if (!dir) {
        return result;
    }
    while (struct dirent* entry = readdir(dir)) {
        uint32_t hash;
        if (parseName(entry->d_name, &hash)) {
            result.push_back(hash);
        }
    }
    closedir(dir);
    return result;
}

std::string tilePath(const std::string& dir, uint32_t hash) {
    char name[32];
    snprintf(name, sizeof(name), "/%08x.bin", hash);
    return dir + name;
}

}  // namespace

void TexturePack::configure(const std::string& dir, bool dump, bool replace) {
    replacements.clear();
    seen.clear();
    dumpEnabled = false;
    baseDir.clear();
    if (dir.empty() || (!dump && !replace)) {
        return;
    }
    baseDir = dir;
    mkdir(dir.c_str(), 0775);
    mkdir((dir + "/dump").c_str(), 0775);
    mkdir((dir + "/replace").c_str(), 0775);
    dumpEnabled = dump;

    if (dump) {
        for (uint32_t hash : listHashes(dir + "/dump")) {
            seen.insert(hash);
        }
    }
    if (replace) {
        std::string replaceDir = dir + "/replace";
        for (uint32_t hash : listHashes(replaceDir)) {
            std::string path = tilePath(replaceDir, hash);
            struct stat info;
            if (stat(path.c_str(), &info) != 0 || info.st_size != static_cast<off_t>(kTileBytes)) {
                continue;
            }
            FILE* file = fopen(path.c_str(), "rb");
            if (!file) {
                continue;
            }
            std::array<uint8_t, kTileBytes> tile;
            if (fread(tile.data(), 1, kTileBytes, file) == kTileBytes) {
                replacements[hash] = tile;
            }
            fclose(file);
        }
    }
    __android_log_print(ANDROID_LOG_INFO, kTag, "Textures: dump=%d, %zu replacement(s), %zu known tile(s)",
                        dump ? 1 : 0, replacements.size(), seen.size());
}

bool TexturePack::writeDump(uint32_t hash, const uint8_t* tile) const {
    std::string path = tilePath(baseDir + "/dump", hash);
    FILE* file = fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }
    bool ok = fwrite(tile, 1, kTileBytes, file) == kTileBytes;
    fclose(file);
    return ok;
}

void TexturePack::process(uint8_t* vram, size_t size, size_t start) {
    size_t written = 0;
    for (size_t offset = start; offset + kTileBytes <= size; offset += kTileBytes) {
        uint8_t* tile = vram + offset;
        if (isBlank(tile)) {
            continue;
        }
        uint32_t hash = hashTile(tile);
        if (!replacements.empty()) {
            auto it = replacements.find(hash);
            if (it != replacements.end()) {
                memcpy(tile, it->second.data(), kTileBytes);
                continue;
            }
        }
        if (dumpEnabled && written < kMaxDumpPerFrame && seen.find(hash) == seen.end()) {
            if (!writeDump(hash, tile)) {
                __android_log_print(ANDROID_LOG_WARN, kTag, "Texture dump failed: %08x", hash);
            }
            seen.insert(hash);
            ++written;
        }
    }
}