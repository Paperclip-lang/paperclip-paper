#include "async.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Task {
    struct Task *previous, *next;
    void *frame, *result;
    size_t result_size;
    Step step;
    Wait wait;
    int (*subscribe)(void *, void (*)(void *), void *);
    uint64_t (*remaining)(void *);
    Drop drop_result;
    PaperExternalDriver *driver;
    int queued, done;
};

struct Channel {
    size_t refs, capacity, stride, head, count;
    int closed;
    Drop drop_message;
    unsigned char *data;
};

static Task *first, *last;
static size_t queued, generation;
static const char *closed_receive;
static PaperExternalDriver *external_driver;
static size_t external_tasks;

static void *allocate(size_t count, size_t size, const char *site) {
    void *pointer = calloc(count, size);
    if (!pointer) {
        fprintf(stderr, "%s: runtime error: async allocation failed\n", site);
        exit(1);
    }
    return pointer;
}

static void enqueue(Task *task) {
    task->previous = last;
    task->next = NULL;
    if (last) last->next = task;
    else first = task;
    last = task;
    task->queued = 1;
    queued++;
}

static void unlink_task(Task *task) {
    if (!task->queued) return;
    if (task->previous) task->previous->next = task->next;
    else first = task->next;
    if (task->next) task->next->previous = task->previous;
    else last = task->previous;
    task->queued = 0;
    queued--;
}

Task *paper_task_start(size_t frame_size, size_t result_offset, size_t result_size,
                      Step step, Drop drop_result, const char *site) {
    Task *task = allocate(1, sizeof(*task), site);
    task->frame = allocate(1, frame_size, site);
    task->result = (unsigned char *)task->frame + result_offset;
    task->result_size = result_size;
    task->step = step;
    task->drop_result = drop_result;
    enqueue(task);
    generation++;
    return task;
}

void *paper_task_frame(Task *task) {
    return task->frame;
}

void paper_task_set_wait(Task *task, Wait wait, int (*subscribe)(void *, void (*)(void *), void *)) {
    task->wait = wait;
    task->subscribe = subscribe;
}

typedef struct {
    PaperExternalOperation *operation;
    uintptr_t result;
} ExternalFrame;

static int external_step(void *frame, int cancel) {
    ExternalFrame *external = frame;
    return external->operation->step(external->operation, cancel, &external->result);
}

Task *paper_external_task_start(uintptr_t address, const char *site) {
    PaperExternalOperation *operation = (PaperExternalOperation *)address;
    if (!operation || !operation->step) {
        fprintf(stderr, "%s: runtime error: invalid external operation\n", site);
        exit(1);
    }
    PaperExternalDriver *driver = operation->driver;
    if (driver && (!driver->drive || !driver->wake || (external_driver && external_driver != driver))) {
        uintptr_t unused = 0;
        operation->step(operation, 1, &unused);
        fprintf(stderr, "%s: runtime error: external operations must share one event driver\n", site);
        exit(1);
    }
    Task *task = paper_task_start(sizeof(ExternalFrame), offsetof(ExternalFrame, result),
                                 sizeof(uintptr_t), external_step, operation->drop_result, site);
    ExternalFrame *frame = task->frame;
    frame->operation = operation;
    task->driver = driver;
    if (driver) {
        external_driver = driver;
        external_tasks++;
    }
    return task;
}

static void release_driver(Task *task) {
    if (!task->driver) return;
    if (--external_tasks == 0) external_driver = NULL;
    task->driver = NULL;
}

void paper_task_set_timer(Task *task, uint64_t (*remaining)(void *), Wait wait) {
    task->remaining = remaining;
    task->wait = wait;
}

void paper_task_drop(Task *task) {
    if (!task) return;
    unlink_task(task);
    if (!task->done) {
        generation++;
        release_driver(task);
        task->step(task->frame, 1);
    }
    else if (task->drop_result) task->drop_result(task->result);
    free(task->frame);
    free(task);
}

int paper_task_take(Task **owner, void *result) {
    Task *task = *owner;
    if (!task->done) return 0;
    if (task->result_size) memcpy(result, task->result, task->result_size);
    task->drop_result = NULL;
    *owner = NULL;
    paper_task_drop(task);
    return 1;
}

