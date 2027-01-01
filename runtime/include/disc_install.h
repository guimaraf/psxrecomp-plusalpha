/* Install a player's own disc image as a folder (see disc_folder.h). */
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace PSXRecompV4 {

/* One disc a title can install, from game.toml [[install_disc]]. */
struct DiscInstallSpec {
    std::string folder;        /* folder name beside the executable, and the id mods use */
    std::string name;
    std::string note;          /* what it is for; shown for optional discs */
    std::string raw_sha256;    /* the only accepted image, 2352-byte sectors */
    bool required = false;
    bool boot = false;         /* the disc the game itself runs from */
};

/* Read [[install_disc]] from a game.toml. No table gives an empty list; a
 * malformed one fails with a message naming the problem. */
bool load_disc_install_specs(const std::filesystem::path& game_toml,
                             std::vector<DiscInstallSpec>& specs, std::string* error);

enum class DiscInstallState { Missing, Ready, Damaged };

std::filesystem::path disc_install_map(const std::filesystem::path& root,
                                       const std::string& folder);

/* Ready means the files are the accepted disc. Quick while nothing changed since
 * the last verification; otherwise (a copied folder that lost its write times,
 * an edited file) the whole image is verified once, which takes seconds. */
DiscInstallState disc_install_state(const std::filesystem::path& root,
                                    const DiscInstallSpec& spec,
                                    std::string* detail = nullptr);

/* pct is 0..1; return false to cancel. */
using DiscInstallProgress = std::function<bool(float pct, const char* message)>;

/* Extract `source` (CUE, raw BIN or CHD) into root/<folder>, rebuild the whole
 * image from the extracted files, and publish the folder only when both the
 * source and the rebuilt image match spec.raw_sha256. The source is only read;
 * an existing install stays in place until the new one is proven. */
bool install_disc(const std::filesystem::path& source, const std::filesystem::path& root,
                  const DiscInstallSpec& spec, const DiscInstallProgress& progress,
                  std::string* error);

}  // namespace PSXRecompV4
