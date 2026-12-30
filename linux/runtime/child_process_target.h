#ifndef PAPER_CHILD_PROCESS_TARGET_H
#define PAPER_CHILD_PROCESS_TARGET_H

#include "child_process.h"

typedef struct {
    P_string captured_out, captured_err, error;
    int32_t status, signal;
} PaperChildResult;

static inline char *P_child_argument(PaperChildJob *job, P_string value, P_site site) {
    uint64_t length = P_text_length(value);
    if (length >= SIZE_MAX) P_panic(site, "child process argument is too large");
    char *text = P_allocate((size_t)length + 1, site);
    if (length) P_text_read(value, 0, text, (size_t)length, site);
    if (memchr(text, 0, (size_t)length)) {
        snprintf(job->error, sizeof(job->error), "spawn: argument contains a NUL byte");
    }
    return text;
}

static inline PaperChildJob *P_child_job(bool shell, P_string command, PaperSequence *args, P_site site) {
    uint64_t count = args ? args->length : 0;
    if (count > SIZE_MAX / sizeof(char *) - 2) P_panic(site, "too many child process arguments");
    PaperChildJob *job = P_allocate(sizeof(*job), site);
    job->shell = shell;
    job->argc = (size_t)count + 1;
    job->argv = P_allocate((job->argc + 1) * sizeof(*job->argv), site);
    job->argv[0] = P_child_argument(job, command, site);
    if (args) {
        PaperDomain *home = paper_domain_of(args);
        for (size_t i = 0; i < count; i++) {
            P_string arg;
            paper_buffer_read(args->buffer, home, i * sizeof(arg), &arg, sizeof(arg), P_location(site));
            job->argv[i + 1] = P_child_argument(job, arg, site);
        }
    }
    return job;
}

static inline PaperChildResult *P_child_result(PaperChildJob *job, PaperDomain *home, P_site site) {
    PaperChildResult *value = paper_domain_alloc(home, sizeof(*value), P_location(site));
    *value = (PaperChildResult){
        .captured_out = P_text(job->out.data ? job->out.data : "", job->out.length, home, site),
        .captured_err = P_text(job->err.data ? job->err.data : "", job->err.length, home, site),
        .error = P_text(job->error, strlen(job->error), home, site),
        .status = job->status,
        .signal = job->signal,
    };
    paper_child_free(job);
    return value;
}

static inline PaperChildResult *P_child_sync(PaperChildJob *job, PaperDomain *home, P_site site) {
    paper_child_run(job);
    return P_child_result(job, home, site);
}

#ifdef P_CHILD_ASYNC
static inline void P_child_finish(void *job, void *out, PaperDomain *home, P_site site) {
    *(PaperChildResult **)out = P_child_result(job, home, site);
}

static inline Task *P_child_start(PaperChildJob *job, Drop drop, P_site site) {
    return P_worker_start(job, paper_child_run, P_child_finish, paper_child_free,
                          sizeof(PaperChildResult *), drop, site);
}
#endif

#ifdef P_CHILD_STREAM
#include <stdatomic.h>

typedef struct {
    P_IoStream *input, *output, *error_output;
    PaperChildProcess *process;
} P_StreamingChild;

static inline P_StreamingChild *P_child_spawn_stream(PaperChildJob *job, PaperDomain *home, P_site site) {
    PaperChildStreams streams = paper_child_launch(job);
    if (!streams.process) P_panic(site, job->error);
    paper_child_free(job);
    P_StreamingChild *value = paper_domain_alloc(home, sizeof(*value), P_location(site));
    const char *at = P_location(site);
    *value = (P_StreamingChild){
        .input = P_io_owner(paper_io_child_pipe(streams.input, true, at), home, site),
        .output = P_io_owner(paper_io_child_pipe(streams.output, false, at), home, site),
        .error_output = P_io_owner(paper_io_child_pipe(streams.error, false, at), home, site),
        .process = streams.process,
    };
    return value;
}

static inline void P_child_stream_drop(P_StreamingChild *value) {
    if (!value) return;
    P_io_drop(value->input);
    P_io_drop(value->output);
    P_io_drop(value->error_output);
    paper_child_release(value->process);
    paper_domain_free(value);
}

static inline P_StreamingChild *P_child_stream_copy(P_StreamingChild *value, PaperDomain *home, P_site site) {
    if (!value) return NULL;
    paper_domain_export(value, home, P_location(site));
    P_StreamingChild *copy = paper_domain_alloc(home, sizeof(*copy), P_location(site));
    paper_child_retain(value->process);
    *copy = (P_StreamingChild){
        .input = P_io_copy(value->input, home, site),
        .output = P_io_copy(value->output, home, site),
        .error_output = P_io_copy(value->error_output, home, site),
        .process = value->process,
    };
    return copy;
}

#ifdef P_CHILD_ASYNC
typedef struct {
    PaperChildProcess *process;
    atomic_bool cancelled;
    int32_t status;
} P_child_wait_job;

static inline void P_child_wait_run(void *opaque) {
    P_child_wait_job *job = opaque;
    while (!atomic_load_explicit(&job->cancelled, memory_order_acquire) &&
           !paper_child_poll(job->process, &job->status)) paper_child_wait_tick();
}

static inline void P_child_wait_cancel(void *opaque) {
    P_child_wait_job *job = opaque;
    atomic_store_explicit(&job->cancelled, true, memory_order_release);
}

static inline void P_child_wait_discard(void *opaque) {
    P_child_wait_job *job = opaque;
    paper_child_release(job->process);
    free(job);
}

static inline void P_child_wait_finish(void *opaque, void *out, PaperDomain *home, P_site site) {
    (void)home;
    (void)site;
    P_child_wait_job *job = opaque;
    *(int32_t *)out = job->status;
    P_child_wait_discard(job);
}

static inline Task *P_child_wait(P_StreamingChild *value, P_site site) {
    P_child_wait_job *job = P_allocate(sizeof(*job), site);
    job->process = value->process;
    paper_child_retain(job->process);
    atomic_init(&job->cancelled, false);
    return P_worker_start_cancelable(job, P_child_wait_run, P_child_wait_finish, P_child_wait_discard,
                                     P_child_wait_cancel, sizeof(int32_t), NULL, site);
}
#endif
#endif

#endif