static int wait_for_progress(void) {
    Task *worker = NULL, *timer = NULL;
    uint64_t delay = UINT64_MAX;
    for (Task *task = first; task; task = task->next) {
        if (task->remaining) {
            uint64_t remaining = task->remaining(task->frame);
            if (remaining < delay) {
                delay = remaining;
                timer = task;
            }
        } else if (task->wait && !worker) worker = task;
    }
    if (external_driver) {
        if (!delay) return 1;
        PaperExternalDriver *driver = external_driver;
        // Subscribe before blocking so a worker completing between the queue
        // scan and drive cannot leave the executor stuck in the event loop.
        if (!worker || worker->subscribe(worker->frame, driver->wake, driver->state)) {
            driver->drive(driver->state, delay);
            if (worker) worker->subscribe(worker->frame, NULL, NULL);
        }
        return 1;
    }
    if (!worker && !timer) return 0;
    if (delay) {
        if (worker) worker->wait(worker->frame, delay);
        else timer->wait(timer->frame, delay);
    }
    return 1;
}

int paper_task_run(Task *root, void *result, const char *site) {
    size_t idle = 0;
    size_t steps = 0;
    // Poll in FIFO order. Retrying a blocked task does not count as progress.
    while (!root->done && !closed_receive && first) {
        if (idle >= queued) {
            if (!wait_for_progress()) break;
            idle = 0;
            steps = 0;
        } else if (external_driver && ++steps >= 64) {
            external_driver->drive(external_driver->state, 0);
            steps = 0;
        }
        Task *task = first;
        unlink_task(task);
        size_t before = generation;
        int status = task->step(task->frame, 0);
        if (status == 1) {
            task->done = 1;
            release_driver(task);
        }
        else enqueue(task);
        idle = status || generation != before ? 0 : idle + 1;
    }
    if (!root->done) {
        if (closed_receive) fprintf(stderr, "%s: runtime error: receive on a closed, empty channel\n", closed_receive);
        else fprintf(stderr, "%s: runtime error: async deadlock\n", site);
        paper_task_drop(root);
        return 1;
    }
    paper_task_take(&root, result);
    return 0;
}

Channel *paper_channel_new(size_t capacity, size_t stride, Drop drop_message, const char *site) {
    if (!capacity || (stride && capacity > SIZE_MAX / stride)) {
        fprintf(stderr, "%s: runtime error: invalid channel capacity\n", site);
        exit(1);
    }
    Channel *channel = allocate(1, sizeof(*channel), site);
    channel->data = stride ? allocate(capacity, stride, site) : NULL;
    channel->capacity = capacity;
    channel->stride = stride;
    channel->drop_message = drop_message;
    channel->refs = 1;
    return channel;
}

void paper_channel_retain(Channel *channel) {
    channel->refs++;
}

void paper_channel_close(Channel *channel) {
    if (channel->closed) return;
    channel->closed = 1;
    generation++;
}

static void advance(Channel *channel) {
    if (++channel->head == channel->capacity) channel->head = 0;
    channel->count--;
}

void paper_channel_release(Channel *channel) {
    if (!channel || --channel->refs) return;
    while (channel->drop_message && channel->count) {
        channel->drop_message(channel->data + channel->head * channel->stride);
        advance(channel);
    }
    free(channel->data);
    free(channel);
}

int paper_channel_send(Channel *channel, void *message) {
    if (channel->closed) {
        if (channel->drop_message) channel->drop_message(message);
        return 2;
    }
    if (channel->count == channel->capacity) return 0;
    size_t remaining = channel->capacity - channel->head;
    size_t tail = channel->count < remaining ? channel->head + channel->count : channel->count - remaining;
    if (channel->stride) {
        memcpy(channel->data + tail * channel->stride, message, channel->stride);
        memset(message, 0, channel->stride);
    }
    channel->count++;
    generation++;
    return 1;
}

int paper_channel_receive(Channel *channel, void *result, const char *site) {
    if (!channel->count) {
        if (channel->closed) closed_receive = site;
        return 0;
    }
    if (channel->stride) memcpy(result, channel->data + channel->head * channel->stride, channel->stride);
    advance(channel);
    generation++;
    return 1;
}
