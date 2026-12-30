#ifndef PAPER_ASYNC_H
#define PAPER_ASYNC_H

#include <stddef.h>
#include <stdint.h>
#include "external.h"

typedef struct Task Task;
typedef struct Channel Channel;
typedef void (*Drop)(void *);
typedef int (*Step)(void *, int);
typedef void (*Wait)(void *, uint64_t);

Task *paper_task_start(size_t frame_size, size_t result_offset, size_t result_size,
                      Step step, Drop drop_result, const char *site);
void *paper_task_frame(Task *task);
// A worker wait uses UINT64_MAX when there is no timer deadline. Subscriptions
// arm the external driver or report progress since the task last checked.
void paper_task_set_wait(Task *task, Wait wait, int (*subscribe)(void *, void (*)(void *), void *));
void paper_task_set_timer(Task *task, uint64_t (*remaining)(void *), Wait wait);
Task *paper_external_task_start(uintptr_t operation, const char *site);
void paper_task_drop(Task *task);
int paper_task_take(Task **owner, void *result);
int paper_task_run(Task *root, void *result, const char *site);

Channel *paper_channel_new(size_t capacity, size_t stride, Drop drop_message, const char *site);
void paper_channel_retain(Channel *channel);
void paper_channel_release(Channel *channel);
void paper_channel_close(Channel *channel);
int paper_channel_send(Channel *channel, void *message);
int paper_channel_receive(Channel *channel, void *result, const char *site);

static inline void P_cleanup_task(Task **slot) {
    paper_task_drop(*slot);
    *slot = NULL;
}

static inline Task *P_take_task(Task **slot) {
    Task *value = *slot;
    *slot = NULL;
    return value;
}

static inline void P_cleanup_channel(Channel **slot) {
    paper_channel_release(*slot);
    *slot = NULL;
}

#endif
