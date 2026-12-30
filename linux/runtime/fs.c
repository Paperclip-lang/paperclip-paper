#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif
#include "fs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#include <wchar.h>
typedef wchar_t Path;
#define path_length wcslen
#define path_copy wcscpy
#define path_separator L'\\'
#define path_open(path, flags, mode) _wopen(path, (flags) | _O_BINARY | _O_NOINHERIT, _S_IREAD | ((mode) & 0222 ? _S_IWRITE : 0))
#define fd_read _read
#define fd_write _write
#define fd_close _close
#define path_mkdir(path, mode) ((void)(mode), _wmkdir(path))
#define path_rmdir _wrmdir
#define path_unlink _wunlink
#else
#include <dirent.h>
#include <unistd.h>
typedef char Path;
#define path_length strlen
#define path_copy strcpy
#define path_separator '/'
#define path_open(path, flags, mode) open(path, (flags) | O_CLOEXEC, mode)
#define fd_read read
#define fd_write write
#define fd_close close
#define path_mkdir mkdir
#define path_rmdir rmdir
#define path_unlink unlink
#endif

const char *paper_fs_operation(enum PaperFsOperation op) {
    static const char *names[] = {
        "", "open", "write", "append", "access", "access",
        "mkdir", "rmdir", "rm", "scandir", "stat", "lstat",
        "rename", "copyfile", "unlink", "truncate", "realpath",
        "mkdtemp", "link", "readlink", "symlink"
    };
    return names[op];
}

const char *paper_fs_code(int error) {
    switch (error) {
    case ENOENT: return "ENOENT";
    case ENOTDIR: return "ENOTDIR";
    case EISDIR: return "EISDIR";
    case EEXIST: return "EEXIST";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case ENOTEMPTY: return "ENOTEMPTY";
    case EINVAL: return "EINVAL";
    case EIO: return "EIO";
    case ENOSPC: return "ENOSPC";
    case EROFS: return "EROFS";
    case EXDEV: return "EXDEV";
    case ENOMEM: return "ENOMEM";
    case EFBIG: return "EFBIG";
    case ELOOP: return "ELOOP";
    case EBUSY: return "EBUSY";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case ENOTSUP: return "ENOTSUP";
    default: return "UNKNOWN";
    }
}

static void *resize(void *memory, size_t count, size_t size) {
    if (count > SIZE_MAX / size) {
        errno = ENOMEM;
        return NULL;
    }
    void *result = realloc(memory, (count ? count : 1) * size);
    if (!result) errno = ENOMEM;
    return result;
}

#ifndef _WIN32
static char *duplicate(const char *text) {
    size_t length = strlen(text) + 1;
    char *result = resize(NULL, length, 1);
    if (result) memcpy(result, text, length);
    return result;
}

#endif

#ifdef _WIN32
static int windows_error(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE: return ENOENT;
    case ERROR_ACCESS_DENIED: return EACCES;
    case ERROR_PRIVILEGE_NOT_HELD: return EPERM;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return EEXIST;
    case ERROR_DIRECTORY: return ENOTDIR;
    case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
    case ERROR_DISK_FULL: return ENOSPC;
    case ERROR_NOT_SAME_DEVICE: return EXDEV;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return EBUSY;
    case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG;
    case ERROR_INVALID_NAME: case ERROR_INVALID_PARAMETER: case ERROR_NO_UNICODE_TRANSLATION: return EINVAL;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return ENOMEM;
    case ERROR_NOT_SUPPORTED: case ERROR_INVALID_FUNCTION: return ENOTSUP;
    default: return EIO;
    }
}

static int win_failed(void) {
    errno = windows_error(GetLastError());
    return -1;
}

static Path *native_path(const char *text) {
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!length) {
        win_failed();
        return NULL;
    }
    Path *result = resize(NULL, length, sizeof(*result));
    if (result) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, result, length);
    return result;
}

