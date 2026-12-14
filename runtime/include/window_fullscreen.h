#pragma once

#include "psx_sdl.h"
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cwchar>
#if defined(_WIN32) && defined(PSX_SDL3)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* On Windows/SDL3, borderless stays a normal desktop-sized window. Other
 * window managers retain native desktop fullscreen (Wayland owns placement). */
struct PsxWindowFullscreen {
    int mode = 0;
    int x = 0, y = 0, width = 0, height = 0;
    bool maximized = false;
    bool bordered = true;
    bool resizable = true;
    bool cursor_visible = true;
    /* Presentation rate requested while in fullscreen (Hz); 0 keeps the
     * desktop rate. Set by the caller before each psx_window_fullscreen_set.
     * Borderless on Windows switches the monitor's signal to the closest
     * integer-compatible rate and restores it on leaving fullscreen. */
    double match_refresh_hz = 0.0;
    /* The caller asked for this exact rate: other monitors are not considered. */
    bool match_refresh_exact = false;
    double applied_refresh_hz = 0.0;  /* target last acted on in borderless */
    bool refresh_switched = false;
    wchar_t refresh_device[32] = {};
};

/* Windows reports NTSC-family rates as integers: 23/29/59/119 really are
 * 23.976/29.97/59.94/119.88. */
static inline double psx_fullscreen_rate_hz(int rate)
{
    return (rate == 23 || rate == 29 || rate == 59 || rate == 119)
        ? (rate + 1) / 1.001 : (double)rate;
}

/* Pure rate choice. Returns the integer rate to request, or 0 to leave the
 * monitor alone: closest to target_hz within 0.2%, else within 2% (60 for
 * 59.94), else none (never a multiple such as 120). 0 also when the chosen
 * rate is already the current one.
 *
 * other_max_hz is the fastest real rate among the OTHER active monitors (0 when
 * there is none or it is unknown). The Windows compositor (DWM) follows the
 * fastest active monitor (measured): a game monitor at 59.94 Hz beside a 60.000
 * Hz one makes the compositor follow the second, and frames drop/repeat in
 * bursts. So when that other rate is within 2% of the target, pick, among the
 * rates within 2% of the target, the one closest to other_max_hz (ties go to
 * the one closest to the target); none within 2% of the target means 0. */
static inline int psx_fullscreen_pick_refresh(const int* rates, int count,
                                              int current_rate, double target_hz,
                                              double other_max_hz)
{
    if (!rates || count <= 0 || !(target_hz > 0.0)) return 0;
    int best = 0;
    double best_diff = 0.0;
    if (other_max_hz > 0.0 &&
        std::fabs(other_max_hz - target_hz) <= target_hz * 0.02) {
        double best_target_diff = 0.0;
        const double limit = target_hz * 0.02;
        for (int i = 0; i < count; ++i) {
            if (rates[i] <= 1) continue;
            const double hz = psx_fullscreen_rate_hz(rates[i]);
            const double target_diff = std::fabs(hz - target_hz);
            if (target_diff > limit) continue;
            const double diff = std::fabs(hz - other_max_hz);
            if (!best || diff < best_diff ||
                (diff == best_diff && target_diff < best_target_diff)) {
                best = rates[i];
                best_diff = diff;
                best_target_diff = target_diff;
            }
        }
        return best == current_rate ? 0 : best;
    }
    for (int tolerance_pass = 0; tolerance_pass < 2 && !best; ++tolerance_pass) {
        const double limit = target_hz * (tolerance_pass ? 0.02 : 0.002);
        for (int i = 0; i < count; ++i) {
            if (rates[i] <= 1) continue;
            const double diff = std::fabs(psx_fullscreen_rate_hz(rates[i]) - target_hz);
            if (diff <= limit && (!best || diff < best_diff)) {
                best = rates[i];
                best_diff = diff;
            }
        }
    }
    return best == current_rate ? 0 : best;
}

/* Undo a refresh-rate switch made by psx_window_fullscreen_set. Idempotent;
 * Windows also reverts it by itself when the process exits. */
static inline void psx_window_fullscreen_release(PsxWindowFullscreen* state)
{
    if (!state) return;
    state->applied_refresh_hz = 0.0;
    if (!state->refresh_switched) return;
    state->refresh_switched = false;
#if defined(_WIN32) && defined(PSX_SDL3)
    if (ChangeDisplaySettingsExW(state->refresh_device, nullptr, nullptr, 0, nullptr)
            == DISP_CHANGE_SUCCESSFUL)
        std::fprintf(stdout, "psxrecomp: fullscreen refresh: restored on %ls\n",
                     state->refresh_device);
#endif
}

#if defined(_WIN32) && defined(PSX_SDL3)
/* Switch the monitor under `desktop` to the rate closest to the game's, at
 * the same resolution, depth and orientation. Any failure just keeps the
 * current rate. */
