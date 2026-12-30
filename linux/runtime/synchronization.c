#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "synchronization.h"

#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#endif

enum { PAPER_MUTEX, PAPER_RWLOCK, PAPER_ATOMIC };

struct Shared {
    atomic_size_t references;
    int kind;
    union {
        _Atomic uint64_t value;
#ifdef _WIN32
        SRWLOCK lock;
#else
        pthread_mutex_t mutex;
        pthread_rwlock_t rwlock;
#endif
    } state;
    alignas(max_align_t) unsigned char storage[];
};

struct Thread {
#ifdef _WIN32
    HANDLE os_thread;
#else
    pthread_t os_thread;
#endif
    void (*run)(void *);
    void *frame;
    size_t result_size;
    bool observed;
    atomic_bool done;
};

static void fail(const char *at, const char *message) {
    fprintf(stderr, "%s: runtime error: %s\n", at, message);
    exit(1);
}

static void *allocate(size_t size, const char *at) {
    void *memory = calloc(1, size);
    if (!memory) fail(at, "synchronization allocation failed");
    return memory;
}

Shared *paper_lock_new(int kind, size_t size, const void *value, const char *at) {
    if (size > SIZE_MAX - sizeof(Shared)) fail(at, "lock payload exceeds address space");
    Shared *shared = allocate(sizeof(Shared) + size, at);
    atomic_init(&shared->references, 1);
    shared->kind = kind;
    if (size) memcpy(shared->storage, value, size);
#ifdef _WIN32
    InitializeSRWLock(&shared->state.lock);
#else
    int error = kind == PAPER_MUTEX ? pthread_mutex_init(&shared->state.mutex, NULL)
                                   : pthread_rwlock_init(&shared->state.rwlock, NULL);
    if (error) fail(at, "cannot initialize lock");
#endif
    return shared;
}

Shared *paper_atomic_new(uint64_t value, const char *at) {
    Shared *shared = allocate(sizeof(Shared), at);
    atomic_init(&shared->references, 1);
    shared->kind = PAPER_ATOMIC;
    atomic_init(&shared->state.value, value);
    return shared;
}

void paper_shared_retain(Shared *shared) {
    atomic_fetch_add_explicit(&shared->references, 1, memory_order_relaxed);
}

void paper_shared_release(Shared *shared) {
    if (!shared || atomic_fetch_sub_explicit(&shared->references, 1, memory_order_acq_rel) != 1) return;
#ifndef _WIN32
    if (shared->kind == PAPER_MUTEX) pthread_mutex_destroy(&shared->state.mutex);
    if (shared->kind == PAPER_RWLOCK) pthread_rwlock_destroy(&shared->state.rwlock);
#endif
    free(shared);
}

void *paper_lock_acquire(Shared *shared, int read_only, const char *at) {
#ifdef _WIN32
    (void)at;
    if (read_only) AcquireSRWLockShared(&shared->state.lock);
    else AcquireSRWLockExclusive(&shared->state.lock);
#else
    int error;
    if (shared->kind == PAPER_MUTEX) error = pthread_mutex_lock(&shared->state.mutex);
    else if (read_only) error = pthread_rwlock_rdlock(&shared->state.rwlock);
    else error = pthread_rwlock_wrlock(&shared->state.rwlock);
    if (error) fail(at, "cannot acquire lock");
#endif
    return shared->storage;
}

void paper_lock_release(Shared *shared, int read_only, const char *at) {
#ifdef _WIN32
    (void)at;
    if (read_only) ReleaseSRWLockShared(&shared->state.lock);
    else ReleaseSRWLockExclusive(&shared->state.lock);
#else
    (void)read_only;
    int error = shared->kind == PAPER_MUTEX ? pthread_mutex_unlock(&shared->state.mutex)
                                           : pthread_rwlock_unlock(&shared->state.rwlock);
    if (error) fail(at, "cannot release lock");
#endif
}

uint64_t paper_atomic_load(Shared *shared) {
    return atomic_load(&shared->state.value);
}

void paper_atomic_store(Shared *shared, uint64_t value) {
    atomic_store(&shared->state.value, value);
}

uint64_t paper_atomic_swap(Shared *shared, uint64_t value) {
    return atomic_exchange(&shared->state.value, value);
}

int paper_atomic_compareExchange(Shared *shared, uint64_t expected, uint64_t replacement) {
    return atomic_compare_exchange_strong(&shared->state.value, &expected, replacement);
}

void *paper_thread_frame_new(size_t size, const char *at) {
    return allocate(size, at);
}

// Observed workers signal the async executor without touching its task queue.
static uint64_t worker_progress;
static void (*worker_wake)(void *);
static void *worker_wake_state;
#ifdef _WIN32
static SRWLOCK worker_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE worker_changed = CONDITION_VARIABLE_INIT;
static void lock_workers(void) { AcquireSRWLockExclusive(&worker_lock); }
static void unlock_workers(void) { ReleaseSRWLockExclusive(&worker_lock); }
static void signal_workers(void) { WakeAllConditionVariable(&worker_changed); }
#else
static pthread_mutex_t worker_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t worker_init = PTHREAD_ONCE_INIT;
static pthread_cond_t worker_changed;

