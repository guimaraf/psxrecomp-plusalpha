/* A disc installed as a folder: the disc's own files plus a sector map.
 *
 *   ex1/disc.map          text index: which file backs which disc sectors
 *   ex1/disc.sys          raw sectors no file owns (license, volume, directories)
 *   ex1/SYSTEM.CNF ...    ordinary files, user data only
 *   ex1/MOVIE/A.STR ...   files with their own sector format, raw 2352 bytes
 *   ex1/disc.ok           host file stamps of the last full verification
 *
 * Every raw sector of the original image can be rebuilt from the folder, so
 * the CD controller, the TOC and mods see exactly the disc that was installed.
 * disc_install.cpp proves that byte for byte before a folder becomes usable. */
#pragma once

#include "psx_sha256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace PSXRecompV4 {

inline constexpr char kDiscFolderMap[] = "disc.map";
inline constexpr char kDiscFolderSystem[] = "disc.sys";
inline constexpr char kDiscFolderStamp[] = "disc.ok";
inline constexpr char kDiscFolderMagic[] = "PSXDISC 1";

inline bool is_disc_folder_map(const std::filesystem::path& path) {
    std::string name = path.filename().string();
    for (char& c : name) c = (char)std::tolower((unsigned char)c);
    return name == kDiscFolderMap;
}

struct DiscFolderEntry {
    enum class Kind : char { Data = 'D', Raw = 'R', System = 'S' };
    Kind kind = Kind::Data;
    uint32_t lba = 0;
    uint32_t count = 0;
    uint64_t bytes = 0;        /* Data: exact file size. Raw/System: count * 2352. */
    uint32_t first = 0;        /* System: first sector inside disc.sys */
    std::string path;          /* '/' separated, relative to the folder */
};

/* Mode 2 Form 1 sector as mastering tools write it: the header of its own
 * address, subheader 08 (89 on a file's last sector), EDC and ECC. */
inline void disc_folder_form1_sector(uint32_t lba, bool last, const uint8_t* user,
                                     uint8_t* out) {
    struct Tables {
        std::array<uint32_t, 256> edc{};
        std::array<uint8_t, 256> forward{}, backward{};
        Tables() {
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t e = i;
                for (int b = 0; b < 8; ++b) e = (e >> 1) ^ ((e & 1) ? 0xD8018001u : 0u);
                edc[i] = e;
                const uint32_t j = (i << 1) ^ ((i & 0x80) ? 0x11Du : 0u);
                forward[i] = (uint8_t)j;
                backward[i ^ (uint8_t)j] = (uint8_t)i;
            }
        }
    };
    static const Tables tables;
    const auto bcd = [](uint32_t v) { return (uint8_t)((v / 10u) << 4 | v % 10u); };
    const uint32_t frame = lba + 150u;
    out[0] = 0;
    std::memset(out + 1, 0xFF, 10);
    out[11] = 0;
    /* ECC treats the header as zero in Mode 2, so it is written last. */
    std::memset(out + 12, 0, 4);
    const uint8_t sub[4] = {0, 0, (uint8_t)(last ? 0x89 : 0x08), 0};
    std::memcpy(out + 16, sub, 4);
    std::memcpy(out + 20, sub, 4);
    std::memcpy(out + 24, user, 2048);
    uint32_t edc = 0;
    for (size_t i = 16; i < 2072; ++i) edc = tables.edc[(edc ^ out[i]) & 0xFF] ^ (edc >> 8);
    for (int i = 0; i < 4; ++i) out[2072 + i] = (uint8_t)(edc >> (8 * i));
    const auto ecc = [&](uint32_t major_count, uint32_t minor_count, uint32_t major_mult,
                         uint32_t minor_inc, uint8_t* dest) {
        const uint32_t size = major_count * minor_count;
        for (uint32_t major = 0; major < major_count; ++major) {
            uint32_t index = (major >> 1) * major_mult + (major & 1);
            uint8_t a = 0, b = 0;
            for (uint32_t minor = 0; minor < minor_count; ++minor) {
                const uint8_t v = out[12 + index];
                index += minor_inc;
                if (index >= size) index -= size;
                a ^= v;
                b ^= v;
                a = tables.forward[a];
            }
            a = tables.backward[tables.forward[a] ^ b];
            dest[major] = a;
            dest[major + major_count] = (uint8_t)(a ^ b);
        }
    };
    ecc(86, 24, 2, 86, out + 2076);
    ecc(52, 43, 86, 88, out + 2248);
    out[12] = bcd(frame / 4500u);
    out[13] = bcd(frame / 75u % 60u);
    out[14] = bcd(frame % 75u);
    out[15] = 2;
}

inline std::string disc_folder_hex(const uint8_t digest[32]) {
    std::string out;
    for (int i = 0; i < 32; ++i) {
        out += "0123456789abcdef"[digest[i] >> 4];
        out += "0123456789abcdef"[digest[i] & 15];
    }
    return out;
}

