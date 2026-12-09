#include "TextureDump.h"

#include <android/log.h>
#include <dirent.h>
#include <sys/stat.h>
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr const char* kTag = "aGBA";
constexpr uint32_t kIo = 0x04000000;
constexpr uint32_t kPalette = 0x05000000;
constexpr uint32_t kVram = 0x06000000;
constexpr uint32_t kOam = 0x07000000;
constexpr uint32_t kBgTileLimit = 0x10000;
constexpr uint32_t kObjBase = 0x10000;
constexpr uint32_t kVramSize = 0x18000;
constexpr size_t kMaxDumpPerFrame = 48;
constexpr unsigned kDumpFrameInterval = 6;

uint64_t makeKey(bool depth8, uint32_t hash) {
    return (static_cast<uint64_t>(depth8 ? 8 : 4) << 32) | hash;
}

uint32_t hashTile(const uint8_t* data, size_t length) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

uint32_t toArgb(uint16_t color, bool transparent) {
    uint32_t r = color & 31;
    uint32_t g = (color >> 5) & 31;
    uint32_t b = (color >> 10) & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 3) | (g >> 2);
    b = (b << 3) | (b >> 2);
    return ((transparent ? 0u : 255u) << 24) | (r << 16) | (g << 8) | b;
}

std::string fileName(bool depth8, uint32_t hash) {
    char name[32];
    snprintf(name, sizeof(name), "%dbpp_%08x.png", depth8 ? 8 : 4, hash);
    return name;
}

bool parseName(const char* name, bool* depth8, uint32_t* hash) {
    if (strlen(name) != 17 || strcmp(name + 13, ".png") != 0 || strncmp(name + 1, "bpp_", 4) != 0) {
        return false;
    }
    if (name[0] == '4') {
        *depth8 = false;
    } else if (name[0] == '8') {
        *depth8 = true;
    } else {
        return false;
    }
    uint32_t value = 0;
    for (int i = 0; i < 8; ++i) {
        char c = name[5 + i];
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
    *hash = value;
    return true;
}

void makeDirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            mkdir(path.substr(0, i).c_str(), 0775);
        }
    }
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void putChunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, uint32_t length) {
    put32(out, length);
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    if (length) {
        out.insert(out.end(), data, data + length);
    }
    uLong crc = crc32(0L, out.data() + start, 4 + length);
    put32(out, static_cast<uint32_t>(crc));
}

// PNG RGBA 8-bit tanpa interlace. rgba = size*size*4 byte (R,G,B,A).
bool writePng(const std::string& path, int size, const uint8_t* rgba) {
    const size_t stride = static_cast<size_t>(size) * 4;
    std::vector<uint8_t> raw((stride + 1) * size);
    for (int y = 0; y < size; ++y) {
        raw[(stride + 1) * y] = 0;
        memcpy(&raw[(stride + 1) * y + 1], rgba + stride * y, stride);
    }
    uLongf packedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> packed(packedSize);
    if (compress2(packed.data(), &packedSize, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        return false;
    }
    std::vector<uint8_t> out;
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    out.insert(out.end(), signature, signature + 8);
    std::vector<uint8_t> header;
    put32(header, static_cast<uint32_t>(size));
    put32(header, static_cast<uint32_t>(size));
    header.push_back(8);  // kedalaman bit
    header.push_back(6);  // RGBA
    header.push_back(0);
    header.push_back(0);
    header.push_back(0);
    putChunk(out, "IHDR", header.data(), static_cast<uint32_t>(header.size()));
    putChunk(out, "IDAT", packed.data(), static_cast<uint32_t>(packedSize));
    putChunk(out, "IEND", nullptr, 0);

    FILE* file = fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }
    bool ok = fwrite(out.data(), 1, out.size(), file) == out.size();
    fclose(file);
    return ok;
}

}  // namespace

