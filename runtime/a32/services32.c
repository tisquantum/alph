// Host versions of the small system services: diagnostics, applet, account, clock, network state and play reports.
//
// Only the functions in the table are replaced. The SDK's other code still runs lifted, and when it needs a service that
// is not here it stops at ConnectToNamedPort (kernel32.c), which names what is missing.
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "services32.h"
#include "undo32.h"

void host32_return_0(Cpu32 *c) { c->r[0] = 0; }
void host32_return_1(Cpu32 *c) { c->r[0] = 1; }

// ---- nn::diag
static void abort_impl(Cpu32 *c) {     // (condition, function, file, line, ...)
    rt32_fatal("guest abort: %s, in %s (%s:%d)", guest_str(c->r[0]), guest_str(c->r[1]), guest_str(c->r[2]), (int)c->r[3]);
}

static void abort_result(Cpu32 *c) {   // the same with const Result *, format, ...
    uint32_t result = arg_stack(c, 0), r = result ? ld_u32(result) : 0;
    rt32_fatal("guest abort: %s, in %s (%s:%d), result %#x (module %u, description %u): %s", guest_str(c->r[0]),
               guest_str(c->r[1]), guest_str(c->r[2]), (int)c->r[3], r, r & 0x1FF, r >> 9 & 0x1FFF,
               guest_str(arg_stack(c, 1)));
}

// ---- nn::oe
static void desired_language(Cpu32 *c) {                   // LanguageCode, eight characters, through R0
    static const char code[8] = "en-US";
    memcpy(undo32_at(c->r[0], 8), code, 8);
}

// ---- nn::settings
static void language_is(Cpu32 *c) {                        // (const LanguageCode &, const Language &) -> bool
    static const char *const codes[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                        "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant"};
    uint32_t language = ld_u32(c->r[1]);
    if (language >= sizeof codes / sizeof *codes) rt32_fatal("nn::settings: language %u", language);
    c->r[0] = !strncmp(guest_str(c->r[0]), codes[language], 8);
}

// ---- nn::account: one user, always open
static void open_user(Cpu32 *c) {                          // (UserHandle *out) -> bool
    memset(undo32_at(c->r[0], 24), 0, 24);
    st_u32(c->r[0], 1);
    c->r[0] = 1;
}

static void user_id(Cpu32 *c) {                            // (Uid *out, const UserHandle &)
    st_u64(c->r[0], 0x1000000000000001ull);                // any value but zero, which means nobody
    st_u64(c->r[0] + 8, 1);
    c->r[0] = 0;
}

static void no_network(Cpu32 *c) { c->r[0] = RESULT(110, 1111); }   // any failure: the game then stays offline

// ---- nn::time
static void current_time(Cpu32 *c) {                       // (PosixTime *out)
    st_u64(c->r[0], sync32_on() ? sync32_time() : (uint64_t)time(NULL));
    c->r[0] = 0;
}

static void put_calendar(uint32_t out, const struct tm *t) {   // CalendarTime: int16 year, five int8, 8 bytes
    st_u16(out, (uint16_t)(t->tm_year + 1900));
    st_u8(out + 2, (uint8_t)(t->tm_mon + 1));
    st_u8(out + 3, (uint8_t)t->tm_mday);
    st_u8(out + 4, (uint8_t)t->tm_hour);
    st_u8(out + 5, (uint8_t)t->tm_min);
    st_u8(out + 6, (uint8_t)t->tm_sec);
    st_u8(out + 7, 0);
}

static void to_calendar(Cpu32 *c) {                        // (CalendarTime *, CalendarAdditionalInfo *, const PosixTime &)
    struct tm t;
    uint32_t info = c->r[1];
    int64_t when = (int64_t)ld_u64(c->r[2]);                // sync32_time is the host player's local time already
    if (!(sync32_on() ? plat_gmtime(when, &t) : plat_localtime(when, &t))) rt32_fatal("nn::time: %lld is no date", (long long)ld_u64(c->r[2]));
    if (c->r[0]) put_calendar(c->r[0], &t);
    if (info) {                                            // int32 day of week, day of year, then the time zone
        memset(undo32_at(info, 24), 0, 24);
        st_u32(info, (uint32_t)t.tm_wday);
        st_u32(info + 4, (uint32_t)t.tm_yday);
        memcpy((void *)(uintptr_t)(info + 8), "LOCAL", 5);
        st_u8(info + 16, t.tm_isdst > 0);
        st_u32(info + 20, sync32_on() ? 0 : (uint32_t)(-plat_tz_west() + (t.tm_isdst > 0 ? 3600 : 0)));
    }
    c->r[0] = 0;
}

static void to_calendar_utc(Cpu32 *c) {                    // CalendarTime, through R0, of const PosixTime &
    struct tm t;
    if (!plat_gmtime((int64_t)ld_u64(c->r[1]), &t)) rt32_fatal("nn::time: %lld is no date", (long long)ld_u64(c->r[1]));
    put_calendar(c->r[0], &t);
}

// ---- nn::album: photos taken with the KopPad go to the folder "photos" next to the program
void rt_write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);      // write_png.c

