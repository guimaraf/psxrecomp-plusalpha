#include "mod_media.h"
#include "cue_sheet.h"
#include "disc_folder.h"
#include "host_file_identity.h"
#include "iso_reader.h"
#include "psx_sha256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>

namespace PSXRecompV4 {
namespace {
constexpr uint64_t kMaxMediaBytes = 512ull * 1024 * 1024;

uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint32_t be32(const uint8_t* p) {
    return uint32_t(p[3]) | (uint32_t(p[2]) << 8) |
           (uint32_t(p[1]) << 16) | (uint32_t(p[0]) << 24);
}

void read_disc_sector(PS1::ISOReader& reader, uint32_t lba, uint8_t* out) {
    std::array<uint8_t, 2352> raw{};
    if (reader.ReadRawSector(lba, raw.data())) {
        if (raw[15] != 1 && raw[15] != 2)
            throw std::runtime_error("donor volume contains a non-data sector");
        std::memcpy(out, raw.data() + (raw[15] == 1 ? 16 : 24), 2048);
    } else if (!reader.ReadSector(lba, out)) {
        throw std::runtime_error("cannot read donor volume sector");
    }
}

/* A verified snapshot stays reusable for as long as a plan still owns it, so
 * committing the same selection again (launcher Play, then boot) does not read
 * and hash a whole donor disc twice. Only weak references are kept here: the
 * bytes are freed with the last plan that uses them. */
using MediaBytes = std::vector<uint8_t>;
std::mutex snapshot_mutex;
std::map<std::string, std::weak_ptr<const MediaBytes>> snapshots;

/* Small media is cheaper to read again than to track. */
constexpr uint64_t kMinSharedBytes = 1024 * 1024;

/* Names the request and the current state of every file behind it. Empty when
 * the host cannot vouch for a file; such media is always read again. */
std::string snapshot_key(const std::filesystem::path& path,
                         const std::string& format, uint64_t expected_size,
                         const std::string& expected_sha256) {
    if (expected_size < kMinSharedBytes) return {};
    std::string stamp;
    if (!host_file_identity(path, stamp)) return {};
    std::string key = format + '\n' + std::to_string(expected_size) + '\n' +
                      expected_sha256 + '\n' + stamp + '\n';
    if (path_has_extension_ci(path, ".cue")) {
        for (const CueFileRef& file : parse_cue_sheet(path).files) {
            if (!host_file_identity(file.path, stamp)) return {};
            key += stamp + '\n';
        }
    }
    return key;
}

std::shared_ptr<const MediaBytes> find_snapshot(const std::string& key) {
    if (key.empty()) return {};
    std::lock_guard<std::mutex> lock(snapshot_mutex);
    const auto found = snapshots.find(key);
    return found == snapshots.end() ? nullptr : found->second.lock();
}

void remember_snapshot(const std::string& key,
                       const std::shared_ptr<const MediaBytes>& bytes) {
    std::lock_guard<std::mutex> lock(snapshot_mutex);
    for (auto it = snapshots.begin(); it != snapshots.end();)
        it = it->second.expired() ? snapshots.erase(it) : std::next(it);
    snapshots[key] = bytes;
}
} // namespace

bool load_mod_media(const std::filesystem::path& path,
                    const std::string& format, uint64_t expected_size,
                    const std::string& expected_sha256,
                    std::shared_ptr<const std::vector<uint8_t>>& bytes,
                    std::string* error) {
    bytes.reset();
    if (error) error->clear();
    try {
        if (!expected_size || expected_size > kMaxMediaBytes ||
            expected_sha256.size() != 64 ||
            !std::all_of(expected_sha256.begin(), expected_sha256.end(),
                         [](char c) { return (c >= '0' && c <= '9') ||
                                             (c >= 'a' && c <= 'f'); }))
            throw std::runtime_error("invalid donor size or SHA-256");
        const std::string key =
            snapshot_key(path, format, expected_size, expected_sha256);
        if ((bytes = find_snapshot(key))) return true;
        auto data = std::make_shared<std::vector<uint8_t>>();
        if (format == "psx-disc") {
            PS1::ISOReader reader;
            if (!reader.Open(path.string()))
                throw std::runtime_error("cannot open donor disc");
            std::array<uint8_t, 2048> pvd{};
            read_disc_sector(reader, 16, pvd.data());
            if (pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001", 5) ||
                pvd[6] != 1 || pvd[128] != 0 || pvd[129] != 8 ||
                pvd[130] != 8 || pvd[131] != 0)
                throw std::runtime_error("donor disc is not a 2048-byte ISO9660 volume");
            const uint32_t declared_count = le32(pvd.data() + 80);
            /* Retail mixed-mode discs may declare the whole disc, including
             * audio, as their ISO volume size. The actual data-track boundary
             * comes from the TOC or the single-file image length. */
            const uint32_t count = reader.TrackCount() > 1
                ? reader.TrackPregapLBA(2) : reader.GetSectorCount();
            if (reader.TrackIsAudio(1) || reader.TrackStartLBA(1) != 0 ||
                declared_count != be32(pvd.data() + 84) || declared_count < count ||
                count <= 16 || uint64_t(count) * 2048 != expected_size)
                throw std::runtime_error("donor data-track size does not match");
            data->resize(static_cast<size_t>(expected_size));
            for (uint32_t i = 0; i < count; ++i)
                read_disc_sector(reader, i, data->data() + size_t(i) * 2048);
        } else if (format == "file" || format == "n64-rom") {
            if (std::filesystem::file_size(path) != expected_size)
                throw std::runtime_error("donor file size does not match");
            if (format == "n64-rom" &&
                (expected_size < 64 || expected_size % 4 || expected_size > 64ull * 1024 * 1024))
                throw std::runtime_error("invalid N64 ROM size");
            std::ifstream input(path, std::ios::binary);
            data->resize(static_cast<size_t>(expected_size));
            if (!input.read(reinterpret_cast<char*>(data->data()),
                            static_cast<std::streamsize>(expected_size)) ||
                input.peek() != std::char_traits<char>::eof())
                throw std::runtime_error("cannot read complete donor file");
            if (format == "n64-rom") {
                const uint32_t magic = be32(data->data());
                if (magic == 0x37804012) {
                    for (size_t i = 0; i < data->size(); i += 2)
                        std::swap((*data)[i], (*data)[i + 1]);
                } else if (magic == 0x40123780) {
                    for (size_t i = 0; i < data->size(); i += 4)
                        std::reverse(data->begin() + i, data->begin() + i + 4);
                } else if (magic != 0x80371240) {
                    throw std::runtime_error("unrecognized N64 ROM byte order");
                }
            }
        } else {
            throw std::runtime_error("unsupported donor media format");
        }
        uint8_t digest[32];
        psx_sha256_compute(data->data(), data->size(), digest);
        static const char hex[] = "0123456789abcdef";
        std::string actual(64, '0');
        for (size_t i = 0; i < 32; ++i) {
            actual[i * 2] = hex[digest[i] >> 4];
            actual[i * 2 + 1] = hex[digest[i] & 15];
        }
        if (actual != expected_sha256)
            throw std::runtime_error("donor SHA-256 does not match");
        bytes = std::move(data);
        /* Not reusable if a file changed while it was being read. */
        if (!key.empty() &&
            key == snapshot_key(path, format, expected_size, expected_sha256))
            remember_snapshot(key, bytes);
        return true;
    } catch (const std::exception& e) {
        bytes.reset();
        if (error) *error = e.what();
        return false;
    }
}

namespace {
constexpr uint64_t kMaxVolumeFileBytes = 64ull * 1024 * 1024;

std::string upper(std::string text) {
    for (char& c : text) c = (char)std::toupper((unsigned char)c);
    return text;
}

class FolderVolume final : public ModDiscVolume {
public:
    bool open(const std::filesystem::path& map, std::string* error) {
        if (!reader_.open(map, error)) return false;
        const auto& entries = reader_.folder().entries;
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].kind != DiscFolderEntry::Kind::System)
                index_.emplace(upper(entries[i].path), i);
        return true;
    }
    uint64_t size() const override { return uint64_t(reader_.folder().sectors) * 2048u; }
    bool file(const std::string& path, const uint8_t** bytes, uint64_t* size) override {
        const std::string key = upper(path);
        std::lock_guard<std::mutex> lock(mutex_);
        auto cached = files_.find(key);
        if (cached == files_.end()) {
            const auto found = index_.find(key);
            if (found == index_.end()) return false;
            const DiscFolderEntry& e = reader_.folder().entries[found->second];
            const uint64_t length = e.kind == DiscFolderEntry::Kind::Data
                ? e.bytes : uint64_t(e.count) * 2048u;
            if (length > kMaxVolumeFileBytes) return false;
            std::vector<uint8_t> data(size_t(e.count) * 2048u);
            for (uint32_t i = 0; i < e.count; ++i)
                if (!reader_.read_user(e.lba + i, data.data() + size_t(i) * 2048u)) return false;
            data.resize(size_t(length));
            cached = files_.emplace(key, std::move(data)).first;
        }
        *bytes = cached->second.data();
        *size = cached->second.size();
        return true;
    }
private:
    std::mutex mutex_;
    DiscFolderReader reader_;
    std::map<std::string, size_t> index_;
    std::map<std::string, std::vector<uint8_t>> files_;   /* node-based: stable bytes */
};