static char *utf8_path(const Path *path) {
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, NULL, 0, NULL, NULL);
    if (!length) {
        win_failed();
        return NULL;
    }
    char *result = resize(NULL, length, 1);
    if (result) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, result, length, NULL, NULL);
    return result;
}

static double milliseconds(FILETIME time) {
    uint64_t ticks = ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
    const uint64_t epoch = UINT64_C(116444736000000000);
    if (ticks >= epoch) return (double)(ticks - epoch) / 10000;
    return -(double)(epoch - ticks) / 10000;
}

static int path_stats(const Path *path, bool follow, PaperFsStats *stats) {
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, flags, NULL);
    if (file == INVALID_HANDLE_VALUE) return win_failed();
    BY_HANDLE_FILE_INFORMATION info;
    FILE_BASIC_INFO basic;
    FILE_ATTRIBUTE_TAG_INFO tag;
    bool ok = GetFileInformationByHandle(file, &info) &&
              GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) &&
              GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag));
    DWORD error = GetLastError();
    CloseHandle(file);
    if (!ok) {
        errno = windows_error(error);
        return -1;
    }
    stats->size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    stats->atimeMs = milliseconds(info.ftLastAccessTime);
    stats->mtimeMs = milliseconds(info.ftLastWriteTime);
    ULARGE_INTEGER changed = {.QuadPart = (uint64_t)basic.ChangeTime.QuadPart};
    stats->ctimeMs = milliseconds((FILETIME){changed.LowPart, changed.HighPart});
    stats->isSymbolicLink = !follow && (tag.ReparseTag == IO_REPARSE_TAG_SYMLINK || tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT);
    stats->isDirectory = !stats->isSymbolicLink && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    stats->isFile = !stats->isSymbolicLink && !stats->isDirectory;
    stats->mode = (stats->isDirectory ? 0040000 : stats->isSymbolicLink ? 0120000 : 0100000) |
                  ((info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666);
    if (stats->isDirectory) stats->mode |= 0111;
    return 0;
}

static int path_rename(const Path *path, const Path *other) {
    return MoveFileExW(path, other, MOVEFILE_REPLACE_EXISTING) ? 0 : win_failed();
}

static int path_link(const Path *path, const Path *other) {
    return CreateHardLinkW(other, path, NULL) ? 0 : win_failed();
}

static int path_symlink(const Path *path, const Path *other, const char *type) {
    DWORD flags = type && !strcmp(type, "dir") ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
    if (CreateSymbolicLinkW(other, path, flags | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) return 0;
    if (GetLastError() == ERROR_INVALID_PARAMETER && CreateSymbolicLinkW(other, path, flags)) return 0;
    return win_failed();
}

static int path_access(const Path *path, int mask) {
    // The Windows CRT checks existence and read-only attributes. X_OK
    // has no additional meaning on Windows, matching Node.
    return _waccess(path, mask & 6);
}

static int path_truncate(const Path *path, uint64_t length) {
    int file = path_open(path, O_WRONLY, 0);
    if (file < 0) return -1;
    int error = _chsize_s(file, (int64_t)length);
    int status = fd_close(file);
    if (error) {
        errno = error;
        return -1;
    }
    return status;
}

static char *path_realpath(const Path *path) {
    HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        win_failed();
        return NULL;
    }
    DWORD size = GetFinalPathNameByHandleW(file, NULL, 0, FILE_NAME_NORMALIZED);
    Path *resolved = size ? resize(NULL, size, sizeof(*resolved)) : NULL;
    DWORD length = resolved ? GetFinalPathNameByHandleW(file, resolved, size, FILE_NAME_NORMALIZED) : 0;
    DWORD error = GetLastError();
    CloseHandle(file);
    char *result = NULL;
    if (length && length < size) {
        const Path *display = resolved;
        if (!wcsncmp(display, L"\\\\?\\UNC\\", 8)) {
            resolved[6] = L'\\';
            display = resolved + 6;
        } else if (!wcsncmp(display, L"\\\\?\\", 4)) display += 4;
        result = utf8_path(display);
    } else errno = size && !resolved ? ENOMEM : windows_error(error);
    free(resolved);
    return result;
}

