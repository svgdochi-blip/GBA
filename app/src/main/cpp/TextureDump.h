#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Dump dan replace texture GBA berbasis tile VRAM, disimpan sebagai PNG.
//   <dir>/dump/4bpp_XXXXXXXX.png    tile 4bpp (16 warna) yang sedang dipakai layar
//   <dir>/dump/8bpp_XXXXXXXX.png    tile 8bpp (256 warna)
//   <dir>/replace/...               PNG pengganti dengan nama yang sama
// XXXXXXXX adalah hash FNV-1a dari byte tile aslinya. Ukuran PNG = 8 * skala piksel (persegi).
// Semua metode aman dipanggil dari thread mana pun (dikunci oleh mutex internal).
class TextureDump {
public:
    // Akses bus memori GBA. Alamat: palet 0x05000000, VRAM 0x06000000, OAM 0x07000000, IO 0x04000000.
    class Bus {
    public:
        virtual ~Bus() = default;
        virtual uint16_t read16(uint32_t address) = 0;
        virtual void write16(uint32_t address, uint16_t value) = 0;
    };

    // Mengosongkan semua pengganti yang sudah dimuat. dir kosong atau dump dan replace mati = nonaktif.
    void configure(const std::string& dir, bool dump, bool replace, int scale);
    // argb: size*size piksel (0xAARRGGBB), size kelipatan 8. depth: 4 atau 8.
    bool addReplacement(int depth, uint32_t hash, int size, const uint32_t* argb);
    bool active() const;
    void process(Bus& bus);
    size_t replacementCount() const;
    size_t dumpedCount() const;

private:
    struct Replacement {
        int size = 0;
        std::vector<uint32_t> argb;
    };
    struct Use {
        uint32_t address;
        bool depth8;
        bool obj;
        uint8_t bank;
    };

    void collectUses(Bus& bus, uint16_t dispcnt, std::unordered_map<uint32_t, Use>& uses) const;
    void handleTile(Bus& bus, const Use& use, const std::vector<uint16_t>& palette, size_t& dumpBudget);
    bool writeDump(const Use& use, uint32_t hash, const uint8_t* tile, const std::vector<uint16_t>& palette) const;

    mutable std::mutex mutex;
    std::string baseDir;
    bool dumpEnabled = false;
    bool replaceEnabled = false;
    int scale = 2;
    unsigned frameCounter = 0;
    std::unordered_map<uint64_t, Replacement> replacements;
    std::unordered_set<uint64_t> seen;
};