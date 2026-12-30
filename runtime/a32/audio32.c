// What the 64-bit runtime's audren:u server (runtime/ipc.c, audren.c) and its mixer (audio_mixer.c) need of a host with
// 32-bit guests. The game's SDK talks to them as TotK's does.
#include <string.h>

#include "audren.h"
#include "gfx32.h"
#include "host.h"
#include "nfp.h"
#include "platform/platform.h"

void nfp_user_manager_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) { (void)rs; ipc_unimplemented(s, rq); }

// ---- the kernel, as ipc.c and audren.c know it
int ipc_svc(Cpu *c, uint32_t n);
void ipc32_svc(uint32_t r[4], uint32_t n, uint32_t message_buffer) {
    Cpu h;
    for (int i = 0; i < 4; i++) h.x[i] = r[i];
    h.x[29] = h.x[30] = 0;
    h.tpidrro = message_buffer;
    ipc_svc(&h, n);
    r[0] = (uint32_t)h.x[0];
    r[1] = (uint32_t)h.x[1];
}
uint32_t kern_handle_new(int kind, void *o) { return kern32_object_new(kind, o); }
void *kern_handle_get(uint32_t h, int kind) { return kern32_object_get(h, kind); }
void kern_handle_close(uint32_t h) { kern32_close(h); }
uint32_t kern_event_new(void) { uint32_t w, r; kern32_event_new(&w, &r); return w; }
uint32_t kern_event_readable(uint32_t w) { return kern32_event_readable(w); }
void kern_event_signal(uint32_t w) { kern32_event_signal(w); }
int mem_guest_readable(uint64_t a, uint64_t n) { return plat_mem_readable(a, n); }
const char *ldr_describe(uint64_t a, char *b, int n) { return rt32_describe((uint32_t)a, b, (size_t)n); }

// ipc.c carries its own test, which drives a 64-bit guest and is never started here.
#define UNUSED(result, name, args) result name args { rt_fatal(#name ": only the 64-bit runtime has it"); }
UNUSED(void, hostfn_count, (int on))
UNUSED(void, ldr_load, (const char *dir))
UNUSED(const RtLoaded *, ldr_module, (int i))
UNUSED(uint64_t, ldr_plt_stub, (const char *module, const char *name))
UNUSED(uint32_t, kern_main_thread, (Cpu **c))
UNUSED(void, kern_run_on_guest_main, (void (*fn)(Cpu *c)))
UNUSED(void *, mem_kernel_alloc, (uint64_t size, uint64_t align))
UNUSED(void, mem_kernel_free, (void *p, uint64_t size))
UNUSED(RtStats, rt_stats, (void))
UNUSED(void, rt_svc, (Cpu *c, uint32_t n, uint64_t pc))