// The standard reparse point header is followed by offsets into its UTF-16
// name buffer. A mount point has no Flags member.
static char *path_readlink(const Path *path) {
    HANDLE file = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        win_failed();
        return NULL;
    }
    unsigned char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    DWORD size = 0;
    BOOL ok = DeviceIoControl(file, FSCTL_GET_REPARSE_POINT, NULL, 0, data, sizeof(data), &size, NULL);
    DWORD error = GetLastError();
    CloseHandle(file);
    if (!ok) {
        errno = error == ERROR_NOT_A_REPARSE_POINT ? EINVAL : windows_error(error);
        return NULL;
    }
    uint32_t tag;
    uint16_t names[4];
    if (size < 16) { errno = EINVAL; return NULL; }
    memcpy(&tag, data, sizeof(tag));
    memcpy(names, data + 8, sizeof(names));
    if (tag != IO_REPARSE_TAG_SYMLINK && tag != IO_REPARSE_TAG_MOUNT_POINT) { errno = EINVAL; return NULL; }
    size_t base = tag == IO_REPARSE_TAG_SYMLINK ? 20 : 16;
    size_t offset = names[3] ? names[2] : names[0];
    size_t length = names[3] ? names[3] : names[1];
    if (length % sizeof(Path) || base + offset + length > size) { errno = EINVAL; return NULL; }
    Path *name = resize(NULL, length / sizeof(Path) + 1, sizeof(Path));
    if (!name) return NULL;
    memcpy(name, data + base + offset, length);
    name[length / sizeof(Path)] = 0;
    const Path *display = name;
    if (!names[3] && !wcsncmp(name, L"\\??\\UNC\\", 8)) {
        name[6] = L'\\';
        display = name + 6;
    } else if (!names[3] && !wcsncmp(name, L"\\??\\", 4)) display += 4;
    char *result = utf8_path(display);
    free(name);
    return result;
}

#else
#define native_path duplicate
#define utf8_path duplicate
#define path_access access
#define path_rename rename
#define path_link link
#define path_realpath(path) realpath(path, NULL)

static int path_symlink(const Path *path, const Path *other, const char *type) {
    (void)type;
    return symlink(path, other);
}

static int path_stats(const Path *path, bool follow, PaperFsStats *stats) {
    struct stat info;
    if ((follow ? stat(path, &info) : lstat(path, &info)) != 0) return -1;
    stats->size = info.st_size;
    stats->atimeMs = (double)info.st_atim.tv_sec * 1000 + (double)info.st_atim.tv_nsec / 1000000;
    stats->mtimeMs = (double)info.st_mtim.tv_sec * 1000 + (double)info.st_mtim.tv_nsec / 1000000;
    stats->ctimeMs = (double)info.st_ctim.tv_sec * 1000 + (double)info.st_ctim.tv_nsec / 1000000;
    stats->mode = info.st_mode;
    stats->isFile = S_ISREG(info.st_mode);
    stats->isDirectory = S_ISDIR(info.st_mode);
    stats->isSymbolicLink = S_ISLNK(info.st_mode);
    return 0;
}

static int path_truncate(const Path *path, uint64_t length) {
    return truncate(path, (off_t)length);
}

static char *path_readlink(const Path *path) {
    size_t size = 256;
    for (;;) {
        char *name = resize(NULL, size + 1, 1);
        if (!name) return NULL;
        ssize_t length = readlink(path, name, size);
        if (length >= 0 && (size_t)length < size) {
            name[length] = 0;
            return name;
        }
        int error = errno;
        free(name);
        if (length < 0 || size > SIZE_MAX / 2) {
            errno = length < 0 ? error : ENAMETOOLONG;
            return NULL;
        }
        size *= 2;
    }
}
#endif

