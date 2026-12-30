#ifndef PAPER_FS_H
#define PAPER_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum PaperFsOperation {
    FS_READ = 1, FS_WRITE, FS_APPEND, FS_EXISTS, FS_ACCESS,
    FS_MKDIR, FS_RMDIR, FS_RM, FS_READDIR, FS_STAT, FS_LSTAT,
    FS_RENAME, FS_COPY, FS_UNLINK, FS_TRUNCATE, FS_REALPATH,
    FS_MKDTEMP, FS_LINK, FS_READLINK, FS_SYMLINK
};

typedef struct {
    uint64_t size;
    double atimeMs, mtimeMs, ctimeMs;
    uint32_t mode;
    bool isFile, isDirectory, isSymbolicLink;
} PaperFsStats;

typedef struct {
    enum PaperFsOperation op;
    char *path, *other, *encoding, *flag, *link_type;
    unsigned char *data;
    size_t length;
    uint64_t number;
    uint32_t mode;
    int error;
    bool recursive, force;
    char **names;
    size_t count;
    PaperFsStats stats;
} PaperFsJob;

// A job owns ordinary C allocations. Only its worker touches it between
// submission and completion. Paper values are materialized by the executor.
void paper_fs_run(PaperFsJob *job);
void paper_fs_free(PaperFsJob *job);
const char *paper_fs_operation(enum PaperFsOperation op);
const char *paper_fs_code(int error);

#endif
