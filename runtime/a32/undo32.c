// Frames between two steps of the game that leave no trace in it. Memory, the registers of the threads and the state of
// the kernel are put back before the next step, so the steps compute what they would without such frames. That is how
// two machines in lockstep can show different numbers of frames.
//
// Memory is kept by pages, each before the first store to it: A32_KEEP in cpu32.h for the game's own code, undo32_at for
// the host's. What the host's objects of the graphics library remember is not undone: the game sees only their numbers.
#include <string.h>

#include "platform/platform.h"
#include "runtime32.h"
#include "undo32.h"

#define PAGES (1u << 20)
#define MOST 65536                                  // pages in a frame's copies, 256 MiB; 3,000 to 4,500 are usual
#define KEPT ((uint8_t *)(uintptr_t)KEPT_ADDR)
static uint8_t have[PAGES], there[PAGES];           // the page is in the copies; it can be read, which takes long to ask
static uint32_t page[MOST];
static uint8_t (*copy)[4096];
static int pages, now;
static PlatMutex lock = PLAT_MUTEX_INIT;

void undo32_start(void) {
    if (!plat_mem_reserve(KEPT_ADDR, PAGES, 0) || !plat_mem_commit(KEPT_ADDR, PAGES)) rt32_fatal("the addresses of the table of pages are taken");
    memset(KEPT, 1, PAGES);
}
int undo32_now(void) { return now; }

static void keep(uint32_t p) {
    if (p >= PAGES || have[p]) return;
    if (!there[p] && !(there[p] = (uint8_t)plat_mem_readable((uint64_t)p << 12, 1))) return;
    if (pages == MOST) rt32_fatal("a frame to be undone wrote more than %d pages", MOST);
    memcpy(copy[pages], (void *)((uintptr_t)p << 12), 4096);
    page[pages++] = p;
    have[p] = 1;
}
void rt32_keep(uint32_t a) {
    uint32_t p = a >> 12;
    plat_mutex_lock(&lock);
    if (now) keep(p), keep(p + 1);                  // a store at the end of a page may reach into the next
    KEPT[p] = 1;
    plat_mutex_unlock(&lock);
}
void *undo32_at(uint32_t a, uint32_t n) {
    if (now) for (uint32_t p = a >> 12; p <= (a + n - 1) >> 12; p++) A32_KEEP(p << 12);
    return (void *)(uintptr_t)a;
}
void undo32_gone(uint32_t a, uint32_t n) { memset(there + (a >> 12), 0, n >> 12); }

int undo32_begin(void) {
    if (!copy && !(copy = plat_mem_alloc((size_t)MOST * 4096))) rt32_fatal("no memory for frames between the steps");
    if (movie32_open() || !kern32_mark()) return 0;
    fs32_undo(0);
    pages = 0;
    memset(KEPT, 0, PAGES);
    now = 1;
    return 1;
}
void undo32_end(void) {
    now = 0;
    memset(KEPT, 1, PAGES);
    // Should a thread be elsewhere, the frame stays and the game goes on from it. Online the two then differ, which the
    // checksum finds (net32.c).
    int ok = kern32_undo();
    if (ok) fs32_undo(1), movie32_undo();
    static int told;
    if (!ok && !told++) rt32_log("a frame between two steps could not be undone");
    for (int i = 0; i < pages; i++) {
        if (ok) memcpy((void *)((uintptr_t)page[i] << 12), copy[i], 4096);
        have[page[i]] = 0;
    }
}
