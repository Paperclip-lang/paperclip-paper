#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "paper_io.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define file_read _read
#define file_write _write
#define file_close _close
#else
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#define file_read read
#define file_write write
#define file_close close
#endif

enum StreamKind { IO_MEMORY, IO_FILE_READ, IO_FILE_WRITE, IO_SOCKET, IO_PIPE_READ, IO_PIPE_WRITE, IO_BACKEND };

typedef struct {
    char *data;
    size_t start, length, capacity;
} IoMemory;

struct PaperIoStream {
    enum StreamKind kind;
    atomic_size_t references;
    atomic_bool busy;
    bool closed, ended;
    union {
        IoMemory memory;
        int file;
        intptr_t pipe;
        PaperSocket *socket;
        struct { const PaperIoBackend *ops; void *state; } custom;
    } backend;
};

struct PaperIoPipe {
    PaperIoStream *source, *sink;
    size_t chunk;
    uint64_t count;
    atomic_bool cancelled;
    char location[];
};

static _Noreturn void fail(const char *at, const char *operation, const char *message) {
    fprintf(stderr, "%s: runtime error: std:io %s: %s\n", at, operation, message);
    exit(1);
}

static _Noreturn void file_fail(const char *at, const char *operation, int code) {
    char message[256];
#ifdef _WIN32
    strerror_s(message, sizeof(message), code);
#else
    if (strerror_r(code, message, sizeof(message))) {
        snprintf(message, sizeof(message), "native I/O error %d", code);
    }
#endif
    fail(at, operation, message);
}

static PaperIoStream *stream_new(enum StreamKind kind, const char *at) {
    PaperIoStream *stream = calloc(1, sizeof(*stream));
    if (!stream) fail(at, "stream", "out of memory");
    stream->kind = kind;
    atomic_init(&stream->references, 1);
    atomic_init(&stream->busy, false);
    return stream;
}

static void acquire(PaperIoStream *stream, const char *at) {
    bool idle = false;
    if (!atomic_compare_exchange_strong_explicit(&stream->busy, &idle, true,
                                                 memory_order_acquire, memory_order_relaxed)) {
        fail(at, "stream", "a pipe is using this stream");
    }
}

static void release(PaperIoStream *stream) {
    atomic_store_explicit(&stream->busy, false, memory_order_release);
}

static void readable(PaperIoStream *stream, const char *at) {
    if (stream->closed || (stream->kind == IO_FILE_WRITE || stream->kind == IO_PIPE_WRITE) ||
        (stream->kind == IO_BACKEND && !stream->backend.custom.ops->read)) fail(at, "read", "stream is not readable");
}

static void writable(PaperIoStream *stream, const char *at) {
    if (stream->closed || stream->ended || (stream->kind == IO_FILE_READ || stream->kind == IO_PIPE_READ) ||
        (stream->kind == IO_BACKEND && !stream->backend.custom.ops->write)) fail(at, "write", "stream is not writable");
}

PaperIoStream *paper_io_backend(const PaperIoBackend *ops, void *state, const char *at) {
    PaperIoStream *stream = stream_new(IO_BACKEND, at);
    stream->backend.custom.ops = ops;
    stream->backend.custom.state = state;
    return stream;
}

void paper_io_use_backend(PaperIoStream *stream, const PaperIoBackend *ops,
                          void (*use)(void *state, void *context, const char *at),
                          void *context, const char *at) {
    acquire(stream, at);
    if (stream->closed || stream->kind != IO_BACKEND || stream->backend.custom.ops != ops)
        fail(at, "stream", "expected an open stream of the required protocol");
    use(stream->backend.custom.state, context, at);
    release(stream);
}

PaperIoStream *paper_io_memory(char *data, size_t length, const char *at) {
    PaperIoStream *stream = stream_new(IO_MEMORY, at);
    stream->backend.memory = (IoMemory){.data = data, .length = length, .capacity = length};
    return stream;
}

