// disc_install.cpp — see disc_install.h.

#include "disc_install.h"

#include "crc32.h"
#include "disc_folder.h"
#include "disc_path.h"
#include "iso_reader.h"
#include "psx_sha256.h"
#include "toml.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace PSXRecompV4 {
namespace {

constexpr uint32_t kChunk = 512;          // sectors between progress reports
constexpr float kReadShare = 0.6f;        // the rest proves the result

struct Hash {
    psx_sha256_ctx ctx;
    Hash() { psx_sha256_init(&ctx); }
    void add(const uint8_t* data, size_t size) { psx_sha256_update(&ctx, data, size); }
    std::string hex() {
        uint8_t digest[32];
        psx_sha256_final(&ctx, digest);
        return disc_folder_hex(digest);
    }
};

struct SourceFile {
    uint32_t lba = 0, size = 0;
    std::string path;
};

uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

/* A name that means the same file on every host we write to. */
bool portable_name(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ')
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c > 0x7E || std::strchr("<>:\"/\\|?*", c)) return false;
    std::string stem = name.substr(0, name.find('.'));
    for (char& c : stem) c = (char)std::toupper((unsigned char)c);
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return false;
    return !(stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
             std::isdigit((unsigned char)stem[3]));
}

void list_files(PS1::ISOReader& disc, uint32_t lba, uint32_t size, const std::string& prefix,
                int depth, std::vector<SourceFile>& out) {
    if (depth > 8 || size > 16u * 1024u * 1024u)
        throw std::runtime_error("the disc's directory tree is not valid");
    std::array<uint8_t, 2048> sector{};
    for (uint32_t s = 0; s < (size + 2047u) / 2048u; ++s) {
        if (!disc.ReadSector(lba + s, sector.data()))
            throw std::runtime_error("cannot read the disc's directory");
        for (size_t at = 0; at + 34 <= sector.size() && sector[at];) {
            const uint8_t* r = sector.data() + at;
            const size_t length = r[0], name_length = r[32];
            if (length < 33 + name_length || at + length > sector.size())
                throw std::runtime_error("the disc's directory is damaged");
            at += length;
            if (name_length == 1 && r[33] <= 1) continue;   // "." and ".."
            std::string name(reinterpret_cast<const char*>(r + 33), name_length);
            name = name.substr(0, name.find(';'));
            if (!portable_name(name))
                throw std::runtime_error("the disc has a file name this system cannot store");
            const uint32_t child = le32(r + 2), bytes = le32(r + 10);
            if (r[25] & 2) list_files(disc, child, bytes, prefix + name + "/", depth + 1, out);
            else out.push_back({child, bytes, prefix + name});
        }
    }
}

/* Removes an unfinished install; a published one has been renamed away. */
struct Partial {
    fs::path path;
    ~Partial() { std::error_code ec; fs::remove_all(path, ec); }
};

class Writer {
public:
    explicit Writer(const fs::path& path) : path_(path), file_(path, std::ios::binary) {
        if (!file_) throw std::runtime_error("cannot create " + path.string());
    }
    void add(const uint8_t* data, size_t size) {
        file_.write(reinterpret_cast<const char*>(data), (std::streamsize)size);
        if (!file_) throw std::runtime_error("cannot write " + path_.string() + " (disk full?)");
    }
    void close() {
        file_.close();
        if (file_.fail()) throw std::runtime_error("cannot finish " + path_.string() + " (disk full?)");
    }
private:
    fs::path path_;
    std::ofstream file_;
};

}  // namespace

