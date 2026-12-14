#include "window_fullscreen.h"
#if defined(PSX_SDL3)
#include <SDL3/SDL_main.h>
#endif
#include <cstdio>

static int failures;
static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s (%s)\n", message, SDL_GetError()); ++failures; }
}

static void test_pick_refresh() {
    const int panel[] = {50, 59, 60, 120, 144};
    const int no59[] = {50, 60, 120, 144};
    const int high[] = {120, 144};
    const int pal[] = {50, 60};
    check(psx_fullscreen_pick_refresh(panel, 5, 144, 59.94, 0.0) == 59, "59.94 picks the 59 (59.94) mode");
    check(psx_fullscreen_pick_refresh(no59, 4, 144, 59.94, 0.0) == 60, "59.94 falls back to 60 within 2%");
    check(psx_fullscreen_pick_refresh(high, 2, 144, 59.94, 0.0) == 0, "no multiple (120) is ever chosen");
    check(psx_fullscreen_pick_refresh(panel, 5, 59, 59.94, 0.0) == 0, "already on the chosen rate: no change");
    check(psx_fullscreen_pick_refresh(pal, 2, 60, 50.0, 0.0) == 50, "50 Hz target picks 50");
    check(psx_fullscreen_pick_refresh(panel, 5, 144, 0.0, 0.0) == 0, "no target: no change");
    const int nosix[] = {50, 59, 120, 144};
    const int ntsc2[] = {59, 60, 119, 120, 144};
    check(psx_fullscreen_pick_refresh(panel, 5, 144, 59.94, 60.0) == 60, "other monitor at 60 Hz: pick 60");
    check(psx_fullscreen_pick_refresh(panel, 5, 144, 59.94, 59.94) == 59, "other monitor at 59.94: pick 59");
    check(psx_fullscreen_pick_refresh(panel, 5, 144, 59.94, 144.0) == 59, "other monitor far (144): old rule");
    check(psx_fullscreen_pick_refresh(nosix, 4, 144, 59.94, 60.0) == 59, "no 60 mode: keeps 59");
    check(psx_fullscreen_pick_refresh(panel, 5, 60, 59.94, 60.0) == 0, "already on the chosen rate with other at 60");
    check(psx_fullscreen_pick_refresh(ntsc2, 5, 144, 119.88, 120.0) == 120, "119.88 target, other at 120: pick 120");
    check(psx_fullscreen_pick_refresh(pal, 2, 60, 50.0, 60.0) == 50, "60 is not within 2% of 50: pick 50");
    check(psx_fullscreen_pick_refresh(high, 2, 144, 59.94, 60.0) == 0, "no mode within 2% of target: none");
}

int main() {
    test_pick_refresh();
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) return 1;
    SDL_Window* window = SDL_CreateWindow("Fullscreen regression", 100, 100,
                                          640, 480, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    if (!window) return 1;
    PsxWindowFullscreen state;
    SDL_SetWindowPosition(window, 100, 100);
    int old_x, old_y, old_w, old_h;
    SDL_GetWindowPosition(window, &old_x, &old_y);
    SDL_GetWindowSize(window, &old_w, &old_h);
#if defined(PSX_SDL3)
    const SDL_DisplayID original_display = SDL_GetDisplayForWindow(window);
    SDL_DisplayMode original_mode{};
    check(SDL_GetCurrentDisplayMode(original_display, &original_mode) == 0, "read desktop display mode");
    SDL_ShowCursor();
#endif
    for (int i = 0; i < 3; ++i) {
        check(psx_window_fullscreen_set(window, &state, 1) == 0, "enter borderless");
#if defined(_WIN32) && defined(PSX_SDL3)
        check(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN), "borderless never arms native fullscreen");
        check((SDL_GetWindowFlags(window) & SDL_WINDOW_BORDERLESS) != 0, "borderless has no decorations");
        check(SDL_GetWindowFullscreenMode(window) == nullptr, "borderless has no exclusive display mode");
        SDL_Rect bounds{};
        SDL_GetDisplayBounds(SDL_GetDisplayForWindow(window), &bounds);
        int full_w, full_h; SDL_GetWindowSize(window, &full_w, &full_h);
        check(full_w == bounds.w && full_h == bounds.h + 1,
              "borderless covers the current display (one row over: stays composed)");
        check(!SDL_CursorVisible(), "fullscreen cursor hidden");
        SDL_DisplayMode current{};
        check(SDL_GetCurrentDisplayMode(original_display, &current) == 0 &&
              current.w == original_mode.w && current.h == original_mode.h &&
              current.refresh_rate == original_mode.refresh_rate,
              "borderless does not change the desktop display mode");
#endif
        check(psx_window_fullscreen_set(window, &state, 0) == 0, "leave borderless");
        int x, y, w, h;
        SDL_GetWindowPosition(window, &x, &y);
        SDL_GetWindowSize(window, &w, &h);
        check(x == old_x && y == old_y && w == old_w && h == old_h, "original window geometry restored");
        check(!(SDL_GetWindowFlags(window) & SDL_WINDOW_BORDERLESS), "window border restored");
        check((SDL_GetWindowFlags(window) & SDL_WINDOW_RESIZABLE) != 0, "resizability restored");
#if defined(PSX_SDL3)
        check(SDL_CursorVisible(), "windowed cursor visibility restored");
#endif
    }
    check(psx_window_fullscreen_set(window, &state, 2) == 0, "enter exclusive");
#if defined(PSX_SDL3)
    check(SDL_GetWindowFullscreenMode(window) != nullptr, "exclusive selects an explicit display mode");
#endif
    check(psx_window_fullscreen_set(window, &state, 1) == 0, "exclusive to borderless");
    check(psx_window_fullscreen_set(window, &state, 0) == 0, "borderless to windowed");
    check(psx_window_fullscreen_set(window, &state, 3) == -1 && state.mode == 0, "invalid mode leaves window unchanged");
#if defined(PSX_SDL3)
    SDL_HideCursor();
    check(psx_window_fullscreen_set(window, &state, 1) == 0, "enter borderless with cursor already hidden");
    check(psx_window_fullscreen_set(window, &state, 0) == 0 && !SDL_CursorVisible(),
          "windowed mode preserves a previously hidden cursor");
    SDL_ShowCursor();
    SDL_MaximizeWindow(window);
    SDL_SyncWindow(window);
    const bool was_maximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
    check(psx_window_fullscreen_set(window, &state, 1) == 0, "maximized to borderless");
    check(psx_window_fullscreen_set(window, &state, 0) == 0, "borderless restores maximized window");
    SDL_SyncWindow(window);
    check(!was_maximized || (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED),
          "original maximized state restored");
#endif
    SDL_DestroyWindow(window);
    SDL_Quit();
    return failures ? 1 : 0;
}
