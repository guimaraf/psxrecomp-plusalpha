/*
 * frame_pacing.h — race-free wall-clock frame pacing.
 *
 * Replaces the open-coded pacing loops in main.cpp (sdl_vblank_present)
 * and beetle_main.cpp. The open-coded version read the performance
 * counter twice per iteration (once in the while-condition, once to
 * compute the remaining time); if the deadline was crossed between the
 * two reads — a preemption-sized window — the unsigned subtraction
 * underflowed and SDL_Delay received a ~24.7-day argument (2^64 ticks
 * * 1000 / 10 MHz, truncated to Uint32). That was the Bug B hard
 * freeze: the app parks in one SDL_Delay with every counter frozen,
 * wedged between `i_stat |= VBLANK` and exception delivery.
 *
 * Rules the implementation must keep:
 *   - exactly ONE counter read per decision; compare before subtract
 *   - the computed sleep is clamped to one frame period
 *   - a deadline already in the past never sleeps
 */
#ifndef FRAME_PACING_H
#define FRAME_PACING_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FramePacer {
    uint64_t next_deadline;   /* perf-counter ticks; 0 = not started */
} FramePacer;

/* Pure decision function (unit-testable, no SDL).
 * Given a single counter sample `now`, the current deadline, the counter
 * frequency and the frame period (both in ticks), returns the number of
 * milliseconds to sleep right now, or 0 if the caller should stop
 * sleeping (deadline reached / close enough to spin).
 * Never returns a value larger than one period's worth of ms + 1. */
uint32_t frame_pacing_sleep_ms(uint64_t now, uint64_t deadline,
                               uint64_t freq, uint64_t period);

/* Block until the pacer's next deadline (sleep + final sub-ms spin),
 * then advance the deadline by one period. If the pacer has not started,
 * or the caller fell beyond the implementation's bounded transient-catch-up
 * window, re-anchor to now + period without sleeping. period_ms is the frame
 * period in milliseconds (e.g. 1000.0 / 59.94). */
void frame_pacer_wait(FramePacer *p, double period_ms);

/* Move the next deadline by ns (phase alignment to the display's vblank,
 * main.cpp vblank lock). Does nothing for a pacer that has not started
 * (next_deadline == 0) or for ns == 0. */
void frame_pacer_nudge(FramePacer *p, int64_t ns);

/* frame_pacer_nudge with the counter frequency (ticks per second) given
 * explicitly: the SDL-free core of the nudge, unit-testable. */
void frame_pacer_nudge_freq(FramePacer *p, int64_t ns, uint64_t freq);

/* 1 when the compositor's refresh period agrees with the refresh rate of the
 * window's own monitor (0.5 %). The compositor's clock is global: with
 * monitors of different rates it can wander or follow another monitor, and
 * then there is no grid to lock to. Pure, no SDL. */
static inline int psx_vblank_lock_refresh_ok(uint64_t compositor_period_ns, double host_refresh_hz) {
    if (compositor_period_ns == 0 || !(host_refresh_hz > 0.0)) return 0;
    const double period_ms = (double)compositor_period_ns / 1e6;
    const double want_ms = 1000.0 / host_refresh_hz;
    const double diff = period_ms - want_ms;
    return (diff < 0.0 ? -diff : diff) <= want_ms * 0.005;
}

/* Vblank lock decision (pure, no SDL; main.cpp vblank_lock_step).
 * Returns k (>= 1) when the display's refresh period is a whole submultiple
 * of the guest frame period within 1 % (the guest then runs at k refresh
 * periods per frame), otherwise 0. *adjust_ns (may be NULL) receives the
 * deadline adjustment: -error/8 limited to +-250000 ns, where
 * error = phase_ns - refresh_period_ns * target_fraction folded to
 * +-refresh_period_ns/2. With refresh_period_ns == 0 or guest_period_ms <= 0
 * the result is 0 and *adjust_ns is 0. */
static inline int psx_vblank_lock_plan(double guest_period_ms, uint64_t refresh_period_ns,
                                       uint64_t phase_ns, double target_fraction,
                                       int64_t *adjust_ns) {
    if (adjust_ns) *adjust_ns = 0;
    if (refresh_period_ns == 0 || !(guest_period_ms > 0.0)) return 0;
    const double per_ms = (double)refresh_period_ns / 1e6;
    const int k = (int)(guest_period_ms / per_ms + 0.5);
    const double diff = (double)k * per_ms - guest_period_ms;
    if (k < 1 || (diff < 0.0 ? -diff : diff) > guest_period_ms * 0.01) return 0;
    if (adjust_ns) {
        const int64_t period = (int64_t)refresh_period_ns;
        int64_t err = (int64_t)phase_ns - (int64_t)((double)refresh_period_ns * target_fraction);
        if (err > period / 2) err -= period;
        else if (err < -period / 2) err += period;
        int64_t adj = -err / 8;
        if (adj > 250000) adj = 250000;
        if (adj < -250000) adj = -250000;
        *adjust_ns = adj;
    }
    return k;
}

/* 1 while the display driver's swap block — not the pacer above — is what holds
 * the guest to its vblank cadence (present_vsync_owns_cadence() in main.cpp).
 * The two are XOR: when this returns 1 the frontend does not call
 * frame_pacer_wait(), so the ONLY thing throttling the guest is the swap.
 *
 * A renderer that elides a redundant swap (unchanged front buffer) must
 * therefore not do so while this is 1: the elided frame blocks on nothing, and
 * a game that presents every other vblank runs at 2x. */
int psx_present_vsync_owns_cadence(void);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_PACING_H */