bool load_disc_install_specs(const fs::path& game_toml, std::vector<DiscInstallSpec>& specs,
                             std::string* error) {
    specs.clear();
    if (error) error->clear();
    try {
        std::ifstream in(game_toml, std::ios::binary);
        if (!in) throw std::runtime_error("cannot read " + game_toml.string());
        const toml::value config = toml::parse(in, game_toml.string());
        if (!config.contains("install_disc")) return true;
        int boot = 0;
        for (const auto& v : toml::find<std::vector<toml::value>>(config, "install_disc")) {
            DiscInstallSpec d;
            d.folder = toml::find<std::string>(v, "folder");
            d.name = toml::find<std::string>(v, "name");
            d.note = toml::find_or<std::string>(v, "note", "");
            d.raw_sha256 = toml::find<std::string>(v, "raw_sha256");
            d.required = toml::find_or<bool>(v, "required", false);
            d.boot = toml::find_or<bool>(v, "boot", false);
            const bool folder_ok = !d.folder.empty() && d.folder.size() <= 32 &&
                d.folder.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") ==
                    std::string::npos;
            const bool hash_ok = d.raw_sha256.size() == 64 &&
                d.raw_sha256.find_first_not_of("0123456789abcdef") == std::string::npos;
            const bool repeated = std::any_of(specs.begin(), specs.end(),
                [&](const DiscInstallSpec& other) { return other.folder == d.folder; });
            if (!folder_ok || d.name.empty() || !hash_ok || repeated)
                throw std::runtime_error("[[install_disc]] needs its own folder (a-z, 0-9, -), "
                                         "a name and a lowercase raw_sha256");
            boot += d.boot ? 1 : 0;
            specs.push_back(std::move(d));
        }
        if (boot > 1) throw std::runtime_error("only one [[install_disc]] can have boot = true");
        return true;
    } catch (const std::exception& e) {
        specs.clear();
        if (error) *error = e.what();
        return false;
    }
}

fs::path disc_install_map(const fs::path& root, const std::string& folder) {
    return root / fs::u8path(folder) / kDiscFolderMap;
}

DiscInstallState disc_install_state(const fs::path& root, const DiscInstallSpec& spec,
                                    std::string* detail) {
    if (detail) detail->clear();
    const fs::path map = disc_install_map(root, spec.folder);
    std::error_code ec;
    if (!fs::is_regular_file(map, ec)) return DiscInstallState::Missing;
    DiscFolder folder;
    std::string why;
    if (!folder.load(map, &why) || !folder.complete(&why)) {
        if (detail) *detail = why;
        return DiscInstallState::Damaged;
    }
    if (folder.raw_sha256 != spec.raw_sha256) {
        if (detail) *detail = "the folder holds a different disc";
        return DiscInstallState::Damaged;
    }
    if (folder.stamped()) return DiscInstallState::Ready;
    /* Remember a failed verification, so asking again does not repeat it. */
    static std::mutex mutex;
    static std::map<std::string, std::string> failures;   // folder + stamp -> reason
    const std::string key = map.u8string() + '\n' + folder.stamp();
    std::lock_guard<std::mutex> lock(mutex);
    const auto known = failures.find(key);
    if (known == failures.end() &&
        check_disc_folder(map, folder, &why) != DiscFolderCheck::Damaged)
        return DiscInstallState::Ready;
    if (known == failures.end()) failures.emplace(key, why);
    if (detail) *detail = known == failures.end() ? why : known->second;
    return DiscInstallState::Damaged;
}

