#ifndef PAPER_WORKER_TARGET_H
#define PAPER_WORKER_TARGET_H

typedef struct {
    Thread *worker;
    void *job;
    void (*run)(void *);
    void (*finish)(void *, void *, PaperDomain *, P_site);
    void (*discard)(void *);
    void (*cancel)(void *);
    uint64_t progress;
    P_site site;
    _Alignas(max_align_t) unsigned char result[];
} P_worker_frame;

static inline void P_worker_run(void *frame) {
    P_worker_frame *pending = *(P_worker_frame **)frame;
    pending->run(pending->job);
}

static inline int P_worker_step(void *frame, int cancel) {
    P_worker_frame *pending = frame;
    if (!cancel) {
        // Snapshot before checking readiness so the executor cannot miss a wakeup.
        pending->progress = paper_thread_progress();
        if (!paper_thread_ready(pending->worker)) return 0;
    } else if (pending->cancel) pending->cancel(pending->job);
    paper_thread_join(pending->worker, NULL, P_location(pending->site));
    if (cancel) pending->discard(pending->job);
    else pending->finish(pending->job, pending->result, NULL, pending->site);
    return 1;
}

static inline void P_worker_wait(void *frame, uint64_t timeout) {
    P_worker_frame *pending = frame;
    paper_thread_wait_progress(pending->progress, timeout, P_location(pending->site));
}

static inline int P_worker_subscribe(void *frame, void (*wake)(void *), void *state) {
    P_worker_frame *pending = frame;
    return paper_thread_subscribe(pending->progress, wake, state);
}

static inline Task *P_worker_start_cancelable(void *job, void (*run)(void *),
                                  void (*finish)(void *, void *, PaperDomain *, P_site),
                                  void (*discard)(void *), void (*cancel)(void *),
                                  size_t size, Drop drop, P_site site) {
    const char *at = P_location(site);
    size_t offset = offsetof(P_worker_frame, result);
    if (size > SIZE_MAX - offset) P_panic(site, "worker result exceeds address space");
    Task *task = paper_task_start(offset + size, offset, size, P_worker_step, drop, at);
    P_worker_frame *pending = paper_task_frame(task);
    P_worker_frame **worker = paper_thread_frame_new(sizeof(*worker), at);
    *worker = pending;
    pending->job = job;
    pending->run = run;
    pending->finish = finish;
    pending->discard = discard;
    pending->cancel = cancel;
    pending->site = site;
    pending->worker = paper_thread_start_observed(worker, P_worker_run, at);
    paper_task_set_wait(task, P_worker_wait, P_worker_subscribe);
    return task;
}

static inline Task *P_worker_start(void *job, void (*run)(void *),
                                  void (*finish)(void *, void *, PaperDomain *, P_site),
                                  void (*discard)(void *), size_t size, Drop drop, P_site site) {
    return P_worker_start_cancelable(job, run, finish, discard, NULL, size, drop, site);
}

#endif