struct DiscFolder {
    std::filesystem::path root;
    uint32_t sectors = 0;
    uint32_t raw_crc32 = 0;
    std::string raw_sha256;    /* whole image, 2352-byte sectors */
    std::string data_sha256;   /* whole image, 2048-byte user data */
    std::vector<DiscFolderEntry> entries;   /* sorted, contiguous, [0, sectors) */
    std::string text;          /* the map as stored */

    std::filesystem::path file(const DiscFolderEntry& e) const {
        return root / std::filesystem::u8path(e.path);
    }

    /* Structure only: every sector covered exactly once by a contained path. */
    static bool parse(const std::string& text, DiscFolder& out, std::string* error) {
        const auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };
        std::istringstream in(text);
        std::string line;
        out.entries.clear();
        out.text = text;
        out.sectors = 0;
        if (!std::getline(in, line) || line != kDiscFolderMagic)
            return fail("unsupported disc.map version");
        uint32_t next = 0;
        bool ended = false;
        while (std::getline(in, line)) {
            if (ended) return fail("disc.map has data after its end");
            std::istringstream row(line);
            std::string key;
            row >> key;
            if (key == "sectors") row >> out.sectors;
            else if (key == "crc32") row >> std::hex >> out.raw_crc32;
            else if (key == "raw_sha256") row >> out.raw_sha256;
            else if (key == "data_sha256") row >> out.data_sha256;
            else if (key == "end") ended = true;
            else if (key == "D" || key == "R" || key == "S") {
                DiscFolderEntry e;
                e.kind = (DiscFolderEntry::Kind)key[0];
                row >> e.lba >> e.count;
                if (e.kind == DiscFolderEntry::Kind::Data) row >> e.bytes;
                else e.bytes = (uint64_t)e.count * 2352u;
                if (e.kind == DiscFolderEntry::Kind::System) {
                    row >> e.first;
                    e.path = kDiscFolderSystem;
                } else {
                    row.get();
                    std::getline(row, e.path);
                    const auto p = std::filesystem::u8path(e.path);
                    if (e.path.empty() || p.has_root_path() ||
                        e.path.find_first_of("\\:") != std::string::npos)
                        return fail("disc.map names an invalid path");
                    for (const auto& part : p)
                        if (part == ".." || part == "." || part.empty())
                            return fail("disc.map names an invalid path");
                }
                if (row.fail() || e.lba != next || !e.count ||
                    e.count > std::numeric_limits<uint32_t>::max() - e.lba ||
                    (e.kind == DiscFolderEntry::Kind::Data &&
                     (e.bytes + 2047u) / 2048u != e.count))
                    return fail("disc.map has an invalid sector range");
                next = e.lba + e.count;
                out.entries.push_back(std::move(e));
                continue;
            } else return fail("disc.map has an unknown entry");
            if (row.fail()) return fail("disc.map is malformed");
        }
        if (!ended || !out.sectors || next != out.sectors ||
            out.raw_sha256.size() != 64 || out.data_sha256.size() != 64)
            return fail("disc.map is incomplete");
        return true;
    }

    bool load(const std::filesystem::path& map, std::string* error = nullptr) {
        std::ifstream in(map, std::ios::binary);
        if (!in) {
            if (error) *error = "cannot read " + map.string();
            return false;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        root = map.parent_path();
        return parse(buffer.str(), *this, error);
    }

    /* Every backing file exists with the size the map declares. */
    bool complete(std::string* error = nullptr) const {
        uint64_t system_end = 0;
        std::error_code ec;
        for (const DiscFolderEntry& e : entries) {
            if (e.kind == DiscFolderEntry::Kind::System) {
                system_end = std::max(system_end, ((uint64_t)e.first + e.count) * 2352u);
                continue;
            }
            if (std::filesystem::file_size(file(e), ec) != e.bytes || ec) {
                if (error) *error = "missing or changed file: " + e.path;
                return false;
            }
        }
        if (system_end &&
            (std::filesystem::file_size(root / kDiscFolderSystem, ec) != system_end || ec)) {
            if (error) *error = std::string("missing or changed file: ") + kDiscFolderSystem;
            return false;
        }
        return true;
    }

    /* Identity of the map plus size and write time of every file. Copying the
     * folder keeps it; editing or replacing any file changes it. */
    std::string stamp() const {
        std::ostringstream out;
        out << text;
        std::string previous;
        std::error_code ec;
        for (const DiscFolderEntry& e : entries) {
            if (e.path == previous) continue;
            if (e.kind == DiscFolderEntry::Kind::System) previous = e.path;
            const auto path = file(e);
            const auto size = std::filesystem::file_size(path, ec);
            if (ec) return {};
            const auto time = std::filesystem::last_write_time(path, ec);
            if (ec) return {};
            out << e.path << ' ' << size << ' ' << time.time_since_epoch().count() << '\n';
        }
        const std::string all = out.str();
        uint8_t digest[32];
        psx_sha256_compute(reinterpret_cast<const uint8_t*>(all.data()), all.size(), digest);
        return disc_folder_hex(digest);
    }

    bool stamped() const {
        std::ifstream in(root / kDiscFolderStamp, std::ios::binary);
        std::string saved;
        if (!(in >> saved)) return false;
        const std::string now = stamp();
        return !now.empty() && now == saved;
    }

    bool write_stamp() const {
        const std::string now = stamp();
        if (now.empty()) return false;
        std::ofstream out(root / kDiscFolderStamp, std::ios::binary | std::ios::trunc);
        out << now << '\n';
        out.close();
        return !out.fail();
    }
};

