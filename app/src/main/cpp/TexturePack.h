#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>

// Dump dan replace tile VRAM berdasarkan hash isi tile (32 byte = satu tile 4bpp GBA).
// Layout folder:
//   <dir>/dump/XXXXXXXX.bin     tile unik yang ditemukan (XXXXXXXX = hash FNV-1a, hex)
//   <dir>/replace/XXXXXXXX.bin  pengganti 32 byte untuk tile dengan hash tersebut
// Tidak thread-safe sendiri: pemanggil harus menjaganya dengan coreMutex.
class TexturePack {
public:
    static constexpr size_t kTileBytes = 32;

    void configure(const std::string& dir, bool dump, bool replace);
    bool active() const { return dumpEnabled || !replacements.empty(); }
    void process(uint8_t* vram, size_t size, size_t start);
    size_t replacementCount() const { return replacements.size(); }
    size_t dumpedCount() const { return seen.size(); }

private:
    bool writeDump(uint32_t hash, const uint8_t* tile) const;

    std::string baseDir;
    bool dumpEnabled = false;
    std::unordered_map<uint32_t, std::array<uint8_t, kTileBytes>> replacements;
    std::unordered_set<uint32_t> seen;
};