/*
 * test_frame_pacing.c — validate the race-free pacing decision function.
 *
 * Bug B regression test. The old open-coded pacing loop in
 * sdl_vblank_present read the performance counter twice: once in the
 * while-condition, once to compute remaining time. If the deadline was
 * crossed between the two reads, the unsigned subtraction underflowed
 * and SDL_Delay received (2^64 - delta_ticks)*1000/freq truncated to
 * Uint32 — ~24.7 days at the standard 10 MHz QPC. The replacement,
 * frame_pacing_sleep_ms(), takes a SINGLE counter sample and compares
 * before subtracting, so the underflow is impossible by construction.
 * This test pins that property, including the exact post-deadline
 * sample that froze the app.
 *
 * Build: gcc -I../include -o test_frame_pacing test_frame_pacing.c
 * (includes ../src/frame_pacing.c directly with FRAME_PACING_PURE_ONLY,
 *  which compiles only the SDL-free decision function.)
 */
#include <stdio.h>
#include <stdint.h>

/* Pull in just the pure function — frame_pacing.c guards its SDL parts. */
#define FRAME_PACING_PURE_ONLY 1
#include "../src/frame_pacing.c"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
    else         { printf("ok:   %s\n", msg); } \
} while (0)

int main(void) {
    const uint64_t FREQ   = 10000000ull;            /* standard Win10 QPC: 10 MHz */
    const uint64_t PERIOD = (uint64_t)((double)FREQ * (1000.0 / 59.94) / 1000.0);

    /* 1. The Bug B scenario: counter sampled just AFTER the deadline
     *    (old code underflowed here -> ~24.7-day sleep). Must be 0. */
    uint64_t deadline = 1000000000ull;
    CHECK(frame_pacing_sleep_ms(deadline + 1, deadline, FREQ, PERIOD) == 0,
          "now just past deadline sleeps 0 (Bug B underflow case)");
    CHECK(frame_pacing_sleep_ms(deadline + 123456789ull, deadline, FREQ, PERIOD) == 0,
          "now far past deadline sleeps 0");
    CHECK(frame_pacing_sleep_ms(deadline, deadline, FREQ, PERIOD) == 0,
          "now exactly at deadline sleeps 0");

    /* 2. Normal case: ~10ms remaining -> sleep 9ms (1ms undershoot for spin). */
    CHECK(frame_pacing_sleep_ms(deadline - FREQ / 100, deadline, FREQ, PERIOD) == 9,
          "10ms remaining sleeps 9ms");

    /* 3. Sub-2ms remaining -> 0 (caller spins). */
    CHECK(frame_pacing_sleep_ms(deadline - FREQ / 1000, deadline, FREQ, PERIOD) == 0,
          "1ms remaining spins (0)");

    /* 4. Deadline absurdly far ahead (corrupt/poisoned state) -> clamped to
     *    one period, never a multi-day sleep. */
    uint32_t ms = frame_pacing_sleep_ms(0, UINT64_MAX, FREQ, PERIOD);
    CHECK(ms <= (PERIOD * 1000 / FREQ),
          "runaway deadline clamped to <= one period");

    /* 5. freq == 0 (degenerate platform answer) -> 0, no divide-by-zero. */
    CHECK(frame_pacing_sleep_ms(deadline - FREQ / 100, deadline, 0, PERIOD) == 0,
          "freq 0 returns 0");

    /* 6. Sweep the deadline-crossing window tick by tick: result must be
     *    monotonically sane and never exceed one period's ms. This is the
     *    exact window the old TOCTOU race made lethal. */
    int sweep_ok = 1;
    for (int64_t d = -20; d <= 20; d++) {
        uint64_t now = deadline + (uint64_t)d;   /* wraps safely for d<0 */
        uint32_t v = frame_pacing_sleep_ms(now, deadline, FREQ, PERIOD);
        if (v > (PERIOD * 1000 / FREQ) + 1) { sweep_ok = 0; break; }
    }
    CHECK(sweep_ok, "tick-by-tick sweep across deadline never exceeds one period");

    /* 7. Vblank lock plan: refresh period vs guest period (1 % tolerance). */
    {
        const double g = 1000.0 / 59.94;
        int64_t adj = 12345;
        CHECK(psx_vblank_lock_plan(g, 16666900ull, 0, 0.4, &adj) == 1, "vblank plan: 60 Hz -> k=1");
        CHECK(psx_vblank_lock_plan(g, 16683800ull, 0, 0.4, &adj) == 1, "vblank plan: 59.94 Hz panel -> k=1");
        CHECK(psx_vblank_lock_plan(g, 8333400ull, 0, 0.4, &adj) == 2, "vblank plan: 120 Hz -> k=2");
        CHECK(psx_vblank_lock_plan(g, 6945200ull, 0, 0.4, &adj) == 0, "vblank plan: 144 Hz -> 0");
        CHECK(psx_vblank_lock_plan(20.0, 20000000ull, 0, 0.4, &adj) == 1, "vblank plan: 20 ms guest/20 ms refresh -> 1");
        adj = 777;
        CHECK(psx_vblank_lock_plan(g, 0, 0, 0.4, &adj) == 0 && adj == 0, "vblank plan: refresh 0 -> 0, adjust 0");
        adj = 777;
        CHECK(psx_vblank_lock_plan(0.0, 16666900ull, 0, 0.4, &adj) == 0 && adj == 0, "vblank plan: guest 0 -> 0, adjust 0");
        CHECK(psx_vblank_lock_plan(g, 16666900ull, 0, 0.4, NULL) == 1, "vblank plan: adjust_ns may be NULL");
    }

    /* 8. Vblank lock phase adjustment: -error/8, +-250000 ns, error folded to +-period/2. */
    {
        const double g = 1000.0 / 59.94;
        const uint64_t P = 16666900ull;
        const uint64_t tgt = (uint64_t)((double)P * 0.4);
        int64_t adj = 1;
        psx_vblank_lock_plan(g, P, tgt, 0.4, &adj);
        CHECK(adj == 0, "phase at target -> adjust 0");
        psx_vblank_lock_plan(g, P, tgt + 1000000ull, 0.4, &adj);
        CHECK(adj == -125000, "phase target+1 ms -> -125000 ns");
        psx_vblank_lock_plan(g, P, tgt + 6000000ull, 0.4, &adj);
        CHECK(adj == -250000, "phase target+6 ms -> clamped -250000 ns");
        psx_vblank_lock_plan(g, P, tgt - 1000000ull, 0.4, &adj);
        CHECK(adj == 125000, "phase target-1 ms -> +125000 ns");
        psx_vblank_lock_plan(g, P, 16000000ull, 0.10, &adj);
        CHECK(adj > 0, "raw error past half a period is folded -> positive adjust");
        psx_vblank_lock_plan(g, P, 1000000ull, 0.90, &adj);
        CHECK(adj < 0, "raw error below -half a period is folded -> negative adjust");
    }

    /* 8b. The compositor's period must agree (0.5 %) with the window monitor's rate. */
    CHECK(psx_vblank_lock_refresh_ok(16666700ull, 59.94) == 1, "refresh_ok: 16.6667 ms vs 59.94 Hz");
    CHECK(psx_vblank_lock_refresh_ok(16666700ull, 60.0) == 1, "refresh_ok: 16.6667 ms vs 60 Hz");
    CHECK(psx_vblank_lock_refresh_ok(16683800ull, 59.94) == 1, "refresh_ok: 16.6838 ms vs 59.94 Hz");
    CHECK(psx_vblank_lock_refresh_ok(6945500ull, 144.0) == 1, "refresh_ok: 6.9455 ms vs 144 Hz");
    CHECK(psx_vblank_lock_refresh_ok(8270000ull, 144.0) == 0, "refresh_ok: wandering 8.27 ms vs 144 Hz -> 0");
    CHECK(psx_vblank_lock_refresh_ok(8333400ull, 144.0) == 0, "refresh_ok: 120 Hz period vs 144 Hz -> 0");
    CHECK(psx_vblank_lock_refresh_ok(16666700ull, 144.0) == 0, "refresh_ok: 60 Hz period vs 144 Hz -> 0");
    CHECK(psx_vblank_lock_refresh_ok(6945500ull, 60.0) == 0, "refresh_ok: 144 Hz period vs 60 Hz -> 0");
    CHECK(psx_vblank_lock_refresh_ok(16666700ull, 0.0) == 0, "refresh_ok: host rate 0 -> 0");
    CHECK(psx_vblank_lock_refresh_ok(0, 60.0) == 0, "refresh_ok: period 0 -> 0");

    /* 9. Pacer nudge (SDL-free core: frame_pacer_nudge_freq). */
    {
        FramePacer idle = { 0 };
        frame_pacer_nudge_freq(&idle, 250000, FREQ);
        CHECK(idle.next_deadline == 0, "nudge leaves an unstarted pacer at 0");
        FramePacer run = { 5000000000ull };
        frame_pacer_nudge_freq(&run, 0, FREQ);
        CHECK(run.next_deadline == 5000000000ull, "nudge by 0 ns does nothing");
        frame_pacer_nudge_freq(&run, 250000, FREQ);   /* 0.25 ms at 10 MHz = 2500 ticks */
        CHECK(run.next_deadline == 5000002500ull, "nudge +250000 ns moves +2500 ticks");
        frame_pacer_nudge_freq(&run, -125000, FREQ);  /* -1250 ticks */
        CHECK(run.next_deadline == 5000001250ull, "nudge -125000 ns moves -1250 ticks");
    }

    printf(failures ? "FAILED (%d)\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
