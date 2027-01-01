// Install a synthetic disc as a folder and prove every reader sees the same disc.
#include "crc32.h"
#include "disc_folder.h"
#include "disc_identity.h"
#include "disc_install.h"
#include "disc_path.h"
#include "iso_reader.h"
#include "mod_media.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace PSXRecompV4;

static int failures;
static void check(bool ok, const char* text) {
    if (!ok) { std::cerr << "FAIL: " << text << '\n'; ++failures; }
}
static std::vector<uint8_t> slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
static void spill(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(b.data()), (std::streamsize)b.size());
}
static std::string sha(const std::vector<uint8_t>& b) {
    uint8_t d[32];
    psx_sha256_compute(b.data(), b.size(), d);
    return disc_folder_hex(d);
}
static void put32(std::vector<uint8_t>& v, size_t at, uint32_t n) {
    for (int i = 0; i < 4; ++i) {
        v[at + i] = (uint8_t)(n >> (8 * i));
        v[at + 4 + i] = (uint8_t)(n >> (24 - 8 * i));
    }
}
static size_t record(std::vector<uint8_t>& v, size_t at, const std::string& name, uint32_t lba,
                     uint32_t size, bool dir) {
    const size_t len = (33 + name.size() + 1) & ~size_t(1);
    v[at] = (uint8_t)len;
    put32(v, at + 2, lba);
    put32(v, at + 10, size);
    v[at + 25] = dir ? 2 : 0;
    v[at + 32] = (uint8_t)name.size();
    std::copy(name.begin(), name.end(), v.begin() + (std::ptrdiff_t)at + 33);
    return at + len;
}

constexpr uint32_t kSectors = 64;

/* 0-15 license, 16 volume, 18 root, 19 DIR, 20-21 SYSTEM.CNF (3000 bytes),
 * 24-27 DIR/MOVIE.STR (Form 2), 30 DIR/ODD.BIN (nonzero slack), rest unowned. */
static std::vector<uint8_t> image(std::vector<uint8_t>& user) {
    user.assign(kSectors * 2048u, 0);
    for (size_t i = 0; i < 16 * 2048; ++i) user[i] = (uint8_t)(i * 7);
    const size_t pvd = 16 * 2048;
    user[pvd] = 1;
    std::copy_n("CD001", 5, user.begin() + pvd + 1);
    user[pvd + 6] = 1;
    put32(user, pvd + 80, kSectors);
    user[pvd + 129] = 8; user[pvd + 130] = 8;
    record(user, pvd + 156, std::string(1, '\0'), 18, 2048, true);
    size_t at = record(user, 18 * 2048, std::string(1, '\0'), 18, 2048, true);
    at = record(user, at, std::string(1, '\1'), 18, 2048, true);
    at = record(user, at, "DIR", 19, 2048, true);
    at = record(user, at, "EMPTY.BIN;1", 0, 0, false);
    record(user, at, "SYSTEM.CNF;1", 20, 3000, false);
    at = record(user, 19 * 2048, std::string(1, '\0'), 19, 2048, true);
    at = record(user, at, std::string(1, '\1'), 18, 2048, true);
    at = record(user, at, "MOVIE.STR;1", 24, 4 * 2048, false);
    record(user, at, "ODD.BIN;1", 30, 100, false);
    const std::string cnf = "BOOT = cdrom:\\SLUS_005.48;1\r\n";
    std::copy(cnf.begin(), cnf.end(), user.begin() + 20 * 2048);
    user[20 * 2048 + 2999] = 0x42;
    user[30 * 2048 + 5] = 9;
    user[30 * 2048 + 1500] = 0x77;   /* past end of file: must survive */
    std::vector<uint8_t> raw(kSectors * 2352u);
    for (uint32_t i = 0; i < kSectors; ++i) {
        uint8_t* s = raw.data() + i * 2352u;
        disc_folder_form1_sector(i, i == 21, user.data() + i * 2048u, s);
        if (i >= 24 && i < 28) {
            for (int k : {16, 20}) { s[k] = 1; s[k + 1] = 0; s[k + 2] = 0x64; s[k + 3] = 1; }
            for (int k = 24; k < 2352; ++k) s[k] = (uint8_t)(k * i);
            std::copy_n(s + 24, 2048, user.begin() + i * 2048u);
        }
    }
    return raw;
}

