#include "player_files.h"

#include "config_loader.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace PSXRecompV4 {
namespace {

bool starts_with(const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; }
bool is_heartbeat(const std::string& name) { return starts_with(name, "psx_freeze_heartbeat"); }
bool is_freeze_dump(const std::string& name) { return starts_with(name, "psx_freeze_dump_"); }

bool is_log(const std::string& name) {
    return is_heartbeat(name) || is_freeze_dump(name) || name == "psx_last_run_report.json" ||
           name == "psx_crash.txt" || name == "psx_cps_exit_trace.json";
}

std::vector<fs::path> files_in(const fs::path& dir) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_regular_file(type_ec)) files.push_back(it->path());
    }
    return files;
}

void move_player_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::is_regular_file(from, ec) || fs::exists(to, ec) || ec) return;
    fs::rename(from, to, ec);
    /* In use or not ours to move: a copy still keeps the player's choices. */
    if (ec) fs::copy_file(from, to, fs::copy_options::none, ec);
    if (ec)
        std::fprintf(stderr, "psxrecomp: could not move %s to %s: %s\n", from.string().c_str(),
                     to.string().c_str(), ec.message().c_str());
}

}  // namespace

fs::path player_config_path(const fs::path& game_dir, const char* name) {
    return game_dir / "config" / name;
}

fs::path player_mods_state_path(const fs::path& game_dir) {
    return player_config_path(game_dir, "mods.toml");
}

void organize_player_files(const fs::path& game_dir) {
    std::error_code ec;
    for (const char* folder : {"config", "saves", "logs"}) fs::create_directories(game_dir / folder, ec);

    for (const char* name : {"settings.toml", "input.ini", "keybinds.ini", "config.ini",
                             "launcher-window.ini", "bios.cfg", "disc.cfg", "netplay_secret",
                             "moderation.ini"})
        move_player_file(game_dir / name, player_config_path(game_dir, name));
    move_player_file(game_dir / "mods" / "state.toml", player_mods_state_path(game_dir));
    move_player_file(game_dir / "gametime.save", game_dir / "saves" / "gametime.save");

    const fs::path logs = game_dir / "logs";
    if (!fs::is_directory(logs, ec)) return;
    for (const fs::path& file : files_in(game_dir))
        if (is_log(file.filename().string())) fs::rename(file, logs / file.filename(), ec);
    prune_log_files(logs, 5);
}

void prune_log_files(const fs::path& logs_dir, size_t keep) {
    for (const auto matches : {is_heartbeat, is_freeze_dump}) {
        std::vector<std::pair<fs::file_time_type, fs::path>> files;
        for (const fs::path& file : files_in(logs_dir)) {
            std::error_code ec;
            const auto written = fs::last_write_time(file, ec);
            if (!ec && matches(file.filename().string())) files.emplace_back(written, file);
        }
        std::sort(files.rbegin(), files.rend());
        for (size_t i = keep; i < files.size(); ++i) {
            std::error_code ec;
            fs::remove(files[i].second, ec);
        }
    }
}

bool save_player_settings(const fs::path& path, const UserSettings& settings) {
    const fs::path game_dir = path.parent_path().parent_path();
    UserSettings stored = settings;
    for (fs::path* file : {&stored.bios_path, &stored.disc_path, &stored.memcard_dir,
                           &stored.memcard1_path, &stored.memcard2_path})
        *file = relative_to_folder(*file, game_dir);
    return save_user_settings(path, stored);
}

}  // namespace PSXRecompV4
