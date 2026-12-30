#ifndef PAPER_BOOT_TARGET_H
#define PAPER_BOOT_TARGET_H
#ifdef _WIN32
#ifdef P_NET
#include <winsock2.h>
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <errno.h>
#endif
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef P_SYNCHRONIZATION
#include "synchronization.h"
#endif

#ifdef P_ASYNC
#include "async.h"
#endif

typedef struct { const char *path; int line, column; } P_site;
#ifndef P_MEMORY_DOMAINS
typedef struct { const unsigned char *data; uint64_t length; bool owned; } P_string;
#define P_TEXT(text) ((P_string){(const unsigned char *)(text), sizeof(text) - 1, false})
#endif

static inline _Noreturn void P_panic(P_site at, const char *message) {
    fprintf(stderr, "%s:%d:%d: runtime error: %s\n", at.path, at.line, at.column, message);
    exit(1);
}

static inline void *P_allocate(size_t size, P_site at) {
    void *result = calloc(1, size ? size : 1);
    if (!result) P_panic(at, "allocation failed");
    return result;
}

static inline void *P_grow(void *items, uint64_t *capacity, size_t stride, P_site at) {
    if (*capacity > UINT64_MAX / 2) P_panic(at, "array capacity overflow");
    uint64_t count = *capacity ? *capacity * 2 : 4;
    if (!stride) stride = 1;
    if (count > SIZE_MAX / stride) P_panic(at, "array exceeds address space");
    void *larger = realloc(items, (size_t)count * stride);
    if (!larger) P_panic(at, "allocation failed");
    *capacity = count;
    return larger;
}

#ifndef P_MEMORY_DOMAINS
static inline void P_drop14(P_string text) {
    if (text.owned) free((void *)text.data);
}

static inline void P_cleanup14(P_string *slot) { P_drop14(*slot); }

static inline P_string P_copy14(P_string text, P_site at) {
    unsigned char *bytes = P_allocate((size_t)text.length, at);
    if (text.length) memcpy(bytes, text.data, (size_t)text.length);
    return (P_string){bytes, text.length, true};
}

static inline P_string P_take14(P_string *slot) {
    P_string value = *slot;
    *slot = (P_string){0};
    return value;
}

#endif

#define P_INT_OPS(T, tag, is_signed, min) \
    static inline T P_add_##tag(T a, T b, P_site site) { \
        T result; if (__builtin_add_overflow(a, b, &result)) P_panic(site, "integer overflow"); return result; } \
    static inline T P_sub_##tag(T a, T b, P_site site) { \
        T result; if (__builtin_sub_overflow(a, b, &result)) P_panic(site, "integer overflow"); return result; } \
    static inline T P_mul_##tag(T a, T b, P_site site) { \
        T result; if (__builtin_mul_overflow(a, b, &result)) P_panic(site, "integer overflow"); return result; } \
    static inline T P_div_##tag(T a, T b, P_site site) { \
        if (!b) P_panic(site, "integer division by zero"); \
        if (is_signed && a == (min) && b == (T)-1) P_panic(site, "integer overflow"); return a / b; } \
    static inline T P_rem_##tag(T a, T b, P_site site) { \
        if (!b) P_panic(site, "integer division by zero"); \
        if (is_signed && a == (min) && b == (T)-1) P_panic(site, "integer overflow"); return a % b; }

P_INT_OPS(int8_t, i8, true, INT8_MIN)
P_INT_OPS(int16_t, i16, true, INT16_MIN)
P_INT_OPS(int32_t, i32, true, INT32_MIN)
P_INT_OPS(int64_t, i64, true, INT64_MIN)
P_INT_OPS(uint8_t, u8, false, 0)
P_INT_OPS(uint16_t, u16, false, 0)
P_INT_OPS(uint32_t, u32, false, 0)
P_INT_OPS(uint64_t, u64, false, 0)
P_INT_OPS(int64_t, isize, true, INT64_MIN)
P_INT_OPS(uint64_t, usize, false, 0)

static inline uint64_t P_integer_cast(__int128 value, int bits, bool signed_target, P_site site) {
    __int128 high = (__int128)1 << (bits - signed_target);
    __int128 low = signed_target ? -high : 0;
    if (value < low || value >= high) P_panic(site, "integer conversion out of range");
    return (uint64_t)value;
}

static inline uint64_t P_index(__int128 index, uint64_t size, P_site site) {
    if (index < 0 || index >= size) P_panic(site, "array index out of bounds");
    return (uint64_t)index;
}

