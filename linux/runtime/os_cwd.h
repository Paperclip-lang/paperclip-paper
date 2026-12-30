#ifndef PAPER_OS_CWD_H
#define PAPER_OS_CWD_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>

static inline char *paper_os_utf8(const wchar_t *text) {
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (!length) {
        errno = EILSEQ;
        return NULL;
    }
    char *result = malloc((size_t)length);
    if (!result) {
        errno = ENOMEM;
        return NULL;
    }
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, result, length, NULL, NULL)) {
        free(result);
        errno = EILSEQ;
        return NULL;
    }
    return result;
}

static inline char *paper_os_cwd(void) {
    for (;;) {
        DWORD size = GetCurrentDirectoryW(0, NULL);
        if (!size) {
            errno = EIO;
            return NULL;
        }
        if (SIZE_MAX / (size_t)size < sizeof(wchar_t)) {
            errno = ENOMEM;
            return NULL;
        }
        wchar_t *directory = malloc((size_t)size * sizeof(*directory));
        if (!directory) {
            errno = ENOMEM;
            return NULL;
        }
        DWORD length = GetCurrentDirectoryW(size, directory);
        if (!length) {
            free(directory);
            errno = EIO;
            return NULL;
        }
        if (length < size) {
            char *result = paper_os_utf8(directory);
            free(directory);
            return result;
        }
        free(directory);
    }
}
#else
#include <unistd.h>

static inline char *paper_os_cwd(void) {
    char *directory = NULL;
    size_t size = 256;
    for (;;) {
        char *larger = realloc(directory, size);
        if (!larger) {
            free(directory);
            errno = ENOMEM;
            return NULL;
        }
        directory = larger;
        if (getcwd(directory, size)) return directory;
        if (errno != ERANGE || size > SIZE_MAX / 2) {
            int error = errno;
            free(directory);
            errno = error;
            return NULL;
        }
        size *= 2;
    }
}
#endif
#endif
