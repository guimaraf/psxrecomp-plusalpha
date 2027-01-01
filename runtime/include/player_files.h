/* player_files.h - where the files the game writes live, beside the executable:
 *
 *   config/  settings, bindings, mod choices, online account
 *   saves/   memory cards, save states, play time
 *   logs/    run report, heartbeats and crash dumps
 *
 * See docs/PLAYER_FILES.md. */
#ifndef PSXRECOMP_PLAYER_FILES_H
#define PSXRECOMP_PLAYER_FILES_H

#include <filesystem>

namespace PSXRecompV4 {

struct UserSettings;

/* config/<name> in the game folder. */
std::filesystem::path player_config_path(const std::filesystem::path& game_dir, const char* name);

/* The mod choices: config/mods.toml. */
std::filesystem::path player_mods_state_path(const std::filesystem::path& game_dir);

/* Create the folders and move files that earlier versions wrote beside the
 * executable. A player's file is never overwritten or deleted: when both places
 * hold one, the new place wins and the old file stays where it is. */
void organize_player_files(const std::filesystem::path& game_dir);

/* Keep the newest `keep` heartbeats and the newest `keep` freeze dumps. */
void prune_log_files(const std::filesystem::path& logs_dir, size_t keep);

/* save_user_settings() for config/settings.toml: files inside the game folder
 * are stored relative to that folder, which is how they are read back. */
bool save_player_settings(const std::filesystem::path& path, const UserSettings& settings);

}  // namespace PSXRecompV4

#endif