static inline void psx_fullscreen_refresh_match(PsxWindowFullscreen* state,
                                                const SDL_Rect& desktop)
{
    RECT rc{desktop.x, desktop.y, desktop.x + desktop.w, desktop.y + desktop.h};
    HMONITOR monitor = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, (MONITORINFO*)&info)) return;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &current)) return;

    enum { kMaxModes = 128 };
    DEVMODEW modes[kMaxModes];
    int rates[kMaxModes];
    int count = 0;
    DEVMODEW dm{};
    for (DWORD i = 0; count < kMaxModes; ++i) {
        dm = DEVMODEW{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(info.szDevice, i, &dm)) break;
        if (dm.dmPelsWidth != current.dmPelsWidth ||
            dm.dmPelsHeight != current.dmPelsHeight ||
            dm.dmBitsPerPel != current.dmBitsPerPel ||
            dm.dmDisplayOrientation != current.dmDisplayOrientation ||
            dm.dmDisplayFlags != current.dmDisplayFlags) continue;
        bool seen = false;
        for (int k = 0; k < count; ++k) seen = seen || rates[k] == (int)dm.dmDisplayFrequency;
        if (seen) continue;
        modes[count] = dm;
        rates[count++] = (int)dm.dmDisplayFrequency;
    }
    /* Fastest real rate among the other active monitors (see pick_refresh);
     * not looked at when the rate was asked for exactly. */
    double other_max_hz = 0.0;
    for (DWORD i = 0; !state->match_refresh_exact; ++i) {
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)) continue;
        if (std::wcscmp(dd.DeviceName, info.szDevice) == 0) continue;
        DEVMODEW other{};
        other.dmSize = sizeof(other);
        if (!EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &other)) continue;
        if ((int)other.dmDisplayFrequency <= 1) continue;
        const double hz = psx_fullscreen_rate_hz((int)other.dmDisplayFrequency);
        if (hz > other_max_hz) other_max_hz = hz;
    }
    const int pick = psx_fullscreen_pick_refresh(rates, count,
        (int)current.dmDisplayFrequency, state->match_refresh_hz, other_max_hz);
    if (!pick) return;
    for (int k = 0; k < count; ++k) {
        if (rates[k] != pick) continue;
        /* Keep the monitor where it is in the desktop layout. */
        DEVMODEW request = modes[k];
        request.dmPosition = current.dmPosition;
        request.dmFields |= DM_POSITION;
        if (ChangeDisplaySettingsExW(info.szDevice, &request, nullptr, CDS_FULLSCREEN,
                                     nullptr) != DISP_CHANGE_SUCCESSFUL) return;
        std::wcsncpy(state->refresh_device, info.szDevice, 31);
        state->refresh_device[31] = 0;
        state->refresh_switched = true;
        std::fprintf(stdout,
            "psxrecomp: fullscreen refresh: %d Hz -> %d Hz (%.2f) on %ls\n",
            (int)current.dmDisplayFrequency, pick, psx_fullscreen_rate_hz(pick),
            state->refresh_device);
        return;
    }
}
#endif

/* Already in borderless and the requested rate changed (Smooth motion or
 * frame interpolation toggled live): give the desktop rate back and match
 * again. No-op in any other mode or when the target is unchanged. */
static inline void psx_window_fullscreen_refresh_update(SDL_Window* window,
                                                        PsxWindowFullscreen* state)
{
#if defined(_WIN32) && defined(PSX_SDL3)
    if (!window || !state || state->mode != 1) return;
    if (state->applied_refresh_hz == state->match_refresh_hz) return;
    SDL_Rect desktop{};
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (!display || !SDL_GetDisplayBounds(display, &desktop)) return;
    const double target = state->match_refresh_hz;
    psx_window_fullscreen_release(state);
    state->applied_refresh_hz = target;
    if (target > 0.0) psx_fullscreen_refresh_match(state, desktop);
#else
    (void)window; (void)state;
#endif
}