static bool separator(Path c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

#ifdef _WIN32
static Path *child_path(const Path *dir, const Path *name) {
    size_t length = path_length(dir);
    size_t name_length = path_length(name);
    if (name_length > SIZE_MAX - length - 2) { errno = ENAMETOOLONG; return NULL; }
    Path *path = resize(NULL, length + name_length + 2, sizeof(*path));
    if (!path) return NULL;
    path_copy(path, dir);
    if (length && !separator(path[length - 1])) path[length++] = path_separator;
    path_copy(path + length, name);
    return path;
}

#endif

typedef int (*DirectoryEntry)(const Path *, void *);

static int path_entries(const Path *path, DirectoryEntry visit, void *context) {
#ifdef _WIN32
    // FindFirstFile reports FILE_NOT_FOUND for an empty directory.
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) return win_failed();
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) { errno = ENOTDIR; return -1; }
    Path *pattern = child_path(path, L"*");
    if (!pattern) return -1;
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(pattern, &entry);
    DWORD error = GetLastError();
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) {
        if (error == ERROR_FILE_NOT_FOUND) return 0;
        errno = windows_error(error);
        return -1;
    }
    int status = 0;
    do {
        const Path *name = entry.cFileName;
        if (!wcscmp(name, L".") || !wcscmp(name, L"..")) continue;
        status = visit(name, context);
    } while (!status && FindNextFileW(search, &entry));
    error = GetLastError();
    int failure = errno;
    FindClose(search);
    if (status) { errno = failure; return -1; }
    if (error != ERROR_NO_MORE_FILES) { errno = windows_error(error); return -1; }
#else
    DIR *dir = opendir(path);
    if (!dir) return -1;
    int error = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { error = errno; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (visit(entry->d_name, context)) { error = errno; break; }
    }
    if (closedir(dir) && !error) error = errno;
    if (error) { errno = error; return -1; }
#endif
    return 0;
}

typedef struct {
    PaperFsJob *job;
    size_t capacity;
} NameList;

static int collect_name(const Path *name, void *context) {
    NameList *list = context;
    PaperFsJob *job = list->job;
    if (job->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        if (capacity < list->capacity) { errno = ENOMEM; return -1; }
        char **names = resize(job->names, capacity, sizeof(*names));
        if (!names) return -1;
        job->names = names;
        list->capacity = capacity;
    }
    char *utf8 = utf8_path(name);
    if (!utf8) return -1;
    job->names[job->count++] = utf8;
    return 0;
}

static int mkdir_parents(Path *path, uint32_t mode) {
    const size_t length = path_length(path);
    size_t first = 0;
#ifdef _WIN32
    if (length >= 2 && path[1] == ':') {
        first = 2;
        while (first < length && separator(path[first])) first++;
    }
    else if (length >= 2 && separator(path[0]) && separator(path[1])) {
        first = 2;
        for (int component = 0; component < 2; component++) {
            while (first < length && !separator(path[first])) first++;
            while (first < length && separator(path[first])) first++;
        }
    }
#endif
    for (size_t i = first; i <= length; i++) {
        if (i && separator(path[i - 1])) continue;
        if (!i || (i < length && !separator(path[i]))) continue;
        Path saved = path[i];
        path[i] = 0;
        int status = path_mkdir(path, mode);
        if (status && errno == EEXIST) {
            PaperFsStats stats;
            status = path_stats(path, true, &stats);
            if (!status && !stats.isDirectory) { errno = EEXIST; status = -1; }
        }
        path[i] = saved;
        if (status) return -1;
    }
    if (!length) { errno = ENOENT; return -1; }
    return 0;
}

#ifdef _WIN32
static int remove_tree(Path *path, bool recursive, bool force, unsigned depth);

typedef struct {
    const Path *path;
    bool force;
    unsigned depth;
} Removal;