class DiscFolderReader {
public:
    bool open(const std::filesystem::path& map, std::string* error = nullptr) {
        handles_.clear();
        return folder_.load(map, error) && folder_.complete(error);
    }
    const DiscFolder& folder() const { return folder_; }

    bool read_raw(uint32_t lba, uint8_t* out) {
        const DiscFolderEntry* e = find(lba);
        if (!e) return false;
        const uint32_t index = lba - e->lba;
        if (e->kind != DiscFolderEntry::Kind::Data)
            return read(*e, ((uint64_t)e->first + index) * 2352u, out, 2352);
        uint8_t user[2048];
        if (!read_data(*e, index, user)) return false;
        disc_folder_form1_sector(lba, index + 1 == e->count, user, out);
        return true;
    }

    bool read_user(uint32_t lba, uint8_t* out) {
        const DiscFolderEntry* e = find(lba);
        if (!e) return false;
        const uint32_t index = lba - e->lba;
        if (e->kind == DiscFolderEntry::Kind::Data) return read_data(*e, index, out);
        return read(*e, ((uint64_t)e->first + index) * 2352u + 24u, out, 2048);
    }

private:
    struct Handle { std::string path; std::ifstream file; uint64_t at = 0; };

    const DiscFolderEntry* find(uint32_t lba) const {
        const auto& all = folder_.entries;
        auto at = std::upper_bound(all.begin(), all.end(), lba,
            [](uint32_t v, const DiscFolderEntry& e) { return v < e.lba; });
        if (at == all.begin()) return nullptr;
        --at;
        return lba - at->lba < at->count ? &*at : nullptr;
    }

    bool read_data(const DiscFolderEntry& e, uint32_t index, uint8_t* out) {
        const uint64_t offset = (uint64_t)index * 2048u;
        const size_t size = (size_t)std::min<uint64_t>(2048u, e.bytes - offset);
        std::memset(out + size, 0, 2048 - size);
        return read(e, offset, out, size);
    }

    bool read(const DiscFolderEntry& e, uint64_t offset, uint8_t* out, size_t size) {
        auto it = std::find_if(handles_.begin(), handles_.end(),
            [&](const Handle& h) { return h.path == e.path; });
        if (it == handles_.end()) {
            Handle h{e.path, std::ifstream(folder_.file(e), std::ios::binary), 0};
            if (!h.file) return false;
            if (handles_.size() >= kMaxHandles) handles_.pop_back();
            handles_.insert(handles_.begin(), std::move(h));
        } else if (it != handles_.begin()) {
            std::rotate(handles_.begin(), it, it + 1);
        }
        Handle& h = handles_.front();
        /* A seek discards the stream buffer; sequential reads keep it. */
        if (!h.file || h.at != offset) {
            h.file.clear();
            h.file.seekg((std::streamoff)offset, std::ios::beg);
        }
        h.file.read(reinterpret_cast<char*>(out), (std::streamsize)size);
        const bool ok = h.file.gcount() == (std::streamsize)size;
        h.at = ok ? offset + size : UINT64_MAX;
        return ok;
    }

    static constexpr size_t kMaxHandles = 8;
    DiscFolder folder_;
    std::vector<Handle> handles_;
};

enum class DiscFolderCheck { Unchanged, Verified, Damaged };

/* Trust the recorded identity only while no file changed since the last full
 * verification; otherwise rebuild the whole image and compare its hash. */
inline DiscFolderCheck check_disc_folder(const std::filesystem::path& map, DiscFolder& folder,
                                         std::string* error = nullptr) {
    DiscFolderReader reader;
    if (!reader.open(map, error)) return DiscFolderCheck::Damaged;
    folder = reader.folder();
    if (folder.stamped()) return DiscFolderCheck::Unchanged;
    psx_sha256_ctx hash, data_hash;
    psx_sha256_init(&hash);
    psx_sha256_init(&data_hash);
    uint8_t sector[2352], digest[32], data_digest[32];
    for (uint32_t lba = 0; lba < folder.sectors; ++lba) {
        if (!reader.read_raw(lba, sector)) {
            if (error) *error = "cannot read installed sector " + std::to_string(lba);
            return DiscFolderCheck::Damaged;
        }
        psx_sha256_update(&hash, sector, sizeof(sector));
        psx_sha256_update(&data_hash, sector + 24, 2048);
    }
    psx_sha256_final(&hash, digest);
    psx_sha256_final(&data_hash, data_digest);
    if (disc_folder_hex(digest) != folder.raw_sha256 ||
        disc_folder_hex(data_digest) != folder.data_sha256) {
        if (error) *error = "the installed files no longer match the original disc";
        return DiscFolderCheck::Damaged;
    }
    (void)folder.write_stamp();   /* read-only folder: verified again next time */
    return DiscFolderCheck::Verified;
}

}  // namespace PSXRecompV4
