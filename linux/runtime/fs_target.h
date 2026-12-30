#ifndef PAPER_FS_TARGET_H
#define PAPER_FS_TARGET_H

#include <errno.h>
#include "fs.h"

static inline PaperFsJob *P_fs_job(enum PaperFsOperation op, P_site site) {
    PaperFsJob *job = P_allocate(sizeof(*job), site);
    job->op = op;
    job->mode = op == FS_MKDIR ? 0777 : 0666;
    return job;
}

static inline char *P_fs_argument(PaperFsJob *job, P_string value, bool bytes, P_site site) {
    uint64_t length = P_text_length(value);
    if (length >= SIZE_MAX) P_panic(site, "fs argument is too large");
    char *data = P_allocate((size_t)length + 1, site);
    if (length) P_text_read(value, 0, data, (size_t)length, site);
    if (bytes) job->length = (size_t)length;
    else if (memchr(data, 0, (size_t)length)) job->error = EINVAL;
    return data;
}

static inline void P_fs_check(PaperFsJob *job, P_site site) {
    if (!job->error || job->op == FS_EXISTS) return;
    fprintf(stderr, "%s:%d:%d: runtime error: %s: %s '%s'", site.path, site.line, site.column,
            paper_fs_code(job->error), paper_fs_operation(job->op), job->path);
    if (job->other) fprintf(stderr, " -> '%s'", job->other);
    fprintf(stderr, " (%s)\n", strerror(job->error));
    paper_fs_free(job);
    exit(1);
}

// Consume the longest valid prefix of a UTF-8 scalar. Malformed spans
// are replaced by U+FFFD, as in Node's UTF-8 decoding.
static inline size_t P_fs_utf8_span(const unsigned char *data, size_t size, bool *valid) {
    unsigned char first = data[0];
    *valid = true;
    if (first < 0x80) return 1;
    *valid = false;
    if (first < 0xc2 || first > 0xf4) return 1;
    size_t width = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    for (size_t index = 1; index < width; index++) {
        if (index >= size) return index;
        unsigned char byte = data[index];
        if (!P_text_continuation(byte)) return index;
        if (index == 1 && ((first == 0xe0 && byte < 0xa0) || (first == 0xed && byte >= 0xa0) ||
                           (first == 0xf0 && byte < 0x90) || (first == 0xf4 && byte >= 0x90))) return 1;
    }
    *valid = true;
    return width;
}

static inline P_string P_fs_text(const unsigned char *data, size_t length, PaperDomain *home, P_site site) {
    size_t size = 0;
    bool all_valid = true;
    for (size_t i = 0; i < length;) {
        bool valid;
        size_t span = P_fs_utf8_span(data + i, length - i, &valid);
        size_t extra = valid ? span : 3;
        if (extra > SIZE_MAX - size) P_panic(site, "fs text exceeds address space");
        if (!valid) all_valid = false;
        size += extra;
        i += span;
    }
    if (all_valid) return P_text((const char *)data, length, home, site);
    unsigned char *decoded = P_allocate(size, site);
    for (size_t i = 0, offset = 0; i < length;) {
        bool valid;
        size_t span = P_fs_utf8_span(data + i, length - i, &valid);
        if (valid) { memcpy(decoded + offset, data + i, span); offset += span; }
        else { memcpy(decoded + offset, "\xef\xbf\xbd", 3); offset += 3; }
        i += span;
    }
    P_string result = P_text((const char *)decoded, size, home, site);
    free(decoded);
    return result;
}

static inline PaperSequence *P_fs_sequence(PaperFsJob *job, PaperDomain *home, P_site site) {
    if (job->op == FS_READDIR) {
        const char *at = P_location(site);
        PaperSequence *items = paper_sequence_new(home, job->count, sizeof(P_string), at);
        items->length = job->count;
        for (size_t i = 0; i < job->count; i++) {
            const unsigned char *name = (const unsigned char *)job->names[i];
            P_string text = P_fs_text(name, strlen(job->names[i]), home, site);
            paper_buffer_write(items->buffer, paper_domain_of(items), i * sizeof(text), &text, sizeof(text), at);
        }
        return items;
    }
    if (job->op != FS_READ || job->encoding) return P_fs_text(job->data, job->length, home, site);
    return P_text((const char *)job->data, job->length, home, site);
}

static inline void P_fs_result(PaperFsJob *job, void *out, PaperDomain *home, P_site site) {
    P_fs_check(job, site);
    switch (job->op) {
    case FS_EXISTS: *(bool *)out = !job->error; break;
    case FS_STAT: case FS_LSTAT: *(PaperFsStats *)out = job->stats; break;
    case FS_READ: case FS_READDIR: case FS_REALPATH: case FS_MKDTEMP: case FS_READLINK:
        *(PaperSequence **)out = P_fs_sequence(job, home, site);
        break;
    default: break;
    }
    paper_fs_free(job);
}

#ifdef P_FS_ASYNC
static inline void P_fs_worker(void *job) { paper_fs_run(job); }

static inline void P_fs_finish(void *job, void *out, PaperDomain *home, P_site site) {
    P_fs_result(job, out, home, site);
}

static inline void P_fs_discard(void *job) { paper_fs_free(job); }

static inline Task *P_fs_start(PaperFsJob *job, size_t size, Drop drop, P_site site) {
    return P_worker_start(job, P_fs_worker, P_fs_finish, P_fs_discard, size, drop, site);
}
#endif
#endif