static int remove_entry(const Path *name, void *context) {
    const Removal *removal = context;
    Path *path = child_path(removal->path, name);
    if (!path) return -1;
    int status = remove_tree(path, true, removal->force, removal->depth + 1);
    int error = errno;
    free(path);
    errno = error;
    return status;
}

static int remove_tree(Path *path, bool recursive, bool force, unsigned depth) {
    if (depth > 256) { errno = ELOOP; return -1; }
    size_t length = path_length(path);
    while (length && separator(path[length - 1])) path[--length] = 0;
    size_t leaf = length;
    while (leaf && !separator(path[leaf - 1])) leaf--;
    if (!leaf && length >= 2 && path[1] == ':') leaf = 2;
    size_t leaf_end = length;
    while (leaf_end > leaf && path[leaf_end - 1] == L' ') leaf_end--;
    if (leaf_end == leaf || (leaf_end == leaf + 1 && path[leaf] == L'.') ||
        (leaf_end == leaf + 2 && path[leaf] == L'.' && path[leaf + 1] == L'.')) {
        errno = EINVAL;
        return -1;
    }
    if (length > 2 && separator(path[0]) && separator(path[1])) {
        if (length > 3 && (path[2] == L'?' || path[2] == L'.') && separator(path[3])) {
            errno = EINVAL;
            return -1;
        }
        size_t separators = 0;
        for (size_t i = 2; i < length; i++) {
            if (separator(path[i]) && !separator(path[i - 1])) separators++;
        }
        if (separators < 2) { errno = EINVAL; return -1; }
    }
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        win_failed();
        return force && errno == ENOENT ? 0 : -1;
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return path_unlink(path);
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return path_rmdir(path);
    if (!recursive) { errno = EISDIR; return -1; }
    HANDLE directory = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (directory == INVALID_HANDLE_VALUE) return win_failed();
    FILE_ATTRIBUTE_TAG_INFO tag;
    if (!GetFileInformationByHandleEx(directory, FileAttributeTagInfo, &tag, sizeof(tag))) {
        DWORD error = GetLastError();
        CloseHandle(directory);
        errno = windows_error(error);
        return -1;
    }
    if (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        CloseHandle(directory);
        return path_rmdir(path);
    }
    Removal removal = {path, force, depth};
    int status = path_entries(path, remove_entry, &removal);
    int error = errno;
    CloseHandle(directory);
    if (status) { errno = error; return -1; }
    return path_rmdir(path);
}
#else
static int remove_at(int parent, const char *name, bool recursive, bool force, unsigned depth) {
    if (depth > 256) { errno = ELOOP; return -1; }
    struct stat info;
    if (fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW)) return force && errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(info.st_mode)) return unlinkat(parent, name, 0);
    if (!recursive) { errno = EISDIR; return -1; }
    int fd = openat(parent, name, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return -1;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    int error = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { error = errno; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (remove_at(fd, entry->d_name, true, force, depth + 1)) { error = errno; break; }
    }
    if (closedir(dir) && !error) error = errno;
    if (error) { errno = error; return -1; }
    return unlinkat(parent, name, AT_REMOVEDIR);
}

static int remove_tree(Path *path, bool recursive, bool force, unsigned depth) {
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') path[--length] = 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!*base || !strcmp(base, ".") || !strcmp(base, "..")) { errno = EINVAL; return -1; }
    return remove_at(AT_FDCWD, path, recursive, force, depth);
}
#endif

static int close_status(int file, int status) {
    int error = errno;
    if (fd_close(file) && !status) return -1;
    if (status) errno = error;
    return status;
}