void TextureDump::configure(const std::string& dir, bool dump, bool replace, int newScale) {
    std::lock_guard<std::mutex> lock(mutex);
    replacements.clear();
    seen.clear();
    baseDir.clear();
    dumpEnabled = false;
    replaceEnabled = false;
    frameCounter = 0;
    scale = std::min(8, std::max(1, newScale));
    if (dir.empty() || (!dump && !replace)) {
        return;
    }
    baseDir = dir;
    makeDirs(dir + "/dump");
    makeDirs(dir + "/replace");
    dumpEnabled = dump;
    replaceEnabled = replace;
    if (dump) {
        if (DIR* handle = opendir((dir + "/dump").c_str())) {
            while (struct dirent* entry = readdir(handle)) {
                bool depth8;
                uint32_t hash;
                if (parseName(entry->d_name, &depth8, &hash)) {
                    seen.insert(makeKey(depth8, hash));
                }
            }
            closedir(handle);
        }
    }
    __android_log_print(ANDROID_LOG_INFO, kTag, "Textures: dump=%d replace=%d scale=%d known=%zu",
                        dump ? 1 : 0, replace ? 1 : 0, scale, seen.size());
}

bool TextureDump::addReplacement(int depth, uint32_t hash, int size, const uint32_t* argb) {
    if ((depth != 4 && depth != 8) || size < 8 || size > 256 || size % 8 != 0 || !argb) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (!replaceEnabled) {
        return false;
    }
    Replacement& entry = replacements[makeKey(depth == 8, hash)];
    entry.size = size;
    entry.argb.assign(argb, argb + static_cast<size_t>(size) * size);
    return true;
}

bool TextureDump::active() const {
    std::lock_guard<std::mutex> lock(mutex);
    return dumpEnabled || (replaceEnabled && !replacements.empty());
}

size_t TextureDump::replacementCount() const {
    std::lock_guard<std::mutex> lock(mutex);
    return replacements.size();
}

size_t TextureDump::dumpedCount() const {
    std::lock_guard<std::mutex> lock(mutex);
    return seen.size();
}

