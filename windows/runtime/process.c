#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "paper_process.h"
#include "os_cwd.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
static SRWLOCK environment_lock = SRWLOCK_INIT;
#else
#include <pthread.h>

// Hold this lock while copying values so readers can overlap Paper code
// that mutates the environment without retaining a libc-owned pointer.
static pthread_mutex_t environment_lock = PTHREAD_MUTEX_INITIALIZER;

void paper_process_environment_lock(void) { pthread_mutex_lock(&environment_lock); }
void paper_process_environment_unlock(void) { pthread_mutex_unlock(&environment_lock); }
#endif

static size_t saved_count;
static PaperProcessArg **saved_args;

static _Noreturn void fail(const char *at, const char *operation, const char *message) {
    fprintf(stderr, "%s: runtime error: process.%s: %s\n", at, operation, message);
    exit(1);
}

static void *allocate(size_t count, size_t stride, const char *at) {
    if (count > SIZE_MAX / stride) fail(at, "allocation", "size exceeds address space");
    void *result = malloc(count * stride);
    if (!result) fail(at, "allocation", "out of memory");
    return result;
}

void paper_process_init(int argc, PaperProcessArg **argv) {
    saved_count = argc > 0 ? (size_t)argc : 0;
    saved_args = argv;
}

size_t paper_process_arg_count(void) {
    return saved_count;
}

#ifdef _WIN32
static wchar_t *wide(const char *text, const char *operation, const char *at) {
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!length) fail(at, operation, "expected valid UTF-8");
    wchar_t *result = allocate((size_t)length, sizeof(wchar_t), at);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, result, length)) {
        fail(at, operation, "expected valid UTF-8");
    }
    return result;
}

static char *utf8(const wchar_t *text, const char *operation, const char *at) {
    char *result = paper_os_utf8(text);
    if (!result) fail(at, operation, strerror(errno));
    return result;
}
#else
static char *duplicate(const char *text, const char *at) {
    size_t size = strlen(text) + 1;
    return memcpy(allocate(size, 1, at), text, size);
}
#endif

char *paper_process_arg(size_t index, const char *at) {
#ifdef _WIN32
    return utf8(saved_args[index], "argv", at);
#else
    return duplicate(saved_args[index], at);
#endif
}

char *paper_process_cwd(const char *at) {
    char *directory = paper_os_cwd();
    if (!directory) fail(at, "cwd", strerror(errno));
    return directory;
}

void paper_process_chdir(const char *directory, const char *at) {
#ifdef _WIN32
    wchar_t *path = wide(directory, "chdir", at);
    int status = _wchdir(path);
    int error = errno;
    free(path);
    if (status) fail(at, "chdir", strerror(error));
#else
    if (chdir(directory)) fail(at, "chdir", strerror(errno));
#endif
}

#ifdef _WIN32
static char *get_wide_env(const wchar_t *key, const char *at) {
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        DWORD size = GetEnvironmentVariableW(key, NULL, 0);
        if (!size) {
            DWORD error = GetLastError();
            if (error == ERROR_ENVVAR_NOT_FOUND) return NULL;
            if (error == ERROR_SUCCESS) return utf8(L"", "env", at);
            fail(at, "env", "cannot read environment variable");
        }
        wchar_t *value = allocate(size, sizeof(*value), at);
        SetLastError(ERROR_SUCCESS);
        DWORD length = GetEnvironmentVariableW(key, value, size);
        DWORD error = GetLastError();
        if (length < size) {
            if (!length && error == ERROR_ENVVAR_NOT_FOUND) {
                free(value);
                return NULL;
            }
            if (!length && error != ERROR_SUCCESS) fail(at, "env", "cannot read environment variable");
            if (!length) value[0] = 0;
            char *result = utf8(value, "env", at);
            free(value);
            return result;
        }
        free(value);
    }
}
#endif

char *paper_process_getenv(const char *name, const char *at) {
#ifdef _WIN32
    wchar_t *key = wide(name, "env", at);
    AcquireSRWLockShared(&environment_lock);
    char *result = get_wide_env(key, at);
    ReleaseSRWLockShared(&environment_lock);
    free(key);
    return result;
#else
    paper_process_environment_lock();
    const char *value = getenv(name);
    char *result = value ? duplicate(value, at) : NULL;
    paper_process_environment_unlock();
    return result;
#endif
}

void paper_process_setenv(const char *name, const char *value, const char *at) {
#ifdef _WIN32
    wchar_t *key = wide(name, "env", at);
    wchar_t *data = value ? wide(value, "env", at) : NULL;
    // Keep the CRT environment used by _wsystem in sync. Empty values only
    // exist in the Win32 environment, so removing one also requires Win32.
    AcquireSRWLockExclusive(&environment_lock);
    errno_t status = _wputenv_s(key, data ? data : L"");
    if (status) fail(at, "env", strerror(status));
    if (!data) {
        if (!SetEnvironmentVariableW(key, NULL) && GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            fail(at, "env", "cannot remove environment variable");
        }
    } else if (!data[0] && !SetEnvironmentVariableW(key, data)) {
        fail(at, "env", "cannot set empty environment variable");
    }
    ReleaseSRWLockExclusive(&environment_lock);
    free(data);
    free(key);
#else
    paper_process_environment_lock();
    int status = value ? setenv(name, value, 1) : unsetenv(name);
    int error = errno;
    paper_process_environment_unlock();
    if (status) fail(at, "env", strerror(error));
#endif
}

int32_t paper_process_system(const char *command, const char *at) {
    fflush(NULL);
#ifdef _WIN32
    wchar_t *input = wide(command, "system", at);
    int status = _wsystem(input);
    free(input);
    return status;
#else
    (void)at;
    return system(command);
#endif
}

_Noreturn void paper_process_exit(int32_t code) {
    exit(code);
}