static inline int psx_window_fullscreen_set(SDL_Window* window,
                                           PsxWindowFullscreen* state, int mode)
{
    if (!window || !state || mode < 0 || mode > 2) return -1;
    if (state->mode == mode) return 0;
    /* Leaving borderless: give the monitor its desktop rate back first. */
    if (state->mode == 1) {
        const bool restored = state->refresh_switched;
        psx_window_fullscreen_release(state);
        /* Let SDL see the restored mode before it is queried below. */
        if (restored) SDL_PumpEvents();
    }
    if (state->mode == 0) {
        const auto flags = SDL_GetWindowFlags(window);
        state->maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
        state->bordered = (flags & SDL_WINDOW_BORDERLESS) == 0;
        state->resizable = (flags & SDL_WINDOW_RESIZABLE) != 0;
        if (state->maximized) {
            SDL_RestoreWindow(window);
#if defined(PSX_SDL3)
            SDL_SyncWindow(window);
#endif
        }
        SDL_GetWindowPosition(window, &state->x, &state->y);
        SDL_GetWindowSize(window, &state->width, &state->height);
#if defined(PSX_SDL3)
        state->cursor_visible = SDL_CursorVisible();
#else
        state->cursor_visible = SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE;
#endif
    }

    SDL_Rect desktop{};
#if defined(PSX_SDL3)
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (mode == 1 && (!display || !SDL_GetDisplayBounds(display, &desktop))) return -1;
    SDL_DisplayMode exclusive{};
    if (mode == 2) {
        const SDL_DisplayMode* current = SDL_GetDesktopDisplayMode(display);
        if (!current || !SDL_GetClosestFullscreenDisplayMode(display, current->w,
                current->h, current->refresh_rate, true, &exclusive)) return -1;
        /* Optional presentation-only mode for an integer cadence (e.g. PAL
         * 50 Hz on a 100 Hz panel). Never accept a driver's approximate mode,
         * change resolution, or feed this rate into guest video timing. SDL
         * restores the desktop mode when exclusive fullscreen is released. */
        if (const char *text = std::getenv("PSX_EXCLUSIVE_REFRESH_HZ")) {
            const double hz = std::atof(text);
            SDL_DisplayMode requested{};
            if (hz >= 30.0 && hz <= 1000.0 &&
                SDL_GetClosestFullscreenDisplayMode(display, current->w, current->h,
                    (float)hz, true, &requested) &&
                requested.w == current->w && requested.h == current->h &&
                std::fabs((double)requested.refresh_rate - hz) <= hz * 0.002)
                exclusive = requested;
        } else if (state->match_refresh_hz >= 30.0 && state->match_refresh_hz <= 1000.0) {
            /* No override: ask for the game's own rate, same acceptance rules. */
            const double hz = state->match_refresh_hz;
            SDL_DisplayMode requested{};
            if (SDL_GetClosestFullscreenDisplayMode(display, current->w, current->h,
                    (float)hz, true, &requested) &&
                requested.w == current->w && requested.h == current->h &&
                std::fabs((double)requested.refresh_rate - hz) <= hz * 0.002)
                exclusive = requested;
        }
    }
    if (!SDL_SetWindowFullscreen(window, false)) return -1;
    if (!SDL_SetWindowFullscreenMode(window, mode == 2 ? &exclusive : nullptr)) return -1;
#else
    const int display = SDL_GetWindowDisplayIndex(window);
    if (mode == 1 && (display < 0 || SDL_GetDisplayBounds(display, &desktop) != 0)) return -1;
    if (SDL_SetWindowFullscreen(window, 0) != 0) return -1;
#endif
    /* Maximized windows can ignore manual geometry; restore before resizing. */
    SDL_RestoreWindow(window);
#if defined(PSX_SDL3)
    SDL_SyncWindow(window);
#endif
    if (mode == 1) {
#if defined(_WIN32) && defined(PSX_SDL3)
        state->applied_refresh_hz = state->match_refresh_hz;
        if (state->match_refresh_hz > 0.0) psx_fullscreen_refresh_match(state, desktop);
        SDL_SetWindowBordered(window, SDL_FALSE);
        SDL_SetWindowResizable(window, SDL_FALSE);
        SDL_SetWindowPosition(window, desktop.x, desktop.y);
        /* One row taller than the display: a window exactly covering it is
         * promoted by Windows to a direct/independent flip, and OpenGL swaps
         * from the render thread then stop reaching the screen (NVIDIA: the
         * image freezes while the game runs; any overlay -- taskbar, another
         * window -- forces composition and the frames reappear). The extra
         * row is off-screen; the window stays composed. */
        SDL_SetWindowSize(window, desktop.w, desktop.h + 1);
        SDL_SyncWindow(window);
#elif defined(PSX_SDL3)
        if (!SDL_SetWindowFullscreen(window, true)) return -1;
#else
        if (SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) return -1;
#endif
    } else {
        SDL_SetWindowBordered(window, state->bordered ? SDL_TRUE : SDL_FALSE);
        SDL_SetWindowResizable(window, state->resizable ? SDL_TRUE : SDL_FALSE);
        SDL_SetWindowSize(window, state->width, state->height);
        SDL_SetWindowPosition(window, state->x, state->y);
        if (mode == 2) {
#if defined(PSX_SDL3)
            if (!SDL_SetWindowFullscreen(window, true)) return -1;
#else
            if (SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN) != 0) return -1;
#endif
        } else if (state->maximized) {
            SDL_MaximizeWindow(window);
        }
    }
    state->mode = mode;
#if defined(PSX_SDL3)
    if (mode || !state->cursor_visible) SDL_HideCursor();
    else SDL_ShowCursor();
#else
    SDL_ShowCursor(mode || !state->cursor_visible ? SDL_DISABLE : SDL_ENABLE);
#endif
    return 0;
}
