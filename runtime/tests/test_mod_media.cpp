#include "mod_media.h"
#include "psx_sha256.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace PSXRecompV4;
static int failures;
static void check(bool ok, const char* text) {
    if (!ok) { std::cerr << "FAIL: " << text << '\n'; ++failures; }
}
static void write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}
static std::string hash(const std::vector<uint8_t>& bytes) {
    uint8_t digest[32];
    psx_sha256_compute(bytes.data(), bytes.size(), digest);
    std::string result;
    for (uint8_t byte : digest) {
        result += "0123456789abcdef"[byte >> 4];
        result += "0123456789abcdef"[byte & 15];
    }
    return result;
}
int main(int argc, char** argv) {
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    std::string error;
    if (argc == 5) {
        const bool ok = load_mod_media(argv[1], argv[2], std::stoull(argv[3]), argv[4], bytes, &error);
        if (!ok) { std::cerr << error << '\n'; return 1; }
        std::cout << "verified bytes=" << bytes->size() << " sha256=" << hash(*bytes) << '\n';
        return 0;
    }
    const fs::path root = fs::temp_directory_path() / "psxrecomp-mod-media-test";
    fs::create_directories(root);
    std::vector<uint8_t> rom(64);
    for (size_t i = 0; i < rom.size(); ++i) rom[i] = static_cast<uint8_t>(i);
    rom[0] = 0x80; rom[1] = 0x37; rom[2] = 0x12; rom[3] = 0x40;
    const auto rom_hash = hash(rom);
    const auto path = root / "rom.z64";
    write(path, rom);
    check(load_mod_media(path, "n64-rom", rom.size(), rom_hash, bytes, &error) && *bytes == rom,
          "canonical N64 bytes");
    auto snapshot = bytes;
    auto swapped = rom;
    for (size_t i = 0; i < swapped.size(); i += 2) std::swap(swapped[i], swapped[i + 1]);
    write(path, swapped);
    check(load_mod_media(path, "n64-rom", rom.size(), rom_hash, bytes, &error) && *bytes == rom,
          "halfword swapped N64 identity");
    swapped = rom;
    for (size_t i = 0; i < swapped.size(); i += 4)
        std::reverse(swapped.begin() + i, swapped.begin() + i + 4);
    write(path, swapped);
    check(load_mod_media(path, "n64-rom", rom.size(), rom_hash, bytes, &error) && *bytes == rom,
          "word swapped N64 identity");
    swapped[32] ^= 1;
    write(path, swapped);
    check(!load_mod_media(path, "n64-rom", rom.size(), rom_hash, bytes, &error) && !bytes,
          "same-size wrong media rejected without exposing bytes");
    check(*snapshot == rom, "snapshot survives on-disk changes");
    check(!load_mod_media(path, "n64-rom", rom.size() + 4, rom_hash, bytes, &error), "size guard");
    check(!load_mod_media(path, "n64-rom", rom.size(), std::string(64, 'z'), bytes, &error), "hash syntax");
    check(!load_mod_media(root / "absent", "n64-rom", 64, rom_hash, bytes, &error), "missing file");
    check(!load_mod_media(path, "file", 513ull * 1024 * 1024, rom_hash, bytes, &error), "bounded allocation");

    std::vector<uint8_t> iso(24 * 2048);
    size_t pvd = 16 * 2048;
    iso[pvd] = 1;
    std::copy_n("CD001", 5, iso.begin() + pvd + 1);
    iso[pvd + 6] = 1; iso[pvd + 80] = 24; iso[pvd + 87] = 24;
    iso[pvd + 129] = 8; iso[pvd + 130] = 8;
    const auto iso_hash = hash(iso);
    const auto disc = root / "disc.iso";
    write(disc, iso);
    check(load_mod_media(disc, "psx-disc", iso.size(), iso_hash, bytes, &error) && *bytes == iso,
          "cooked ISO volume");
    for (unsigned mode : {1u, 2u}) {
        std::vector<uint8_t> raw(24 * 2352);
        for (unsigned i = 0; i < 24; ++i) {
            std::fill(raw.begin() + i * 2352 + 1, raw.begin() + i * 2352 + 11, 0xff);
            raw[i * 2352 + 15] = static_cast<uint8_t>(mode);
            std::copy_n(iso.begin() + i * 2048, 2048,
                        raw.begin() + i * 2352 + (mode == 1 ? 16 : 24));
        }
        write(root / "disc.bin", raw);
        check(load_mod_media(root / "disc.bin", "psx-disc", iso.size(), iso_hash, bytes, &error) && *bytes == iso,
              "Mode 1/2 raw BIN canonical identity");
        write(root / "audio.bin", std::vector<uint8_t>(2352, 0x5a));
        const auto cue = root / "disc.cue";
        {
            std::ofstream out(cue);
            out << "FILE \"disc.bin\" BINARY\n TRACK 01 MODE" << mode << "/2352\n INDEX 01 00:00:00\n"
                   "FILE \"audio.bin\" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n";
        }
        check(load_mod_media(cue, "psx-disc", iso.size(), iso_hash, bytes, &error) && *bytes == iso,
              "CUE identity excludes audio tracks");
    }
    iso[pvd + 87] = 23;
    write(disc, iso);
    check(!load_mod_media(disc, "psx-disc", iso.size(), hash(iso), bytes, &error), "ISO endian count guard");
    iso[pvd + 87] = 24; iso[pvd + 1] = 'X';
    write(disc, iso);
    check(!load_mod_media(disc, "psx-disc", iso.size(), hash(iso), bytes, &error), "ISO PVD guard");
    iso[pvd + 1] = 'C'; iso[pvd + 80] = 40; iso[pvd + 87] = 40;
    write(disc, iso);
    check(load_mod_media(disc, "psx-disc", iso.size(), hash(iso), bytes, &error) && *bytes == iso,
          "mixed-mode volume size may extend beyond data track");

    /* Large media: one read while a plan owns the bytes, none after it. */
    std::vector<uint8_t> volume(600 * 2048);
    std::copy(iso.begin() + pvd, iso.begin() + pvd + 2048, volume.begin() + pvd);
    volume[pvd + 80] = volume[pvd + 87] = 0x58;
    volume[pvd + 81] = volume[pvd + 86] = 0x02;
    volume.back() = 0x11;
    const auto volume_hash = hash(volume);
    std::vector<uint8_t> volume_raw(600 * 2352);
    for (unsigned i = 0; i < 600; ++i) {
        volume_raw[i * 2352 + 15] = 2;
        std::copy_n(volume.begin() + i * 2048, 2048, volume_raw.begin() + i * 2352 + 24);
    }
    const auto big_bin = root / "disc.bin", big_cue = root / "disc.cue";
    write(big_bin, volume_raw);
    {
        std::ofstream out(big_cue);
        out << "FILE \"disc.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n";
    }
    std::shared_ptr<const std::vector<uint8_t>> first, second;
    check(load_mod_media(big_cue, "psx-disc", volume.size(), volume_hash, first, &error) &&
              *first == volume, "large volume");
    check(load_mod_media(big_cue, "psx-disc", volume.size(), volume_hash, second, &error) &&
              second == first, "owned snapshot is shared instead of read again");
    check(!load_mod_media(big_cue, "psx-disc", volume.size(), std::string(64, '0'), second, &error) &&
              !second, "a different expected hash never reuses a snapshot");
    /* Same size, other bytes: only the BIN behind the CUE changes. */
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    volume_raw[599 * 2352 + 24] ^= 1;
    write(big_bin, volume_raw);
    check(!load_mod_media(big_cue, "psx-disc", volume.size(), volume_hash, second, &error) &&
              !second, "a changed BIN is read and rejected while the old snapshot lives");
    check(*first == volume, "changed BIN leaves the owned snapshot intact");
    volume_raw[599 * 2352 + 24] ^= 1;
    write(big_bin, volume_raw);
    const std::weak_ptr<const std::vector<uint8_t>> released = first;
    first.reset();
    check(released.expired(), "the reader keeps no donor bytes of its own");
    check(load_mod_media(big_cue, "psx-disc", volume.size(), volume_hash, second, &error) &&
              *second == volume, "released snapshot is read again");
    fs::remove(big_bin);
    check(!load_mod_media(big_cue, "psx-disc", volume.size(), volume_hash, first, &error) &&
              !first, "a removed BIN is not hidden by a live snapshot");
    for (const char* file : {"rom.z64", "disc.iso", "disc.bin", "disc.cue", "audio.bin"})
        fs::remove(root / file);
    fs::remove(root);
    return failures ? 1 : 0;
}