static PaperIoStream *open_stream(const char *path, bool writing, bool recover, const char *at) {
    int flags = writing ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY;
#ifdef _WIN32
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!length && !recover) fail(at, "open", "expected a valid UTF-8 path");
    int fd = -1;
    int error = EINVAL;
    if (length) {
        wchar_t *wide = malloc((size_t)length * sizeof(*wide));
        if (!wide) fail(at, "open", "out of memory");
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, length)) {
            fd = _wopen(wide, flags | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
            error = errno;
        }
        free(wide);
    }
#else
    int fd;
    do fd = open(path, flags | O_CLOEXEC | (recover ? O_NONBLOCK : 0), 0666);
    while (fd < 0 && errno == EINTR);
    int error = errno;
#endif
    if (recover && fd >= 0) {
#ifdef _WIN32
        struct _stat64 info;
        int inspected = _fstat64(fd, &info);
        bool regular = inspected == 0 && (info.st_mode & _S_IFMT) == _S_IFREG;
#else
        struct stat info;
        int inspected = fstat(fd, &info);
        bool regular = inspected == 0 && S_ISREG(info.st_mode);
#endif
        if (!regular) {
            file_close(fd);
            fd = -1;
            error = EINVAL;
        }
    }
    if (fd < 0 && !recover) file_fail(at, "open", error);
    PaperIoStream *stream = stream_new(writing ? IO_FILE_WRITE : IO_FILE_READ, at);
    stream->backend.file = fd;
    stream->closed = fd < 0;
    return stream;
}

PaperIoStream *paper_io_open(const char *path, bool writing, const char *at) {
    return open_stream(path, writing, false, at);
}

PaperIoStream *paper_io_open_read_async(const char *path, const char *at) {
    return open_stream(path, false, true, at);
}

bool paper_io_is_open(PaperIoStream *stream, const char *at) {
    acquire(stream, at);
    bool open = !stream->closed;
    release(stream);
    return open;
}

PaperIoStream *paper_io_socket(PaperSocket *socket, const char *at) {
    PaperIoStream *stream = stream_new(IO_SOCKET, at);
    paper_net_retain(socket);
    stream->backend.socket = socket;
    return stream;
}

PaperIoStream *paper_io_child_pipe(intptr_t end, bool writing, const char *at) {
    PaperIoStream *stream = stream_new(writing ? IO_PIPE_WRITE : IO_PIPE_READ, at);
    stream->backend.pipe = end;
    return stream;
}

static int close_pipe(PaperIoStream *stream) {
    intptr_t end = stream->backend.pipe;
    stream->backend.pipe = -1;
    if (end == -1) return 0;
#ifdef _WIN32
    return CloseHandle((HANDLE)end) ? 0 : EIO;
#else
    return close((int)end) ? errno : 0;
#endif
}

void paper_io_retain(PaperIoStream *stream) {
    atomic_fetch_add_explicit(&stream->references, 1, memory_order_relaxed);
}

static int close_backend(PaperIoStream *stream) {
    if (stream->closed) return 0;
    stream->closed = true;
    if (stream->kind == IO_MEMORY) {
        free(stream->backend.memory.data);
        stream->backend.memory = (IoMemory){0};
    } else if (stream->kind == IO_SOCKET) {
        paper_net_release(stream->backend.socket);
    } else if (stream->kind == IO_BACKEND) {
        stream->backend.custom.ops->drop(stream->backend.custom.state);
    } else if (stream->kind == IO_PIPE_READ || stream->kind == IO_PIPE_WRITE) {
        return close_pipe(stream);
    } else if (stream->backend.file >= 0) {
        int fd = stream->backend.file;
        stream->backend.file = -1;
        if (file_close(fd)) return errno;
    }
    return 0;
}

void paper_io_release(PaperIoStream *stream) {
    if (atomic_fetch_sub_explicit(&stream->references, 1, memory_order_acq_rel) != 1) return;
    close_backend(stream);
    free(stream);
}

#ifdef _WIN32
static size_t read_child(intptr_t end, char *data, size_t limit, const char *at) {
    DWORD count;
    if (ReadFile((HANDLE)end, data, (DWORD)limit, &count, NULL)) return count;
    DWORD error = GetLastError();
    if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) return 0;
    file_fail(at, "read child pipe", EIO);
}

