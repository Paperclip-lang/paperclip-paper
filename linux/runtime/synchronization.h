#ifndef PAPER_SYNCHRONIZATION_H
#define PAPER_SYNCHRONIZATION_H

#include <stddef.h>
#include <stdint.h>

typedef struct Shared Shared;
typedef struct Thread Thread;

Shared *paper_lock_new(int kind, size_t size, const void *value, const char *at);
Shared *paper_atomic_new(uint64_t value, const char *at);
void paper_shared_retain(Shared *shared);
void paper_shared_release(Shared *shared);
void *paper_lock_acquire(Shared *shared, int read_only, const char *at);
void paper_lock_release(Shared *shared, int read_only, const char *at);
uint64_t paper_atomic_load(Shared *shared);
void paper_atomic_store(Shared *shared, uint64_t value);
uint64_t paper_atomic_swap(Shared *shared, uint64_t value);
int paper_atomic_compareExchange(Shared *shared, uint64_t expected, uint64_t replacement);

void *paper_thread_frame_new(size_t size, const char *at);
Thread *paper_thread_start(void *frame, void (*run)(void *), size_t result_size, const char *at);
void paper_thread_join(Thread *thread, void *result, const char *at);
Thread *paper_thread_start_observed(void *frame, void (*run)(void *), const char *at);
int paper_thread_ready(Thread *thread);
uint64_t paper_thread_progress(void);
int paper_thread_subscribe(uint64_t progress, void (*wake)(void *), void *state);
void paper_thread_wait_progress(uint64_t progress, uint64_t timeout, const char *at);
void paper_thread_yield(void);

void P_native_lock(void);
void P_native_unlock(void);

typedef struct {
    Shared *shared;
    void *value;
    int read_only;
    const char *at;
} P_guard;

static inline P_guard P_lock(Shared *shared, int read_only, const char *at) {
    return (P_guard){shared, paper_lock_acquire(shared, read_only, at), read_only, at};
}

static inline void P_cleanup_guard(P_guard *guard) {
    if (!guard->shared) return;
    paper_lock_release(guard->shared, guard->read_only, guard->at);
    guard->shared = NULL;
}

static inline Thread *P_take_thread(Thread **slot) {
    Thread *thread = *slot;
    *slot = NULL;
    return thread;
}

static inline void P_cleanup_thread(Thread **slot) {
    paper_thread_join(P_take_thread(slot), NULL, "<scope exit>");
}

static inline void P_cleanup_shared(Shared **slot) {
    paper_shared_release(*slot);
    *slot = NULL;
}

#endif