int main(int argc, char** argv) {
    std::string error;
    if (argc == 4) {   /* real disc: <image> <empty root> <raw sha256> */
        DiscInstallSpec spec{"disc", "disc", "", argv[3], true, true};
        const auto t0 = std::chrono::steady_clock::now();
        const auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        double checking = 0;
        const auto phase = [&](float, const char* m) {
            if (!checking && !std::strncmp(m, "Checking", 8)) checking = secs();
            return true;
        };
        if (!install_disc(argv[1], argv[2], spec, phase, &error)) { std::cerr << error << '\n'; return 1; }
        std::cout << "installed in " << secs() << " s (copy " << checking << " s)\n";
        const double a = secs();
        DiscFolder folder;
        const auto map = disc_install_map(argv[2], "disc");
        const bool quick = check_disc_folder(map, folder, &error) == DiscFolderCheck::Unchanged;
        std::cout << "check " << (quick ? "unchanged" : "NOT TRUSTED") << " in " << (secs() - a) * 1000 << " ms\n";
        PS1::ISOReader original, installed;
        if (!original.Open(argv[1]) || !installed.Open(map.string())) return 1;
        uint8_t x[2352], y[2352];
        for (uint32_t i = 0; i < folder.sectors; ++i)
            if (!original.ReadRawSector(i, x) || !installed.ReadRawSector(i, y) || std::memcmp(x, y, 2352) ||
                !original.ReadSector(i, x) || !installed.ReadSector(i, y) || std::memcmp(x, y, 2048)) {
                std::cerr << "sector " << i << " differs\n";
                return 1;
            }
        std::cout << "all " << folder.sectors << " sectors identical, data_sha256=" << folder.data_sha256 << '\n';
        return quick ? 0 : 1;
    }
    const fs::path root = fs::temp_directory_path() / "psxrecomp-disc-install-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::vector<uint8_t> user;
    const auto raw = image(user);
    spill(root / "game.bin", raw);
    { std::ofstream cue(root / "game.cue");
      cue << "FILE \"game.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n"; }
    DiscInstallSpec spec{"ex1", "Test Disc", "", sha(raw), true, true};
    check(disc_install_state(root, spec) == DiscInstallState::Missing, "nothing installed yet");

    float last = -1; bool monotonic = true; int calls = 0;
    const auto progress = [&](float p, const char*) { monotonic &= p >= last; last = p; ++calls; return true; };
    check(install_disc(root / "game.cue", root, spec, progress, &error), error.c_str());
    check(monotonic && last == 1.0f && calls > 2, "progress runs forward to the end");
    const fs::path dir = root / "ex1", map = disc_install_map(root, "ex1");
    check(!fs::exists(root / "ex1.installing"), "no leftovers after an install");
    check(disc_install_state(root, spec, &error) == DiscInstallState::Ready, error.c_str());

    const auto cnf = slurp(dir / "SYSTEM.CNF");
    check(cnf == std::vector<uint8_t>(user.begin() + 20 * 2048, user.begin() + 20 * 2048 + 3000),
          "ordinary files are stored plain with their exact size");
    check(slurp(dir / "DIR/MOVIE.STR") ==
              std::vector<uint8_t>(raw.begin() + 24 * 2352, raw.begin() + 28 * 2352),
          "Form 2 files keep their raw sectors");
    check(fs::file_size(dir / "DIR/ODD.BIN") == 2352, "a file with data in its slack is kept raw");

    PS1::ISOReader disc;
    check(disc.Open(map.string()) && disc.GetSectorCount() == kSectors && disc.TrackCount() == 1,
          "the installed folder mounts as the disc");
    bool same = true, cooked = true;
    std::vector<uint8_t> sector(2352);
    for (uint32_t i = 0; i < kSectors; ++i) {
        same &= disc.ReadRawSector(i, sector.data()) &&
                std::equal(sector.begin(), sector.end(), raw.begin() + i * 2352u);
        cooked &= disc.ReadSector(i, sector.data()) &&
                  std::equal(sector.begin(), sector.begin() + 2048, user.begin() + i * 2048u);
    }
    check(same, "every raw sector is rebuilt byte for byte");
    check(cooked, "every user-data sector matches");
    check(!disc.ReadRawSector(kSectors, sector.data()), "reads past the disc fail");
    disc.Close();

    const auto resolved = resolve_disc_path(map);
    check(resolved.mount == resolved.data && resolved.from_cue && !resolved.cue_fallback,
          "an installed disc counts as the complete layout");
    const uint32_t crc = crc32_compute(raw.data(), raw.size());
    const auto a = identify_disc(root / "game.cue", "SLUS-00548", crc, true, true);
    const auto b = identify_disc(map, "SLUS-00548", crc, true, true);
    check(b.opened && b.has_header && b.serial_matches && b.crc_matches &&
              a.crc == b.crc && a.disc_fp == b.disc_fp && a.detected_serial == b.detected_serial &&
              a.leadout_lba == b.leadout_lba,
          "image and installation have the same identity, including the online fingerprint");

    std::shared_ptr<ModDiscVolume> volume, again;
    check(open_mod_disc_volume(map, user.size(), sha(user), volume, &error), error.c_str());
    const uint8_t *bytes = nullptr, *twice = nullptr;
    uint64_t size = 0;
    check(volume && volume->file("system.cnf", &bytes, &size) && size == 3000 &&
              std::equal(bytes, bytes + size, cnf.begin()), "mods read a file, any case");
    check(volume && volume->file("DIR/MOVIE.STR", &twice, &size) && size == 4 * 2048 &&
              std::equal(twice, twice + size, user.begin() + 24 * 2048),
          "raw files reach mods as canonical user data");
    const uint8_t* stable = nullptr;
    check(volume && volume->file("SYSTEM.CNF", &stable, &size) && stable == bytes, "file bytes never move");
    check(volume && !volume->file("DIR/NONE.BIN", &twice, &size) && !volume->file("../game.bin", &twice, &size) &&
              !volume->file("disc.sys", &twice, &size), "only disc files are served");
    const uint8_t* found = nullptr;
    check(find_mod_media_file(user, "dir/movie.str", &found, &size) && found == user.data() + 24 * 2048 &&
              size == 4 * 2048 && !find_mod_media_file(user, "DIR/NONE", &found, &size),
          "the in-memory image answers the same lookups");
    check(open_mod_disc_volume(map, user.size(), sha(user), again, &error) && again == volume,
          "two mods share one volume");
    check(!open_mod_disc_volume(map, user.size(), sha(raw), again, &error) && !again, "another disc is refused");
    volume.reset();

    /* The folder can be copied to a new version, and edits are caught. */
    DiscFolder folder;
    check(check_disc_folder(map, folder, &error) == DiscFolderCheck::Unchanged, "no work when nothing changed");
    auto damaged = cnf;
    damaged[7] ^= 1;
    spill(dir / "SYSTEM.CNF", damaged);
    fs::last_write_time(dir / "SYSTEM.CNF", fs::file_time_type::clock::now() + std::chrono::seconds(5));
    check(check_disc_folder(map, folder, &error) == DiscFolderCheck::Damaged, "a changed byte is caught");
    check(!identify_disc(map, "SLUS-00548", crc, true, true).opened, "a damaged install is not a verified disc");
    check(!open_mod_disc_volume(map, user.size(), sha(user), volume, &error), "mods refuse a damaged install");
    check(disc_install_state(root, spec, &error) == DiscInstallState::Damaged && !error.empty() &&
              disc_install_state(root, spec) == DiscInstallState::Damaged,
          "a changed byte asks for a new install, with the reason");
    spill(dir / "SYSTEM.CNF", cnf);
    fs::last_write_time(dir / "SYSTEM.CNF", fs::file_time_type::clock::now() + std::chrono::seconds(9));
    check(disc_install_state(root, spec) == DiscInstallState::Ready, "the original bytes are accepted again");
    check(check_disc_folder(map, folder, &error) == DiscFolderCheck::Unchanged, "and are trusted afterwards");
    fs::remove(dir / "DIR/ODD.BIN");
    check(disc_install_state(root, spec) == DiscInstallState::Damaged, "a missing file is reported");
    check(!disc.Open(map.string()), "an incomplete folder does not mount");

    /* Failures leave what was there. */
    check(install_disc(root / "game.bin", root, spec, {}, &error), "a bare BIN reinstalls over a damaged folder");
    auto other = raw;
    other[2352 * 40 + 100] ^= 1;
    spill(root / "other.bin", other);
    check(!install_disc(root / "other.bin", root, spec, {}, &error), "another image is refused");
    check(!install_disc(root / "game.bin", root, spec, [](float p, const char*) { return p < 0.5f; }, &error),
          "cancel stops the install");
    spill(root / "cooked.iso", user);
    check(!install_disc(root / "cooked.iso", root, spec, {}, &error), "a 2048-byte ISO is refused");
    check(!install_disc(root / "absent.cue", root, spec, {}, &error), "a missing image is refused");
    check(!fs::exists(root / "ex1.installing") && disc_install_state(root, spec) == DiscInstallState::Ready,
          "failed attempts keep the good install and clean up");
    fs::create_directories(root / "ex1.previous");
    spill(root / "ex1.previous/mine.txt", {1, 2, 3});
    check(!install_disc(root / "game.bin", root, spec, {}, &error) && fs::exists(root / "ex1.previous/mine.txt") &&
              disc_install_state(root, spec) == DiscInstallState::Ready,
          "a player's folder with a working name is never deleted");
    fs::remove_all(root / "ex1.previous");
    fs::create_directories(root / "ex2");
    spill(root / "ex2/mine.txt", {1, 2, 3});
    spec.folder = "ex2";
    check(!install_disc(root / "game.bin", root, spec, {}, &error) && fs::exists(root / "ex2/mine.txt"),
          "a folder that is not an install is never replaced");

    const auto specs_from = [&](const std::string& text, std::vector<DiscInstallSpec>& out) {
        std::ofstream(root / "game.toml") << text;
        return load_disc_install_specs(root / "game.toml", out, &error);
    };
    const std::string row = "[[install_disc]]\nfolder = \"ex1\"\nname = \"A\"\nraw_sha256 = \"" +
                            std::string(64, 'a') + "\"\n";
    std::vector<DiscInstallSpec> specs;
    check(specs_from("[game]\nname = \"x\"\n", specs) && specs.empty(), "titles without installs are unaffected");
    check(specs_from(row + "boot = true\nrequired = true\n", specs) && specs.size() == 1 &&
              specs[0].folder == "ex1" && specs[0].boot && specs[0].required, "install_disc is read");
    check(!specs_from(row + row, specs) && specs.empty(), "two installs cannot share a folder");
    check(!specs_from("[[install_disc]]\nfolder = \"../x\"\nname = \"A\"\nraw_sha256 = \"" +
                      std::string(64, 'a') + "\"\n", specs), "a folder cannot leave the game directory");

    DiscFolder bad;
    const std::string head = "PSXDISC 1\nsectors 2\ncrc32 0\nraw_sha256 " + std::string(64, 'a') +
                             "\ndata_sha256 " + std::string(64, 'b') + "\n";
    check(DiscFolder::parse(head + "D 0 2 4096 A/B.BIN\nend\n", bad, nullptr), "valid map");
    for (const char* rows : {"D 0 2 4096 ../B\nend\n", "D 0 2 4096 C:/B\nend\n", "D 0 2 4096 /B\nend\n",
                             "D 0 1 2048 A\nend\n", "D 1 1 2048 A\nend\n", "D 0 2 9999 A\nend\n",
                             "D 0 2 4096 A\n", "D 0 2 4096 A\\B\nend\n", "X 0 2\nend\n"})
        check(!DiscFolder::parse(head + rows, bad, nullptr), rows);
    fs::remove_all(root);
    if (!failures) std::cout << "disc install tests passed\n";
    return failures ? 1 : 0;
}