static size_t write_child(intptr_t end, const char *data, unsigned chunk, const char *at) {
    DWORD count;
    if (WriteFile((HANDLE)end, data, chunk, &count, NULL)) return count;
    DWORD error = GetLastError();
    file_fail(at, "write child pipe", error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA ? EPIPE : EIO);
}
#else
static size_t read_child(intptr_t end, char *data, size_t limit, const char *at) {
    ssize_t count;
    do count = read((int)end, data, limit);
    while (count < 0 && errno == EINTR);
    if (count < 0) file_fail(at, "read child pipe", errno);
    return (size_t)count;
}

static size_t write_child(intptr_t end, const char *data, unsigned chunk, const char *at) {
    // Limit SIGPIPE suppression to this write and preserve any preexisting pending signal.
    sigset_t blocked, previous, pending;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    int error = pthread_sigmask(SIG_BLOCK, &blocked, &previous);
    if (error) file_fail(at, "mask SIGPIPE", error);
    if (sigpending(&pending)) file_fail(at, "inspect SIGPIPE", errno);
    ssize_t count;
    do count = write((int)end, data, chunk);
    while (count < 0 && errno == EINTR);
    int code = errno;
    if (count < 0 && code == EPIPE && !sigismember(&pending, SIGPIPE)) {
        while (sigtimedwait(&blocked, NULL, &(struct timespec){0}) < 0 && errno == EINTR) {}
    }
    error = pthread_sigmask(SIG_SETMASK, &previous, NULL);
    if (error) file_fail(at, "restore SIGPIPE mask", error);
    if (count < 0) file_fail(at, "write child pipe", code);
    return (size_t)count;
}
#endif

static size_t read_chunk(PaperIoStream *stream, char *data, size_t limit, const char *at) {
    if (stream->kind == IO_BACKEND)
        return stream->backend.custom.ops->read(stream->backend.custom.state, data, limit, at);
    if (stream->kind == IO_PIPE_READ) return read_child(stream->backend.pipe, data, limit, at);
    if (stream->kind == IO_SOCKET) return paper_net_read(stream->backend.socket, data, limit, at);
    if (stream->kind == IO_MEMORY) {
        IoMemory *memory = &stream->backend.memory;
        size_t count = memory->length < limit ? memory->length : limit;
        if (count) memcpy(data, memory->data + memory->start, count);
        memory->length -= count;
        memory->start = memory->length ? memory->start + count : 0;
        return count;
    }
    int count;
    do count = (int)file_read(stream->backend.file, data, (unsigned)limit);
    while (count < 0 && errno == EINTR);
    if (count < 0) file_fail(at, "read", errno);
    return (size_t)count;
}

static void append(IoMemory *memory, const char *data, size_t size, const char *at) {
    if (!size) return;
    if (size > SIZE_MAX - memory->length) fail(at, "write", "buffer size overflow");
    size_t next = memory->length + size;
    if (next > memory->capacity - memory->start) {
        if (memory->length && memory->start) memmove(memory->data, memory->data + memory->start, memory->length);
        memory->start = 0;
        if (next > memory->capacity) {
            size_t capacity = memory->capacity <= SIZE_MAX / 2 ? memory->capacity * 2 : next;
            if (capacity < next) capacity = next;
            char *larger = realloc(memory->data, capacity);
            if (!larger) fail(at, "write", "out of memory");
            memory->data = larger;
            memory->capacity = capacity;
        }
    }
    memcpy(memory->data + memory->start + memory->length, data, size);
    memory->length = next;
}

static void write_chunk(PaperIoStream *stream, const char *data, size_t length, const char *at) {
    if (stream->kind == IO_BACKEND) {
        stream->backend.custom.ops->write(stream->backend.custom.state, data, length, at);
        return;
    }
    if (stream->kind == IO_SOCKET) {
        paper_net_write(stream->backend.socket, data, length, at);
        return;
    }
    if (stream->kind == IO_MEMORY) {
        append(&stream->backend.memory, data, length, at);
        return;
    }
    while (length) {
        unsigned chunk = length > INT_MAX ? INT_MAX : (unsigned)length;
        int count = stream->kind == IO_PIPE_WRITE
            ? (int)write_child(stream->backend.pipe, data, chunk, at)
            : (int)file_write(stream->backend.file, data, chunk);
        if (count < 0) {
            if (errno == EINTR) continue;
            file_fail(at, "write", errno);
        }
        if (!count) fail(at, "write", "stream made no progress");
        data += count;
        length -= (size_t)count;
    }
}

