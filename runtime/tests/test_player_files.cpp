// Files from earlier versions move to config/, saves/ and logs/ without losing anything.
#include "config_loader.h"
#include "player_files.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace PSXRecompV4;

static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}
static void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
static std::string get(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

int main() {
    const fs::path base = fs::temp_directory_path() / "psx_player_files_test";
    fs::remove_all(base);

    const fs::path old = base / fs::path(u8"versão antiga");
    for (const char* name : {"settings.toml", "input.ini", "keybinds.ini", "config.ini",
                             "launcher-window.ini", "bios.cfg", "disc.cfg", "netplay_secret", "moderation.ini"})
        put(old / name, std::string("old ") + name);
    put(old / "mods" / "state.toml", "choices");
    put(old / "gametime.save", "hours");
    put(old / "saves" / "card1.mcd", "card");
    put(old / "psx_last_run_report.json", "{}");
    put(old / "game.toml", "game");
    const auto now = fs::file_time_type::clock::now();
    for (int i = 0; i < 9; ++i) {
        const fs::path beat = old / ("psx_freeze_heartbeat_" + std::to_string(i) + ".json");
        put(beat, "{}");
        fs::last_write_time(beat, now - std::chrono::hours(i));
    }
    organize_player_files(old);
    for (const char* name : {"settings.toml", "input.ini", "keybinds.ini", "config.ini",
                             "launcher-window.ini", "bios.cfg", "disc.cfg", "netplay_secret", "moderation.ini"})
        check(get(old / "config" / name) == std::string("old ") + name && !fs::exists(old / name), name);
    check(get(old / "config" / "mods.toml") == "choices" && !fs::exists(old / "mods" / "state.toml"),
          "mod choices move to config/mods.toml");
    check(get(old / "saves" / "gametime.save") == "hours" && !fs::exists(old / "gametime.save"),
          "play time moves to saves/");
    check(get(old / "saves" / "card1.mcd") == "card", "memory cards are untouched");
    check(get(old / "game.toml") == "game", "the game's own files stay");
    check(fs::exists(old / "logs" / "psx_last_run_report.json"), "reports move to logs/");
    size_t beats = 0;
    for (const auto& entry : fs::directory_iterator(old / "logs"))
        beats += entry.path().filename().string().rfind("psx_freeze_heartbeat", 0) == 0;
    check(beats == 5 && fs::exists(old / "logs" / "psx_freeze_heartbeat_0.json") &&
              fs::exists(old / "logs" / "psx_freeze_heartbeat_4.json"),
          "the five newest heartbeats are kept");

    put(old / "settings.toml", "written by an older version");
    put(old / "config" / "settings.toml", "current");
    organize_player_files(old);
    check(get(old / "config" / "settings.toml") == "current", "current settings are never overwritten");
    check(get(old / "settings.toml") == "written by an older version", "the older file is not deleted");

    const fs::path fresh = base / "fresh";
    fs::create_directories(fresh);
    organize_player_files(fresh);
    check(fs::is_directory(fresh / "config") && fs::is_directory(fresh / "saves") &&
              fs::is_directory(fresh / "logs") && fs::is_empty(fresh / "config"),
          "a new install starts with empty folders");

    UserSettings settings;
    settings.has_bios_path = settings.has_disc_path = settings.has_memcard_dir = true;
    settings.bios_path = fresh / "bios" / "SCPH1001.BIN";
    settings.disc_path = fresh / "ex1" / "disc.map";
    settings.memcard_dir = base / "elsewhere";
    check(save_player_settings(player_config_path(fresh, "settings.toml"), settings), "settings are saved");
    const UserSettings back = load_user_settings(player_config_path(fresh, "settings.toml"));
    check(back.bios_path == fs::path("bios/SCPH1001.BIN") && back.disc_path == fs::path("ex1/disc.map"),
          "paths inside the game folder are stored relative to it");
    check(back.memcard_dir == base / "elsewhere", "paths outside stay absolute");

    fs::remove_all(base);
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