bool install_disc(const fs::path& source, const fs::path& root, const DiscInstallSpec& spec,
                  const DiscInstallProgress& progress, std::string* error) {
    if (error) error->clear();
    try {
        const auto step = [&](float pct, const std::string& message) {
            if (progress && !progress(pct, message.c_str()))
                throw std::runtime_error("Installation cancelled.");
        };
        step(0.0f, "Opening the disc image");
        PS1::ISOReader disc;
        const DiscPathResolution resolved = resolve_disc_path(source);
        if (is_disc_folder_map(resolved.mount) || !disc.Open(resolved.mount.string()))
            throw std::runtime_error(resolved.note.empty()
                ? "This file could not be opened as a disc image." : resolved.note);
        const uint32_t sectors = disc.GetSectorCount();
        std::array<uint8_t, 2352> raw{}, rebuilt{};
        if (disc.TrackCount() != 1 || disc.TrackIsAudio(1))
            throw std::runtime_error("Only discs with a single data track can be installed.");
        if (sectors <= 16 || !disc.ReadRawSector(16, raw.data()))
            throw std::runtime_error("Select the full disc image (CUE, BIN or CHD). "
                                     "A 2048-byte ISO does not contain the whole disc.");
        std::array<uint8_t, 2048> pvd{};
        if (!disc.ReadSector(16, pvd.data()) || pvd[0] != 1 || std::memcmp(&pvd[1], "CD001", 5))
            throw std::runtime_error("This disc image has no readable file system.");

        std::vector<SourceFile> files;
        list_files(disc, le32(&pvd[158]), le32(&pvd[166]), "", 0, files);
        std::sort(files.begin(), files.end(), [](const SourceFile& a, const SourceFile& b) {
            return a.lba != b.lba ? a.lba < b.lba : a.path < b.path;
        });

        std::error_code ec;
        const fs::path final_folder = root / fs::u8path(spec.folder);
        if (fs::exists(final_folder, ec) && !fs::is_empty(final_folder, ec) &&
            !fs::exists(final_folder / kDiscFolderMap, ec))
            throw std::runtime_error("The folder \"" + spec.folder +
                "\" already exists and is not an installed disc. Rename or move it first.");
        // Leftovers of an interrupted install are ours only when they look it.
        for (const char* suffix : {".installing", ".previous"}) {
            const fs::path leftover = root / fs::u8path(spec.folder + suffix);
            if (fs::exists(leftover, ec) && !fs::is_empty(leftover, ec) &&
                !fs::exists(leftover / kDiscFolderSystem, ec))
                throw std::runtime_error("The folder \"" + spec.folder + suffix +
                    "\" is in the way. Rename or move it first.");
        }
        const auto space = fs::space(root, ec);
        const uint64_t need = (uint64_t)sectors * 2352u + 64ull * 1024 * 1024;
        if (!ec && space.available < need)
            throw std::runtime_error("Not enough free disk space: " +
                std::to_string(need / 1000000) + " MB are needed.");

        Partial partial{root / fs::u8path(spec.folder + ".installing")};
        fs::remove_all(partial.path, ec);
        fs::create_directories(partial.path);

        Hash raw_hash, data_hash;
        uint32_t crc = 0xFFFFFFFFu;
        uint32_t next = 0, system_sectors = 0;
        std::ostringstream rows;
        Writer system(partial.path / kDiscFolderSystem);

        const auto read_sector = [&](uint32_t lba) {
            if (!disc.ReadRawSector(lba, raw.data()))
                throw std::runtime_error("The disc image could not be read at sector " +
                                         std::to_string(lba) + ".");
            if (raw[15] != 2)
                throw std::runtime_error("Only PlayStation (Mode 2) data discs can be installed.");
            raw_hash.add(raw.data(), raw.size());
            data_hash.add(raw.data() + 24, 2048);
            crc = crc32_update(crc, raw.data(), raw.size());
            if (lba % kChunk == 0)
                step(kReadShare * (float)lba / (float)sectors, "Copying " + spec.name);
        };
        const auto system_run = [&](uint32_t end) {
            if (end <= next) return;
            rows << "S " << next << ' ' << end - next << ' ' << system_sectors << '\n';
            for (; next < end; ++next, ++system_sectors) {
                read_sector(next);
                system.add(raw.data(), raw.size());
            }
        };

        for (const SourceFile& file : files) {
            const uint32_t count = (uint32_t)(((uint64_t)file.size + 2047u) / 2048u);
            // Empty files own no sector; files sharing sectors with an earlier
            // one, or lying past the image, stay reachable through the volume.
            if (!count || file.lba < next || (uint64_t)file.lba + count > sectors) continue;
            system_run(file.lba);
            const fs::path target = partial.path / fs::u8path(file.path);
            fs::create_directories(target.parent_path());
            // Plain while every sector can be rebuilt from its user data. The
            // first one that cannot turns the file into raw sectors.
            bool plain = true;
            {
                Writer out(target);
                uint32_t written = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    read_sector(file.lba + i);
                    if (plain) {
                        const uint32_t used = std::min<uint32_t>(2048u, file.size - i * 2048u);
                        std::array<uint8_t, 2048> user{};
                        std::memcpy(user.data(), raw.data() + 24, used);
                        disc_folder_form1_sector(file.lba + i, i + 1 == count, user.data(),
                                                 rebuilt.data());
                        if (rebuilt == raw) {
                            out.add(user.data(), used);
                            ++written;
                            continue;
                        }
                        plain = false;
                        out.close();
                        out = Writer(target);
                        for (uint32_t k = 0; k < written; ++k) {
                            std::array<uint8_t, 2352> again{};
                            if (!disc.ReadRawSector(file.lba + k, again.data()))
                                throw std::runtime_error("The disc image could not be read again.");
                            out.add(again.data(), again.size());
                        }
                    }
                    out.add(raw.data(), raw.size());
                }
                out.close();
            }
            if (plain) rows << "D " << file.lba << ' ' << count << ' ' << file.size;
            else rows << "R " << file.lba << ' ' << count;
            rows << ' ' << file.path << '\n';
            next = file.lba + count;
        }
        system_run(sectors);
        system.close();

        const std::string raw_digest = raw_hash.hex();
        if (raw_digest != spec.raw_sha256)
            throw std::runtime_error("This is not the supported " + spec.name +
                                     " disc, or the image is damaged.");
        std::ostringstream map;
        map << kDiscFolderMagic << "\nsectors " << sectors << "\ncrc32 " << std::hex
            << (crc ^ 0xFFFFFFFFu) << std::dec << "\nraw_sha256 " << raw_digest
            << "\ndata_sha256 " << data_hash.hex() << '\n' << rows.str() << "end\n";
        {
            const std::string text = map.str();
            Writer out(partial.path / kDiscFolderMap);
            out.add(reinterpret_cast<const uint8_t*>(text.data()), text.size());
            out.close();
        }

        // Proof: the whole image rebuilt from what is now on disk.
        DiscFolderReader reader;
        std::string why;
        if (!reader.open(partial.path / kDiscFolderMap, &why))
            throw std::runtime_error("The installed copy is not valid: " + why);
        Hash proof;
        for (uint32_t lba = 0; lba < sectors; ++lba) {
            if (!reader.read_raw(lba, raw.data()))
                throw std::runtime_error("The installed copy could not be read back.");
            proof.add(raw.data(), raw.size());
            if (lba % kChunk == 0)
                step(kReadShare + (1.0f - kReadShare) * (float)lba / (float)sectors,
                     "Checking " + spec.name);
        }
        if (proof.hex() != spec.raw_sha256)
            throw std::runtime_error("The installed copy does not match the disc. Try again.");
        reader = DiscFolderReader();   // release its files before the rename
        DiscFolder folder;
        if (!folder.load(partial.path / kDiscFolderMap, &why) || !folder.write_stamp())
            throw std::runtime_error("The installed copy could not be recorded.");

        // Swap: the previous folder goes away only after the new one is in place.
        const fs::path previous = root / fs::u8path(spec.folder + ".previous");
        fs::remove_all(previous, ec);
        const bool had = fs::exists(final_folder, ec);
        if (had) fs::rename(final_folder, previous);
        fs::rename(partial.path, final_folder, ec);
        if (ec) {
            const std::string reason = ec.message();
            if (had) fs::rename(previous, final_folder, ec);
            throw std::runtime_error("The installed folder could not be put in place: " + reason);
        }
        fs::remove_all(previous, ec);
        if (progress) (void)progress(1.0f, "Installed");
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

}  // namespace PSXRecompV4