static void end_writes(PaperIoStream *stream, const char *at) {
    if (stream->ended) return;
    writable(stream, at);
    stream->ended = true;
    if (stream->kind == IO_BACKEND) stream->backend.custom.ops->end(stream->backend.custom.state, at);
    else if (stream->kind == IO_SOCKET) paper_net_shutdown(stream->backend.socket, at);
    else if (stream->kind == IO_PIPE_WRITE) {
        int error = close_pipe(stream);
        if (error) file_fail(at, "end", error);
    } else if (stream->kind == IO_FILE_WRITE) {
        int fd = stream->backend.file;
        stream->backend.file = -1;
        if (file_close(fd)) file_fail(at, "end", errno);
    }
}

size_t paper_io_read(PaperIoStream *stream, char *data, size_t limit, const char *at) {
    acquire(stream, at);
    readable(stream, at);
    size_t count = read_chunk(stream, data, limit, at);
    release(stream);
    return count;
}

void paper_io_read_acquire(PaperIoStream *stream, const char *at) {
    acquire(stream, at);
    readable(stream, at);
    paper_io_retain(stream);
}

size_t paper_io_read_acquired(PaperIoStream *stream, char *data, size_t limit, const char *at) {
    return read_chunk(stream, data, limit, at);
}

void paper_io_read_release(PaperIoStream *stream) {
    release(stream);
    paper_io_release(stream);
}

void paper_io_write(PaperIoStream *stream, const char *data, size_t length, const char *at) {
    acquire(stream, at);
    writable(stream, at);
    write_chunk(stream, data, length, at);
    release(stream);
}

void paper_io_end(PaperIoStream *stream, const char *at) {
    acquire(stream, at);
    end_writes(stream, at);
    release(stream);
}

void paper_io_close(PaperIoStream *stream, const char *at) {
    acquire(stream, at);
    int error = close_backend(stream);
    release(stream);
    if (error) file_fail(at, "close", error);
}

PaperIoPipe *paper_io_pipe(PaperIoStream *source, PaperIoStream *sink, size_t chunk, const char *at) {
    if (source == sink) fail(at, "pipe", "source and sink are the same stream");
    acquire(source, at);
    acquire(sink, at);
    readable(source, at);
    writable(sink, at);
    size_t length = strlen(at) + 1;
    PaperIoPipe *job = calloc(1, sizeof(*job) + length);
    if (!job) fail(at, "pipe", "out of memory");
    paper_io_retain(source);
    paper_io_retain(sink);
    job->source = source;
    job->sink = sink;
    job->chunk = chunk;
    atomic_init(&job->cancelled, false);
    memcpy(job->location, at, length);
    return job;
}

void paper_io_pipe_run(void *opaque) {
    PaperIoPipe *job = opaque;
    char *data = malloc(job->chunk);
    if (!data) fail(job->location, "pipe", "out of memory");
    while (!atomic_load_explicit(&job->cancelled, memory_order_acquire)) {
        size_t count = read_chunk(job->source, data, job->chunk, job->location);
        if (!count) {
            if (!atomic_load_explicit(&job->cancelled, memory_order_acquire)) end_writes(job->sink, job->location);
            break;
        }
        if (count > UINT64_MAX - job->count) fail(job->location, "pipe", "byte count exceeds u64");
        // Finish the entire write before reusing the buffer for another read.
        write_chunk(job->sink, data, count, job->location);
        job->count += count;
    }
    free(data);
}

void paper_io_pipe_cancel(void *opaque) {
    PaperIoPipe *job = opaque;
    atomic_store_explicit(&job->cancelled, true, memory_order_release);
}

uint64_t paper_io_pipe_count(const PaperIoPipe *job) { return job->count; }

void paper_io_pipe_free(void *opaque) {
    PaperIoPipe *job = opaque;
    release(job->source);
    release(job->sink);
    paper_io_release(job->source);
    paper_io_release(job->sink);
    free(job);
}