std::mutex volume_mutex;
std::map<std::string, std::weak_ptr<ModDiscVolume>> volumes;
} // namespace

bool open_mod_disc_volume(const std::filesystem::path& map, uint64_t expected_size,
                          const std::string& expected_sha256,
                          std::shared_ptr<ModDiscVolume>& volume, std::string* error) {
    volume.reset();
    if (error) error->clear();
    try {
        DiscFolder folder;
        std::string why;
        if (check_disc_folder(map, folder, &why) == DiscFolderCheck::Damaged)
            throw std::runtime_error("installed disc is damaged (" + why +
                                     "); install it again from the launcher");
        if (folder.data_sha256 != expected_sha256 ||
            uint64_t(folder.sectors) * 2048u != expected_size)
            throw std::runtime_error("the installed disc is not the one this mod needs");
        const std::string key = map.u8string() + '\n' + folder.stamp();
        std::lock_guard<std::mutex> lock(volume_mutex);
        for (auto it = volumes.begin(); it != volumes.end();)
            it = it->second.expired() ? volumes.erase(it) : std::next(it);
        if (const auto found = volumes.find(key); found != volumes.end())
            if ((volume = found->second.lock())) return true;
        auto opened = std::make_shared<FolderVolume>();
        if (!opened->open(map, &why)) throw std::runtime_error(why);
        volume = std::move(opened);
        volumes[key] = volume;
        return true;
    } catch (const std::exception& e) {
        volume.reset();
        if (error) *error = e.what();
        return false;
    }
}