#ifdef P_MEMORY_DOMAINS
#include "domain_target.h"
#endif
#include "string_target.h"
#ifdef P_BYTES
#include "bytes_target.h"
#endif
#ifdef P_NET
#include "net_target.h"
#endif
#ifdef P_PROCESS
#include "process_target.h"
#endif
#ifdef P_PATH
#include "path_target.h"
#endif
#if defined(P_FS_ASYNC) || defined(P_CHILD_ASYNC) || defined(P_IO_ASYNC) || defined(P_HTTP_ASYNC)
#include "worker_target.h"
#endif
#ifdef P_IO
#include "io_target.h"
#endif
#ifdef P_HTTP
#include "http_target.h"
#endif
#ifdef P_CHILD_PROCESS
#include "child_process_target.h"
#endif
#ifdef P_FS
#include "fs_target.h"
#endif

#ifdef P_JSON
#include "json.h"
#endif

static inline void P_print_signed(int64_t value) { printf("%" PRId64 "\n", value); }
static inline void P_print_unsigned(uint64_t value) { printf("%" PRIu64 "\n", value); }
static inline void P_print_bool(bool value) { puts(value ? "true" : "false"); }
static inline void P_print_f32(float value) { printf("%.9g\n", (double)value); }
static inline void P_print_f64(double value) { printf("%.17g\n", value); }
#ifndef P_MEMORY_DOMAINS
static inline void P_print_string(P_string value) {
    fwrite(value.data, 1, (size_t)value.length, stdout);
    putchar('\n');
}
#endif
static inline void P_write_byte(uint8_t value) { putchar(value); }

static inline void P_console_signed(FILE *stream, int64_t value) { fprintf(stream, "%" PRId64, value); }
static inline void P_console_unsigned(FILE *stream, uint64_t value) { fprintf(stream, "%" PRIu64, value); }
static inline void P_console_bool(FILE *stream, bool value) { fputs(value ? "true" : "false", stream); }
static inline void P_console_f32(FILE *stream, float value) { fprintf(stream, "%.9g", (double)value); }
static inline void P_console_f64(FILE *stream, double value) { fprintf(stream, "%.17g", value); }
#ifndef P_MEMORY_DOMAINS
static inline void P_console_string(FILE *stream, P_string value) { fwrite(value.data, 1, (size_t)value.length, stream); }

#endif

#define P_math_abs fabs
#define P_math_acos acos
#define P_math_asin asin
#define P_math_atan atan
#define P_math_atan2 atan2
#define P_math_ceil ceil
#define P_math_cos cos
#define P_math_exp exp
#define P_math_floor floor
#define P_math_log log
#define P_math_log2 log2
#define P_math_log10 log10
#define P_math_pow pow
#define P_math_sin sin
#define P_math_sqrt sqrt
#define P_math_tan tan
#define P_math_trunc trunc

#define P_math_E 2.718281828459045
#define P_math_LN2 0.6931471805599453
#define P_math_LN10 2.302585092994046
#define P_math_LOG2E 1.4426950408889634
#define P_math_LOG10E 0.4342944819032518
#define P_math_PI 3.141592653589793
#define P_math_SQRT1_2 0.7071067811865476
#define P_math_SQRT2 1.4142135623730951

static inline double P_math_min(double left, double right) {
    if (isnan(left) || isnan(right)) return NAN;
    if (!left && !right) return signbit(left) || signbit(right) ? -0.0 : 0.0;
    return left < right ? left : right;
}

static inline double P_math_max(double left, double right) {
    if (isnan(left) || isnan(right)) return NAN;
    if (!left && !right) return signbit(left) && signbit(right) ? -0.0 : 0.0;
    return left > right ? left : right;
}

static inline double P_math_round(double value) {
    double base = floor(value);
    double rounded = value - base >= 0.5 ? base + 1.0 : base;
    return copysign(rounded, value);
}

static inline uint64_t P_time_now(P_site at) {
#ifdef _WIN32
    LARGE_INTEGER frequency, ticks;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 ||
        !QueryPerformanceCounter(&ticks) || ticks.QuadPart < 0) P_panic(at, "cannot read the monotonic clock");
    uint64_t amount = (uint64_t)ticks.QuadPart;
    uint64_t scale = (uint64_t)frequency.QuadPart;
    uint64_t seconds = amount / scale;
    uint64_t fraction = (__uint128_t)(amount % scale) * UINT64_C(1000000000) / scale;
#else
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) || time.tv_sec < 0) P_panic(at, "cannot read the monotonic clock");
    uint64_t seconds = (uint64_t)time.tv_sec;
    uint64_t fraction = (uint64_t)time.tv_nsec;
#endif
    return P_add_u64(P_mul_u64(seconds, UINT64_C(1000000000), at), fraction, at);
}