void TextureDump::collectUses(Bus& bus, uint16_t dispcnt, std::unordered_map<uint32_t, Use>& uses) const {
    const unsigned mode = dispcnt & 7;
    auto add = [&uses](uint32_t address, bool depth8, bool obj, uint8_t bank) {
        const uint32_t length = depth8 ? 64 : 32;
        const uint32_t limit = obj ? kVramSize : kBgTileLimit;
        if (address + length > limit) {
            return;
        }
        uint32_t key = (address << 1) | (depth8 ? 1u : 0u);
        if (uses.find(key) == uses.end()) {
            uses[key] = Use{address, depth8, obj, bank};
        }
    };

    for (unsigned n = 0; n < 4; ++n) {
        if (!(dispcnt & (0x100u << n))) {
            continue;
        }
        const bool text = mode == 0 || (mode == 1 && n < 2);
        const bool affine = (mode == 1 && n == 2) || (mode == 2 && n >= 2);
        if (!text && !affine) {
            continue;
        }
        const uint16_t control = bus.read16(kIo + 0x08 + 2 * n);
        const uint32_t charBase = ((control >> 2) & 3) * 0x4000u;
        const uint32_t mapBase = ((control >> 8) & 0x1F) * 0x800u;
        const unsigned sizeBits = control >> 14;
        if (text) {
            const bool depth8 = (control & 0x80) != 0;
            const unsigned blocks = sizeBits == 0 ? 1 : (sizeBits == 3 ? 4 : 2);
            for (unsigned block = 0; block < blocks; ++block) {
                const uint32_t blockBase = mapBase + block * 0x800u;
                if (blockBase + 0x800 > kBgTileLimit) {
                    break;
                }
                for (unsigned i = 0; i < 1024; ++i) {
                    const uint16_t entry = bus.read16(kVram + blockBase + i * 2);
                    const uint32_t tile = entry & 0x3FF;
                    add(charBase + tile * (depth8 ? 64u : 32u), depth8, false, static_cast<uint8_t>(entry >> 12));
                }
            }
        } else {
            const unsigned dim = 16u << sizeBits;
            const unsigned count = dim * dim / 2;
            for (unsigned i = 0; i < count; ++i) {
                if (mapBase + i * 2 + 2 > kBgTileLimit) {
                    break;
                }
                const uint16_t pair = bus.read16(kVram + mapBase + i * 2);
                add(charBase + (pair & 0xFFu) * 64u, true, false, 0);
                add(charBase + (pair >> 8) * 64u, true, false, 0);
            }
        }
    }

    static const uint8_t kWidth[3][4] = {{1, 2, 4, 8}, {2, 4, 4, 8}, {1, 1, 2, 4}};
    static const uint8_t kHeight[3][4] = {{1, 2, 4, 8}, {1, 1, 2, 4}, {2, 4, 4, 8}};
    if (dispcnt & 0x1000) {
        const bool oneDimensional = (dispcnt & 0x40) != 0;
        for (unsigned i = 0; i < 128; ++i) {
            const uint16_t attr0 = bus.read16(kOam + i * 8);
            if ((attr0 & 0x0300) == 0x0200 || ((attr0 >> 10) & 3) == 3) {
                continue;
            }
            const unsigned shape = attr0 >> 14;
            if (shape > 2) {
                continue;
            }
            const uint16_t attr1 = bus.read16(kOam + i * 8 + 2);
            const uint16_t attr2 = bus.read16(kOam + i * 8 + 4);
            const unsigned size = attr1 >> 14;
            const unsigned tilesW = kWidth[shape][size];
            const unsigned tilesH = kHeight[shape][size];
            const bool depth8 = (attr0 & 0x2000) != 0;
            const unsigned base = attr2 & 0x3FF;
            if (mode >= 3 && base < 512) {
                continue;
            }
            const unsigned step = depth8 ? 2 : 1;
            for (unsigned ty = 0; ty < tilesH; ++ty) {
                for (unsigned tx = 0; tx < tilesW; ++tx) {
                    unsigned slot = oneDimensional ? base + (ty * tilesW + tx) * step : base + ty * 32 + tx * step;
                    slot &= 0x3FF;
                    add(kObjBase + slot * 32u, depth8, true, static_cast<uint8_t>(attr2 >> 12));
                }
            }
        }
    }
}

bool TextureDump::writeDump(const Use& use, uint32_t hash, const uint8_t* tile,
                            const std::vector<uint16_t>& palette) const {
    const int size = 8 * scale;
    const size_t paletteBase = (use.obj ? 256 : 0) + (use.depth8 ? 0 : static_cast<size_t>(use.bank) * 16);
    std::vector<uint8_t> rgba(static_cast<size_t>(size) * size * 4);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int sx = x / scale;
            const int sy = y / scale;
            unsigned index;
            if (use.depth8) {
                index = tile[sy * 8 + sx];
            } else {
                const uint8_t byte = tile[(sy * 8 + sx) / 2];
                index = (sx & 1) ? (byte >> 4) : (byte & 0x0F);
            }
            const uint32_t argb = toArgb(palette[(paletteBase + index) & 511], index == 0);
            uint8_t* out = &rgba[(static_cast<size_t>(y) * size + x) * 4];
            out[0] = static_cast<uint8_t>(argb >> 16);
            out[1] = static_cast<uint8_t>(argb >> 8);
            out[2] = static_cast<uint8_t>(argb);
            out[3] = static_cast<uint8_t>(argb >> 24);
        }
    }
    return writePng(baseDir + "/dump/" + fileName(use.depth8, hash), size, rgba.data());
}