bool find_mod_media_file(const std::vector<uint8_t>& image, const std::string& path,
                         const uint8_t** bytes, uint64_t* size) {
    if (image.size() < 17u * 2048u || std::memcmp(image.data() + 16u * 2048u + 1, "CD001", 5))
        return false;
    const uint8_t* record = image.data() + 16u * 2048u + 156;
    uint64_t lba = le32(record + 2), length = le32(record + 10);
    std::string rest = upper(path);
    while (!rest.empty()) {
        const size_t slash = rest.find('/');
        const std::string name = rest.substr(0, slash);
        rest = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
        const uint64_t end = lba * 2048u + length;
        if (name.empty() || end > image.size()) return false;
        bool found = false;
        for (uint64_t at = lba * 2048u; !found && at + 34 <= end;) {
            const uint8_t* r = image.data() + at;
            if (!r[0]) { at = (at / 2048u + 1) * 2048u; continue; }
            if (r[0] < 33 + r[32] || at + r[0] > end) return false;
            std::string entry(reinterpret_cast<const char*>(r + 33), r[32]);
            if (upper(entry.substr(0, entry.find(';'))) == name) {
                lba = le32(r + 2);
                length = le32(r + 10);
                found = true;
            }
            at += r[0];
        }
        if (!found) return false;
    }
    if (lba * 2048u + length > image.size()) return false;
    *bytes = image.data() + lba * 2048u;
    *size = length;
    return true;
}
} // namespace PSXRecompV4
