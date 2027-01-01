#ifndef PSX_HOST_SAMPLER_H
#define PSX_HOST_SAMPLER_H
/* Always-on host CPU sampler for the emulation thread (debug-tools builds).
 * See host_sampler.c; TCP host_profile; tools/host_profile.py. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_SAMPLER_CAP 65536u   /* ~65 s at 1 kHz */

typedef struct HostSample {
    uint64_t rva;      /* instruction pointer minus the executable's base */
    uint32_t frame;    /* guest frame (s_frame_count) */
    uint32_t in_pass;  /* 1 while a render pass ran */
    uint64_t caller;   /* Windows: when the instruction pointer is outside the
                        * executable (a system or driver DLL), the first
                        * return address on the stack that lies inside it,
                        * minus the base; 0 if none was found. Tells which
                        * game-side code a wait or system call came from. */
} HostSample;

/* Start sampling the calling thread (the emulation thread). Idempotent. */
void host_sampler_start(void);
/* Stop sampling for good. Windows: when it returns no suspension of the
 * emulation thread is in progress or will start. host_sampler_start registers
 * it with atexit, so exit() cannot terminate the sampler while it holds the
 * exiting thread suspended. */
void host_sampler_stop(void);
int host_sampler_supported(void);
/* Total samples recorded; the ring holds the newest HOST_SAMPLER_CAP. */
uint64_t host_sampler_seq(void);
uint64_t host_sampler_image_base(void);
/* Sample `seq`, if it is still in the ring. */
int host_sampler_get(uint64_t seq, HostSample *out);

#ifdef __cplusplus
}
#endif
#endif
