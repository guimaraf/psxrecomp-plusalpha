#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace PSXRecompV4 {

/* Canonical bytes are an immutable, engine-owned snapshot. Plugins never
 * reopen the selected file after verification. The PSX domain contains the
 * first data track's 2048-byte sector payloads, excluding CD audio. */
bool load_mod_media(const std::filesystem::path& path,
                    const std::string& format, uint64_t expected_size,
                    const std::string& expected_sha256,
                    std::shared_ptr<const std::vector<uint8_t>>& bytes,
                    std::string* error = nullptr);

/* The same verified disc, installed as a folder (disc_folder.h). Files are read
 * when first asked for and stay in memory, immutable, as long as the volume. */
class ModDiscVolume {
public:
    virtual ~ModDiscVolume() = default;
    /* `path` is '/' separated and case-insensitive. The bytes are the file's
     * canonical user data and live as long as the volume. */
    virtual bool file(const std::string& path, const uint8_t** bytes, uint64_t* size) = 0;
    virtual uint64_t size() const = 0;   /* canonical image size */
};

/* Open an installed disc.map whose image has this canonical size and SHA-256.
 * Volumes are shared while a plan owns one and the folder is unchanged. */
bool open_mod_disc_volume(const std::filesystem::path& map, uint64_t expected_size,
                          const std::string& expected_sha256,
                          std::shared_ptr<ModDiscVolume>& volume,
                          std::string* error = nullptr);

/* Look a file up in a canonical in-memory image (load_mod_media "psx-disc"). */
bool find_mod_media_file(const std::vector<uint8_t>& image, const std::string& path,
                         const uint8_t** bytes, uint64_t* size);

} // namespace PSXRecompV4
