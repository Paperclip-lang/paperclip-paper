#ifndef PAPER_IO_TARGET_H
#define PAPER_IO_TARGET_H

#include "paper_io.h"

typedef struct { PaperIoStream *native; } P_IoStream;

static inline P_IoStream *P_io_owner(PaperIoStream *native, PaperDomain *home, P_site site) {
    P_IoStream *stream = paper_domain_alloc(home, sizeof(*stream), P_location(site));
    stream->native = native;
    return stream;
}

static inline void P_io_drop(P_IoStream *value) {
    if (!value) return;
    paper_io_release(value->native);
    paper_domain_free(value);
}

static inline P_IoStream *P_io_copy(P_IoStream *value, PaperDomain *home, P_site site) {
    if (!value) return NULL;
    paper_domain_export(value, home, P_location(site));
    paper_io_retain(value->native);
    return P_io_owner(value->native, home, site);
}

static inline char *P_io_input(PaperSequence *bytes, P_site site) {
    uint64_t length = bytes->length;
    if (length >= SIZE_MAX) P_panic(site, "stream input exceeds address space");
    P_text_export(bytes, NULL, site);
    char *data = P_allocate((size_t)length + 1, site);
    if (length) P_text_read(bytes, 0, data, (size_t)length, site);
    return data;
}

static inline P_IoStream *P_io_memory(PaperSequence *initial, PaperDomain *home, P_site site) {
    char *data = initial ? P_io_input(initial, site) : NULL;
    size_t size = initial ? (size_t)initial->length : 0;
    return P_io_owner(paper_io_memory(data, size, P_location(site)), home, site);
}

static inline P_IoStream *P_io_open(P_string path, bool writing, PaperDomain *home, P_site site) {
    char *name = P_io_input(path, site);
    if (memchr(name, 0, path->length)) P_panic(site, "stream path contains a NUL byte");
    PaperIoStream *native = paper_io_open(name, writing, P_location(site));
    free(name);
    return P_io_owner(native, home, site);
}

static inline P_IoStream *P_io_socket(P_NetSocket *socket, PaperDomain *home, P_site site) {
    paper_domain_export(socket, home, P_location(site));
    PaperIoStream *native = paper_io_socket(socket->socket, P_location(site));
    P_net_drop(socket);
    return P_io_owner(native, home, site);
}

static inline size_t P_io_limit(uint64_t size, P_site site) {
    if (!size || size > PAPER_IO_MAX_CHUNK) P_panic(site, "stream chunk size must be between 1 and 16777216 bytes");
    return (size_t)size;
}

static inline PaperSequence *P_io_read(P_IoStream *stream, uint64_t size, PaperDomain *home, P_site site) {
    size_t limit = P_io_limit(size, site);
    char *data = P_allocate(limit, site);
    size_t count = paper_io_read(stream->native, data, limit, P_location(site));
    PaperSequence *result = P_text(data, count, home, site);
    free(data);
    return result;
}

static inline void P_io_write(P_IoStream *stream, PaperSequence *bytes, P_site site) {
    char *data = P_io_input(bytes, site);
    paper_io_write(stream->native, data, (size_t)bytes->length, P_location(site));
    free(data);
}

static inline bool P_io_is_open(P_IoStream *stream, P_site site) {
    return paper_io_is_open(stream->native, P_location(site));
}

static inline void P_io_end(P_IoStream *stream, P_site site) { paper_io_end(stream->native, P_location(site)); }
static inline void P_io_close(P_IoStream *stream, P_site site) { paper_io_close(stream->native, P_location(site)); }

static inline uint64_t P_io_pipe_sync(P_IoStream *source, P_IoStream *sink, uint64_t size, P_site site) {
    PaperIoPipe *job = paper_io_pipe(source->native, sink->native, P_io_limit(size, site), P_location(site));
    paper_io_pipe_run(job);
    uint64_t count = paper_io_pipe_count(job);
    paper_io_pipe_free(job);
    return count;
}

#ifdef P_IO_ASYNC
typedef struct {
    PaperIoStream *stream;
    char *data;
    size_t size;
    P_site site;
} P_io_job;

static inline void P_io_read_run(void *opaque) {
    P_io_job *job = opaque;
    job->size = paper_io_read_acquired(job->stream, job->data, job->size, P_location(job->site));
}

static inline void P_io_read_discard(void *opaque) {
    P_io_job *job = opaque;
    paper_io_read_release(job->stream);
    free(job->data);
    free(job);
}

static inline void P_io_read_result(void *opaque, void *out, PaperDomain *home, P_site site) {
    P_io_job *job = opaque;
    *(PaperSequence **)out = P_text(job->data, job->size, home, site);
    P_io_read_discard(job);
}

static inline Task *P_io_read_start(P_IoStream *stream, uint64_t size, Drop drop, P_site site) {
    const char *at = P_location(site);
    size_t limit = P_io_limit(size, site);
    P_io_job *job = P_allocate(sizeof(*job), site);
    paper_io_read_acquire(stream->native, at);
    *job = (P_io_job){stream->native, P_allocate(limit, site), limit, site};
    return P_worker_start(job, P_io_read_run, P_io_read_result, P_io_read_discard,
                          sizeof(PaperSequence *), drop, site);
}

static inline void P_io_open_run(void *opaque) {
    P_io_job *job = opaque;
    job->stream = paper_io_open_read_async(job->data, P_location(job->site));
}

static inline void P_io_open_discard(void *opaque) {
    P_io_job *job = opaque;
    if (job->stream) paper_io_release(job->stream);
    free(job->data);
    free(job);
}

static inline void P_io_open_result(void *opaque, void *out, PaperDomain *home, P_site site) {
    P_io_job *job = opaque;
    *(P_IoStream **)out = P_io_owner(job->stream, home, site);
    free(job->data);
    free(job);
}

static inline Task *P_io_open_start(P_string path, Drop drop, P_site site) {
    char *name = P_io_input(path, site);
    if (memchr(name, 0, path->length)) P_panic(site, "stream path contains a NUL byte");
    P_io_job *job = P_allocate(sizeof(*job), site);
    *job = (P_io_job){NULL, name, 0, site};
    return P_worker_start(job, P_io_open_run, P_io_open_result, P_io_open_discard,
                          sizeof(P_IoStream *), drop, site);
}

static inline void P_io_pipe_result(void *job, void *out, PaperDomain *home, P_site site) {
    (void)home;
    (void)site;
    *(uint64_t *)out = paper_io_pipe_count(job);
    paper_io_pipe_free(job);
}

static inline Task *P_io_pipe_start(P_IoStream *source, P_IoStream *sink, uint64_t size, P_site site) {
    PaperIoPipe *job = paper_io_pipe(source->native, sink->native, P_io_limit(size, site), P_location(site));
    return P_worker_start_cancelable(job, paper_io_pipe_run, P_io_pipe_result, paper_io_pipe_free,
                                     paper_io_pipe_cancel, sizeof(uint64_t), NULL, site);
}
#endif

#endif