void TextureDump::handleTile(Bus& bus, const Use& use, const std::vector<uint16_t>& palette, size_t& dumpBudget) {
    const size_t length = use.depth8 ? 64 : 32;
    uint8_t tile[64];
    uint64_t any = 0;
    for (size_t i = 0; i < length; i += 2) {
        const uint16_t word = bus.read16(kVram + use.address + static_cast<uint32_t>(i));
        tile[i] = static_cast<uint8_t>(word);
        tile[i + 1] = static_cast<uint8_t>(word >> 8);
        any |= word;
    }
    if (any == 0) {
        return;
    }
    const uint32_t hash = hashTile(tile, length);
    const uint64_t key = makeKey(use.depth8, hash);

    if (replaceEnabled) {
        auto found = replacements.find(key);
        if (found != replacements.end()) {
            const Replacement& source = found->second;
            const int block = source.size / 8;
            const size_t paletteBase = (use.obj ? 256 : 0) + (use.depth8 ? 0 : static_cast<size_t>(use.bank) * 16);
            const unsigned colors = use.depth8 ? 256 : 16;
            uint8_t result[64];
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    unsigned a = 0, r = 0, g = 0, b = 0, opaque = 0;
                    for (int by = 0; by < block; ++by) {
                        for (int bx = 0; bx < block; ++bx) {
                            const uint32_t p = source.argb[static_cast<size_t>(y * block + by) * source.size + x * block + bx];
                            if ((p >> 24) >= 128) {
                                ++opaque;
                                r += (p >> 16) & 255;
                                g += (p >> 8) & 255;
                                b += p & 255;
                            }
                            ++a;
                        }
                    }
                    unsigned best = 0;
                    if (opaque * 2 >= a && opaque > 0) {
                        r /= opaque;
                        g /= opaque;
                        b /= opaque;
                        unsigned bestDistance = 0xFFFFFFFFu;
                        best = 1;
                        for (unsigned c = 1; c < colors; ++c) {
                            const uint32_t q = toArgb(palette[(paletteBase + c) & 511], false);
                            const int dr = static_cast<int>((q >> 16) & 255) - static_cast<int>(r);
                            const int dg = static_cast<int>((q >> 8) & 255) - static_cast<int>(g);
                            const int db = static_cast<int>(q & 255) - static_cast<int>(b);
                            const unsigned distance = static_cast<unsigned>(dr * dr + dg * dg + db * db);
                            if (distance < bestDistance) {
                                bestDistance = distance;
                                best = c;
                            }
                        }
                    }
                    if (use.depth8) {
                        result[y * 8 + x] = static_cast<uint8_t>(best);
                    } else if (x & 1) {
                        result[(y * 8 + x) / 2] = static_cast<uint8_t>((result[(y * 8 + x) / 2] & 0x0F) | (best << 4));
                    } else {
                        result[(y * 8 + x) / 2] = static_cast<uint8_t>(best);
                    }
                }
            }
            for (size_t i = 0; i < length; i += 2) {
                const uint16_t word = static_cast<uint16_t>(result[i] | (result[i + 1] << 8));
                const uint16_t old = static_cast<uint16_t>(tile[i] | (tile[i + 1] << 8));
                if (word != old) {
                    bus.write16(kVram + use.address + static_cast<uint32_t>(i), word);
                }
            }
            return;
        }
    }
    if (dumpEnabled && dumpBudget > 0 && seen.find(key) == seen.end()) {
        if (!writeDump(use, hash, tile, palette)) {
            __android_log_print(ANDROID_LOG_WARN, kTag, "Texture dump failed: %s", fileName(use.depth8, hash).c_str());
        }
        seen.insert(key);
        --dumpBudget;
    }
}

void TextureDump::process(Bus& bus) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!dumpEnabled && !(replaceEnabled && !replacements.empty())) {
        return;
    }
    ++frameCounter;
    if (!replaceEnabled && (frameCounter % kDumpFrameInterval) != 0) {
        return;
    }
    const uint16_t dispcnt = bus.read16(kIo);
    std::vector<uint16_t> palette(512);
    for (size_t i = 0; i < palette.size(); ++i) {
        palette[i] = bus.read16(kPalette + static_cast<uint32_t>(i) * 2);
    }
    std::unordered_map<uint32_t, Use> uses;
    uses.reserve(2048);
    collectUses(bus, dispcnt, uses);
    size_t dumpBudget = kMaxDumpPerFrame;
    for (const auto& item : uses) {
        handleTile(bus, item.second, palette, dumpBudget);
    }
}