static int read_file(PaperFsJob *job, const Path *path) {
    int file = path_open(path, O_RDONLY, 0);
    if (file < 0) return -1;
    size_t capacity = 0;
    unsigned char buffer[8192];
    int status = 0;
    for (;;) {
        int count = fd_read(file, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { status = -1; break; }
        if (!count) break;
        if ((size_t)count > SIZE_MAX - job->length) { errno = EFBIG; status = -1; break; }
        size_t needed = job->length + count;
        if (needed > capacity) {
            capacity = capacity > SIZE_MAX / 2 ? needed : capacity * 2;
            if (capacity < needed) capacity = needed;
            unsigned char *data = resize(job->data, capacity, 1);
            if (!data) { status = -1; break; }
            job->data = data;
        }
        memcpy(job->data + job->length, buffer, count);
        job->length = needed;
    }
    return close_status(file, status);
}

static int write_all(int file, const unsigned char *data, size_t length) {
    while (length) {
        unsigned chunk = length > INT_MAX ? INT_MAX : (unsigned)length;
        int count = fd_write(file, data, chunk);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -1;
        if (!count) { errno = EIO; return -1; }
        data += count;
        length -= count;
    }
    return 0;
}

static int write_file(PaperFsJob *job, const Path *path) {
    const char *flag = job->flag ? job->flag : (job->op == FS_APPEND ? "a" : "w");
    int flags = O_WRONLY | O_CREAT;
    if (!strcmp(flag, "w") || !strcmp(flag, "wx")) flags |= O_TRUNC;
    else if (!strcmp(flag, "a") || !strcmp(flag, "ax")) flags |= O_APPEND;
    else if (!strcmp(flag, "r+")) flags = O_RDWR;
    else { errno = EINVAL; return -1; }
    if (flag[1] == 'x') flags |= O_EXCL;
    int file = path_open(path, flags, job->mode);
    if (file < 0) return -1;
    return close_status(file, write_all(file, job->data, job->length));
}

static int copy_file(const Path *path, const Path *other, bool exclusive) {
#ifdef _WIN32
    return CopyFileW(path, other, exclusive) ? 0 : win_failed();
#else
    int source = path_open(path, O_RDONLY, 0);
    if (source < 0) return -1;
    struct stat from, to;
    if (fstat(source, &from)) return close_status(source, -1);
    if (!S_ISREG(from.st_mode)) {
        errno = S_ISDIR(from.st_mode) ? EISDIR : EINVAL;
        return close_status(source, -1);
    }
    int flags = O_WRONLY | O_CREAT | (exclusive ? O_EXCL : 0);
    int destination = path_open(other, flags, from.st_mode & 0777);
    if (destination < 0) return close_status(source, -1);
    int status = fstat(destination, &to);
    if (!status && from.st_dev == to.st_dev && from.st_ino == to.st_ino) {
        errno = EINVAL;
        status = -1;
    }
    if (!status) status = ftruncate(destination, 0);
    unsigned char buffer[16384];
    while (!status) {
        ssize_t count = fd_read(source, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (!count) break;
        status = count < 0 ? -1 : write_all(destination, buffer, count);
    }
    status = close_status(destination, status);
    return close_status(source, status);
#endif
}

static char *make_temp(const Path *prefix) {
#ifdef _WIN32
    // mkdir is the exclusive operation. Collisions can never claim an
    // existing directory. SystemFunction036 is the Windows random provider.
    typedef BOOLEAN (WINAPI *Random)(void *, ULONG);
    HMODULE library = LoadLibraryExW(L"advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Random random = library ? (Random)GetProcAddress(library, "SystemFunction036") : NULL;
    if (!random) {
        if (library) FreeLibrary(library);
        errno = EIO;
        return NULL;
    }
    size_t length = path_length(prefix);
    Path *name = resize(NULL, length + 7, sizeof(*name));
    char *result = NULL;
    if (name) {
        path_copy(name, prefix);
        for (unsigned attempt = 0; attempt < 128; attempt++) {
            unsigned char bytes[6];
            if (!random(bytes, sizeof(bytes))) { errno = EIO; break; }
            for (int i = 0; i < 6; i++) name[length + i] = L"0123456789abcdefghijklmnopqrstuvwxyz"[bytes[i] % 36];
            name[length + 6] = 0;
            if (!path_mkdir(name, 0700)) { result = utf8_path(name); break; }
            if (errno != EEXIST) break;
        }
    }
    int error = errno;
    free(name);
    FreeLibrary(library);
    errno = error;
    return result;
#else
    size_t length = strlen(prefix);
    char *name = resize(NULL, length + 7, 1);
    if (name) {
        memcpy(name, prefix, length);
        memcpy(name + length, "XXXXXX", 7);
        if (!mkdtemp(name)) {
            int error = errno;
            free(name);
            errno = error;
            return NULL;
        }
    }
    return name;
#endif
}

void paper_fs_run(PaperFsJob *job) {
    if (job->error) return;
    if (!job->path[0] || (job->other && !job->other[0])) { job->error = ENOENT; return; }
    if (job->encoding && strcmp(job->encoding, "utf8") && strcmp(job->encoding, "utf-8")) {
        job->error = EINVAL;
        return;
    }
    if (job->link_type && strcmp(job->link_type, "file") && strcmp(job->link_type, "dir")) {
        job->error = EINVAL;
        return;
    }
    Path *path = native_path(job->path);
    Path *other = path && job->other ? native_path(job->other) : NULL;
    int status = -1;
    if (!path || (job->other && !other)) goto done;

    switch (job->op) {
    case FS_READ: status = read_file(job, path); break;
    case FS_WRITE: case FS_APPEND: status = write_file(job, path); break;
    case FS_ACCESS: case FS_EXISTS:
        if (job->number > 7) errno = EINVAL;
        else status = path_access(path, job->number);
        break;
    case FS_MKDIR:
        status = job->recursive ? mkdir_parents(path, job->mode) : path_mkdir(path, job->mode);
        break;
    case FS_RMDIR: status = path_rmdir(path); break;
    case FS_RM: status = remove_tree(path, job->recursive, job->force, 0); break;
    case FS_READDIR: {
        NameList list = {job, 0};
        status = path_entries(path, collect_name, &list);
        break;
    }
    case FS_STAT: case FS_LSTAT: status = path_stats(path, job->op == FS_STAT, &job->stats); break;
    case FS_RENAME: status = path_rename(path, other); break;
    case FS_COPY:
        if (job->number > 1) errno = ENOTSUP;
        else status = copy_file(path, other, job->number == 1);
        break;
    case FS_UNLINK:
#ifdef _WIN32
        {
            DWORD attributes = GetFileAttributesW(path);
            if (attributes == INVALID_FILE_ATTRIBUTES) status = win_failed();
            else if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) status = path_rmdir(path);
                else errno = EISDIR;
            } else status = path_unlink(path);
            break;
        }
#else
        status = path_unlink(path);
        break;
#endif
    case FS_TRUNCATE:
        if (job->number > INT64_MAX) errno = EFBIG;
        else status = path_truncate(path, job->number);
        break;
    case FS_REALPATH: case FS_READLINK: case FS_MKDTEMP: {
        char *text;
        if (job->op == FS_REALPATH) text = path_realpath(path);
        else if (job->op == FS_READLINK) text = path_readlink(path);
        else text = make_temp(path);
        if (text) {
            job->data = (unsigned char *)text;
            job->length = strlen(text);
            status = 0;
        }
        break;
    }
    case FS_LINK: status = path_link(path, other); break;
    case FS_SYMLINK: status = path_symlink(path, other, job->link_type); break;
    }
done:
    if (status) job->error = errno ? errno : EIO;
    free(other);
    free(path);
}

void paper_fs_free(PaperFsJob *job) {
    free(job->path);
    free(job->other);
    free(job->encoding);
    free(job->flag);
    free(job->link_type);
    free(job->data);
    for (size_t i = 0; i < job->count; i++) free(job->names[i]);
    free(job->names);
    free(job);
}
