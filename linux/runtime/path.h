#ifndef PAPER_PATH_H
#define PAPER_PATH_H

#include <stddef.h>

typedef struct {
    const char *data;
    size_t length;
} PaperPath;

enum PaperPathOperation {
    PATH_JOIN = 1, PATH_RESOLVE, PATH_NORMALIZE, PATH_RELATIVE,
    PATH_BASENAME, PATH_DIRNAME, PATH_EXTNAME
};

enum PaperPathFlavor { PATH_NATIVE, PATH_POSIX, PATH_WIN32 };

char *paper_path(enum PaperPathOperation op, enum PaperPathFlavor flavor,
                 size_t count, const PaperPath *args, size_t *length, const char *site);

#endif