static inline uint64_t P_time_between(uint64_t begin, uint64_t end, P_site at) {
    return P_sub_u64(end, begin, at);
}

static inline uint64_t P_time_elapsed(uint64_t begin, P_site at) {
    return P_time_between(begin, P_time_now(at), at);
}

static inline uint64_t P_duration_fromNanoseconds(uint64_t value, P_site at) { (void)at; return value; }
static inline uint64_t P_duration_fromMilliseconds(uint64_t value, P_site at) { return P_mul_u64(value, UINT64_C(1000000), at); }
static inline uint64_t P_duration_fromSeconds(uint64_t value, P_site at) { return P_mul_u64(value, UINT64_C(1000000000), at); }
static inline uint64_t P_duration_toNanoseconds(uint64_t value, P_site at) { (void)at; return value; }
static inline double P_duration_toMilliseconds(uint64_t value, P_site at) { (void)at; return (double)value / 1000000.0; }
static inline double P_duration_toSeconds(uint64_t value, P_site at) { (void)at; return (double)value / 1000000000.0; }

static inline void P_wait_nanoseconds(uint64_t nanoseconds, P_site at) {
#ifdef _WIN32
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer) timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    if (!timer) P_panic(at, "cannot create sleep timer");
    // Relative due times are negative, in 100 ns units. Round up without overflowing.
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(nanoseconds / 100 + (nanoseconds % 100 != 0));
    BOOL armed = SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
    DWORD status = armed ? WaitForSingleObject(timer, INFINITE) : WAIT_FAILED;
    CloseHandle(timer);
    if (status != WAIT_OBJECT_0) P_panic(at, "cannot wait for sleep timer");
#else
    struct timespec delay = {
        .tv_sec = nanoseconds / UINT64_C(1000000000),
        .tv_nsec = nanoseconds % UINT64_C(1000000000),
    };
    if (nanosleep(&delay, NULL) && errno != EINTR) P_panic(at, "cannot wait for sleep timer");
#endif
}

static inline uint64_t P_sleep_remaining(uint64_t start, uint64_t duration, P_site at) {
    if (!duration) return 0;
    uint64_t elapsed = P_time_elapsed(start, at);
    return elapsed < duration ? duration - elapsed : 0;
}

static inline void P_time_sleepSync(uint64_t duration, P_site at) {
    if (!duration) return;
    uint64_t start = P_time_now(at);
    for (uint64_t left; (left = P_sleep_remaining(start, duration, at)) != 0;) {
        P_wait_nanoseconds(left, at);
    }
}

#ifdef P_ASYNC
typedef struct {
    uint64_t start, duration;
    P_site site;
} P_sleep_frame;

static inline uint64_t P_timer_remaining(void *frame) {
    P_sleep_frame *timer = frame;
    return P_sleep_remaining(timer->start, timer->duration, timer->site);
}

static inline int P_timer_step(void *frame, int cancel) {
    return cancel || P_timer_remaining(frame) == 0;
}

static inline void P_timer_wait(void *frame, uint64_t delay) {
    P_sleep_frame *timer = frame;
    P_wait_nanoseconds(delay, timer->site);
}

static inline Task *P_time_sleep(uint64_t milliseconds, P_site at, const char *location) {
    uint64_t duration = P_duration_fromMilliseconds(milliseconds, at);
    uint64_t start = duration ? P_time_now(at) : 0;
    Task *task = paper_task_start(sizeof(P_sleep_frame), 0, 0, P_timer_step, NULL, location);
    P_sleep_frame *timer = paper_task_frame(task);
    *timer = (P_sleep_frame){start, duration, at};
    paper_task_set_timer(task, P_timer_remaining, P_timer_wait);
    return task;
}
#endif

static inline void *P_resolve(const char *library, const char *symbol, P_site site) {
#ifdef _WIN32
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, library, -1, NULL, 0);
    if (!length) P_panic(site, "invalid UTF-8 DLL path");
    wchar_t *path = calloc((size_t)length, sizeof(*path));
    if (!path) P_panic(site, "allocation failed");
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, library, -1, path, length)) {
        P_panic(site, "invalid UTF-8 DLL path");
    }
    HMODULE handle = LoadLibraryW(path);
    free(path);
    if (!handle) P_panic(site, "cannot load DLL");
    FARPROC address = GetProcAddress(handle, symbol);
    if (!address) P_panic(site, "cannot find native symbol");
    return (void *)address;
#else
    void *handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (!handle) P_panic(site, dlerror());
    dlerror();
    void *address = dlsym(handle, symbol);
    const char *error = dlerror();
    if (error || !address) P_panic(site, error ? error : "null native symbol");
    return address;
#endif
}
#endif