static void save_photo(Cpu32 *c) {                         // (const void *rgba, size_t, ImageSize, AlbumReportOption)
    static const uint16_t sizes[2][2] = {{1280, 720}, {1920, 1080}};
    uint32_t data = c->r[0], size = c->r[1], kind = c->r[2];
    uint32_t w = kind < 2 ? sizes[kind][0] : 0, h = kind < 2 ? sizes[kind][1] : 0;
    c->r[0] = 0;
    if (!w || size < w * h * 4) { rt32_log("album: a photo of kind %u, %u bytes: not saved", kind, size); return; }
    if (undo32_now()) return;
    char path[PLAT_PATH_MAX];
    if (!plat_exe_path(path, sizeof path)) return;
    char *end = path + strlen(path);
    while (end > path && end[-1] != '/' && end[-1] != '\\') end--;
    size_t left = sizeof path - (size_t)(end - path);
    if (left < 64) return;
    strcpy(end, "photos");
    plat_file_mkdir_p(path);
    struct tm t;
    if (!plat_localtime((int64_t)time(NULL), &t)) return;
    static unsigned count;                                 // tells two photos of one second apart
    snprintf(end, left, "photos/%04d-%02d-%02d %02d.%02d.%02d-%u.png", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
             t.tm_hour, t.tm_min, t.tm_sec, ++count);
    kern32_away();
    uint32_t *copy = malloc((size_t)w * h * 4);            // opaque, whatever alpha the picture came with
    int ok = copy && plat_file_write(path, "", 0);         // rt_write_png stops the program when it cannot write
    if (ok) {
        const uint32_t *from = (const uint32_t *)(uintptr_t)data;
        for (uint32_t i = 0; i < w * h; i++) copy[i] = from[i] | 0xFF000000u;
        rt_write_png(path, (const uint8_t *)copy, w, h);
    }
    free(copy);
    kern32_back();
    rt32_log("album: %s%s", path, ok ? "" : ": cannot write it");
}

// ---- nn::err: the console's error dialog. The game goes on when it closes.
static void show_error(Cpu32 *c) {
    uint32_t r = c->r[0];
    rt32_log("the game reports the error %#x (module %u, description %u)", r, r & 0x1FF, r >> 9 & 0x1FFF);
}

void services32_bind(void) {
    static const struct { const char *symbol; Fn32 fn; } table[] = {
        {"_ZN2nn2lm10InitializeEv", host32_return_0},
        {"_ZN2nn4diag34InitializeApplicationAbortObserverEv", host32_return_0},
        {"_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i", abort_impl},
        {"_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iS3_z", abort_impl},
        {"_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultES3_z", abort_result},
        {"_ZN2nn2oe10InitializeEv", host32_return_0},
        {"_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE", host32_return_0},
        {"_ZN2nn2oe16GetOperationModeEv", host32_return_1},     // docked
        {"_ZN2nn2oe18GetDesiredLanguageEv", desired_language},
        {"_ZN2nn2oe25TryPopNotificationMessageEPj", host32_return_0},
        {"_ZN2nn2oe37IsUserInactivityDetectionTimeExtendedEv", host32_return_0},
        {"_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb", host32_return_0},
        {"_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb", host32_return_0},
        {"_ZN2nn3aoc10InitializeEv", host32_return_0},
        {"_ZN2nn3aoc8FinalizeEv", host32_return_0},
        {"_ZN2nn4pctl10InitializeEv", host32_return_0},
        {"_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE", language_is},
        {"_ZN2nn7account10InitializeEv", host32_return_0},
        {"_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE", open_user},
        {"_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE", user_id},
        {"_ZN2nn7account9CloseUserERKNS0_10UserHandleE", host32_return_0},
        {"_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", no_network},
        {"_ZN2nn5album10InitializeEv", host32_return_0},
        {"_ZN2nn5album8FinalizeEv", host32_return_0},
        {"_ZN2nn5album14SaveScreenshotEPKvjNS0_9ImageSizeENS0_17AlbumReportOptionE", save_photo},
        {"_ZN2nn3err9ShowErrorENS_6ResultE", show_error},
        {"_ZN2nn4nifm10InitializeEv", host32_return_0},
        {"_ZN2nn4nifm18IsNetworkAvailableEv", host32_return_0},
        {"_ZN2nn4nifm20SubmitNetworkRequestEv", host32_return_0},
        {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv", host32_return_0},
        {"_ZN2nn4time10InitializeEv", host32_return_0},
        {"_ZN2nn4time8FinalizeEv", host32_return_0},
        {"_ZN2nn4time13IsInitializedEv", host32_return_1},
        {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", current_time},
        {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE", to_calendar},
        {"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE", to_calendar_utc},
        {"_ZN2nn5prepo10PlayReportC1EPKc", host32_return_0},
        {"_ZN2nn5prepo10PlayReport9SetBufferEPvj", host32_return_0},
        {"_ZN2nn5prepo10PlayReport3AddEPKcS3_", host32_return_0},
        {"_ZN2nn5prepo10PlayReport3AddEPKcx", host32_return_0},
        {"_ZN2nn5prepo10PlayReport4SaveEv", host32_return_0},
        {"_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE", host32_return_0},
        {"_ZN2nn5prepo28RequestImmediateTransmissionEv", host32_return_0},
    };
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) rt32_override(table[i].symbol, table[i].fn);
}