static void init_workers(void) {
    pthread_condattr_t attributes;
    if (pthread_condattr_init(&attributes) ||
        pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC) ||
        pthread_cond_init(&worker_changed, &attributes)) {
        fail("<async executor>", "cannot initialize worker condition");
    }
    pthread_condattr_destroy(&attributes);
}

static void lock_workers(void) {
    pthread_once(&worker_init, init_workers);
    pthread_mutex_lock(&worker_lock);
}
static void unlock_workers(void) { pthread_mutex_unlock(&worker_lock); }
static void signal_workers(void) { pthread_cond_broadcast(&worker_changed); }
#endif

uint64_t paper_thread_progress(void) {
    lock_workers();
    uint64_t progress = worker_progress;
    unlock_workers();
    return progress;
}

int paper_thread_subscribe(uint64_t progress, void (*wake)(void *), void *state) {
    lock_workers();
    int armed = !wake || worker_progress == progress;
    if (armed) {
        worker_wake = wake;
        worker_wake_state = state;
    }
    unlock_workers();
    return armed;
}

void paper_thread_wait_progress(uint64_t progress, uint64_t timeout, const char *at) {
    lock_workers();
    if (worker_progress == progress) {
#ifdef _WIN32
        uint64_t milliseconds = timeout / 1000000 + (timeout % 1000000 != 0);
        DWORD wait = timeout == UINT64_MAX ? INFINITE :
                     milliseconds >= INFINITE ? INFINITE - 1 : (DWORD)milliseconds;
        if (!SleepConditionVariableSRW(&worker_changed, &worker_lock, wait, 0) &&
            GetLastError() != ERROR_TIMEOUT) fail(at, "cannot wait for worker progress");
#else
        int status;
        if (timeout == UINT64_MAX) status = pthread_cond_wait(&worker_changed, &worker_lock);
        else {
            struct timespec deadline;
            if (clock_gettime(CLOCK_MONOTONIC, &deadline)) fail(at, "cannot read the monotonic clock");
            deadline.tv_sec += timeout / UINT64_C(1000000000);
            deadline.tv_nsec += timeout % UINT64_C(1000000000);
            if (deadline.tv_nsec >= 1000000000L) {
                deadline.tv_sec++;
                deadline.tv_nsec -= 1000000000L;
            }
            status = pthread_cond_timedwait(&worker_changed, &worker_lock, &deadline);
        }
        if (status && status != ETIMEDOUT) fail(at, "cannot wait for worker progress");
#endif
    }
    unlock_workers();
}

int paper_thread_ready(Thread *thread) {
    return atomic_load_explicit(&thread->done, memory_order_acquire);
}

#ifdef _WIN32
static unsigned __stdcall run_thread(void *argument) {
#else
static void *run_thread(void *argument) {
#endif
    Thread *thread = argument;
    thread->run(thread->frame);
    if (thread->observed) {
        lock_workers();
        atomic_store_explicit(&thread->done, true, memory_order_release);
        worker_progress++;
        signal_workers();
        if (worker_wake) worker_wake(worker_wake_state);
        unlock_workers();
    }
    return 0;
}

static Thread *start_thread(void *frame, void (*run)(void *), size_t result_size, bool observed, const char *at) {
    Thread *thread = allocate(sizeof(Thread), at);
    thread->frame = frame;
    thread->run = run;
    thread->result_size = result_size;
    thread->observed = observed;
    atomic_init(&thread->done, false);
#ifdef _WIN32
    thread->os_thread = (HANDLE)_beginthreadex(NULL, 0, run_thread, thread, 0, NULL);
    if (!thread->os_thread) fail(at, "cannot create OS thread");
#else
    if (pthread_create(&thread->os_thread, NULL, run_thread, thread)) fail(at, "cannot create OS thread");
#endif
    return thread;
}

Thread *paper_thread_start(void *frame, void (*run)(void *), size_t result_size, const char *at) {
    return start_thread(frame, run, result_size, false, at);
}

Thread *paper_thread_start_observed(void *frame, void (*run)(void *), const char *at) {
    return start_thread(frame, run, 0, true, at);
}

void paper_thread_join(Thread *thread, void *result, const char *at) {
    if (!thread) return;
#ifdef _WIN32
    if (WaitForSingleObject(thread->os_thread, INFINITE) != WAIT_OBJECT_0) fail(at, "cannot join OS thread");
    CloseHandle(thread->os_thread);
#else
    if (pthread_join(thread->os_thread, NULL)) fail(at, "cannot join OS thread");
#endif
    if (result && thread->result_size) memcpy(result, thread->frame, thread->result_size);
    free(thread->frame);
    free(thread);
}

void paper_thread_yield(void) {
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

#ifdef _WIN32
static SRWLOCK native_symbols = SRWLOCK_INIT;
void P_native_lock(void) { AcquireSRWLockExclusive(&native_symbols); }
void P_native_unlock(void) { ReleaseSRWLockExclusive(&native_symbols); }
#else
static pthread_mutex_t native_symbols = PTHREAD_MUTEX_INITIALIZER;
void P_native_lock(void) { pthread_mutex_lock(&native_symbols); }
void P_native_unlock(void) { pthread_mutex_unlock(&native_symbols); }
#endif
