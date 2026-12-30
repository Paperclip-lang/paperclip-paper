#define _GNU_SOURCE
#include "json.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

enum { LIMIT_FILES = 256, LIMIT_TABLES = 33, TABLE_WIDTH = 16, LIMIT_ROWS = 1000000 };
typedef struct { char *path; unsigned char *data; size_t length; } Source;
typedef struct { int32_t *data; size_t rows; } Table;
static Source sources[LIMIT_FILES];
static int file_count;
static Table tables[LIMIT_TABLES];
static FILE *sections[2];
static int section;
static bool reporting, muted;

static void die(const char *message) {
    fprintf(stderr, "paper: %s\n", message);
    exit(1);
}

static void io_error(const char *name) {
    fprintf(stderr, "paper: %s: %s\n", name, strerror(errno));
    exit(1);
}

static Source *find_source(int32_t file) {
    if (file < 0 || file >= file_count) die("invalid source handle");
    return &sources[file];
}

void paper_diagnostic_start(int32_t file, int32_t position);

#ifdef _WIN32
static void windows_error(const char *action, DWORD error) {
    fprintf(stderr, "paper: %s (Windows error %lu)\n", action, (unsigned long)error);
    exit(1);
}

static char *utf8_from_wide(const wchar_t *text) {
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (!length) windows_error("cannot encode Windows path", GetLastError());
    char *result = malloc((size_t)length);
    if (!result) die("out of memory");
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, result, length, NULL, NULL)) {
        windows_error("cannot encode Windows path", GetLastError());
    }
    return result;
}

static wchar_t *wide_from_utf8(const char *text) {
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!length) return NULL;
    wchar_t *result = malloc((size_t)length * sizeof(*result));
    if (!result) die("out of memory");
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, result, length)) return result;
    free(result);
    return NULL;
}

static FILE *stream_from_handle(HANDLE handle, int flags, const char *mode) {
    int fd = _open_osfhandle((intptr_t)handle, flags | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        io_error("opening Windows file stream");
    }
    FILE *stream = _fdopen(fd, mode);
    if (!stream) {
        _close(fd);
        io_error("opening Windows file stream");
    }
    return stream;
}

static char *canonical_windows_path(HANDLE handle) {
    DWORD length = GetFinalPathNameByHandleW(handle, NULL, 0, FILE_NAME_NORMALIZED);
    if (!length) windows_error("cannot canonicalize source path", GetLastError());
    wchar_t *wide = malloc((size_t)length * sizeof(*wide));
    if (!wide) die("out of memory");
    DWORD written = GetFinalPathNameByHandleW(handle, wide, length, FILE_NAME_NORMALIZED);
    if (!written || written >= length) windows_error("cannot canonicalize source path", GetLastError());
    char *path = utf8_from_wide(wide);
    free(wide);
    // Keep an ordinary drive or UNC path for diagnostics and relative imports.
    if (!strncmp(path, "\\\\?\\UNC\\", 8)) {
        memmove(path + 2, path + 8, strlen(path + 8) + 1);
        path[0] = path[1] = '/';
    } else if (!strncmp(path, "\\\\?\\", 4)) {
        memmove(path, path + 4, strlen(path + 4) + 1);
    }
    for (char *byte = path; *byte; byte++) if (*byte == '\\') *byte = '/';
    return path;
}

static FILE *open_source(const char *name, char **path, int32_t importer, int32_t location, bool probe) {
    wchar_t *wide = wide_from_utf8(name);
    HANDLE handle = INVALID_HANDLE_VALUE;
    DWORD error = ERROR_NO_UNICODE_TRANSLATION;
    if (wide) {
        handle = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        error = GetLastError();
        free(wide);
    }
    if (handle == INVALID_HANDLE_VALUE) {
        if (probe && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_DIRECTORY)) return NULL;
        if (importer < 0) windows_error(name, error);
        paper_diagnostic_start(importer, location);
        fprintf(stderr, "cannot resolve source file '%s' (Windows error %lu)\n", name, (unsigned long)error);
        exit(1);
    }
    *path = canonical_windows_path(handle);
    return stream_from_handle(handle, _O_RDONLY, "rb");
}

static FILE *temporary_output(void) {
    wchar_t directory[MAX_PATH + 1], name[MAX_PATH + 1];
    DWORD length = GetTempPathW(MAX_PATH + 1, directory);
    if (!length || length > MAX_PATH) windows_error("cannot locate the temporary directory", GetLastError());
    if (!GetTempFileNameW(directory, L"ppr", 0, name)) windows_error("cannot create temporary output", GetLastError());
    HANDLE handle = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_DELETE, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        DeleteFileW(name);
        windows_error("cannot open temporary output", error);
    }
    return stream_from_handle(handle, _O_RDWR, "w+b");
}
#else
static FILE *open_source(const char *name, char **resolved, int32_t importer, int32_t location, bool probe) {
    char *path = realpath(name, NULL);
    if (!path) {
        const int error = errno;
        if (probe && (error == ENOENT || error == ENOTDIR)) return NULL;
        if (importer < 0) io_error(name);
        paper_diagnostic_start(importer, location);
        fprintf(stderr, "cannot resolve source file '%s': %s\n", name, strerror(error));
        exit(1);
    }
    FILE *file = fopen(path, "rb");
    if (!file) io_error(path);
    *resolved = path;
    return file;
}

static FILE *temporary_output(void) {
    FILE *file = tmpfile();
    if (!file) io_error("temporary compiler output");
    return file;
}
#endif

static int32_t take_source(FILE *file, char *path) {
    for (int i = 0; i < file_count; i++) {
        if (!strcmp(path, sources[i].path)) {
            if (fclose(file)) io_error(path);
            free(path);
            return i;
        }
    }
    if (file_count == LIMIT_FILES) die("too many source modules");
    if (fseek(file, 0, SEEK_END)) io_error(path);
    long length = ftell(file);
    if (length < 0 || length > 16 * 1024 * 1024) die("source exceeds 16 MiB");
    if (fseek(file, 0, SEEK_SET)) io_error(path);
    unsigned char *data = malloc((size_t)length + 1);
    if (!data) die("out of memory");
    if (fread(data, 1, (size_t)length, file) != (size_t)length) io_error(path);
    if (fclose(file)) io_error(path);
    sources[file_count] = (Source){path, data, (size_t)length};
    return file_count++;
}

static int32_t load(const char *name, int32_t importer, int32_t location, bool probe) {
    char *path;
    FILE *file = open_source(name, &path, importer, location, probe);
    return file ? take_source(file, path) : -1;
}

int32_t paper_open_root(void) {
#ifdef _WIN32
    DWORD length = GetEnvironmentVariableW(L"PAPER_BOOT_SOURCE", NULL, 0);
    if (!length) die("PAPER_BOOT_SOURCE must name the entry file");
    wchar_t *wide = malloc((size_t)length * sizeof(*wide));
    if (!wide) die("out of memory");
    DWORD written = GetEnvironmentVariableW(L"PAPER_BOOT_SOURCE", wide, length);
    if (!written || written >= length) die("cannot read PAPER_BOOT_SOURCE");
    char *path = utf8_from_wide(wide);
    free(wide);
    int32_t result = load(path, -1, 0, false);
    free(path);
    return result;
#else
    const char *path = getenv("PAPER_BOOT_SOURCE");
    if (!path || !*path) die("PAPER_BOOT_SOURCE must name the entry file");
    return load(path, -1, 0, false);
#endif
}

typedef struct {
    int32_t file, location;
    const char *specifier;
} Import;

static _Noreturn void import_error(Import import, const char *message) {
    paper_diagnostic_start(import.file, import.location);
    fprintf(stderr, "%s '%s'\n", message, import.specifier);
    exit(1);
}

static size_t directory_length(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? (size_t)(slash - path) + 1 : 0;
}

static size_t root_length(const char *path) {
#ifdef _WIN32
    if (path[0] && path[1] == ':') return 3;
    if (path[0] == '/' && path[1] == '/') {
        const char *host = strchr(path + 2, '/');
        const char *share = host ? strchr(host + 1, '/') : NULL;
        if (share) return (size_t)(share - path) + 1;
    }
#else
    (void)path;
#endif
    return 1;
}

static size_t parent_length(const char *path, size_t length) {
    if (length <= root_length(path)) return 0;
    while (--length && path[length - 1] != '/') {}
    return length;
}

static char *join_path(const char *directory, size_t length, const char *tail, const char *suffix) {
    const size_t tail_length = strlen(tail);
    char *joined = malloc(length + tail_length + strlen(suffix) + 1);
    if (!joined) die("out of memory");
    memcpy(joined, directory, length);
    memcpy(joined + length, tail, tail_length);
    strcpy(joined + length + tail_length, suffix);
    return joined;
}

static bool source_suffix(const char *name) {
    size_t length = strlen(name);
    return length >= 6 && !strcmp(name + length - 6, ".paper");
}

static int32_t find_module(const char *directory, size_t length, const char *entry, Import import, bool probe) {
    char *candidate = join_path(directory, length, entry, source_suffix(entry) ? "" : ".paper");
    int32_t result = load(candidate, import.file, import.location, probe);
    free(candidate);
    return result;
}

static FILE *find_manifest(const char *directory, size_t length, char **canonical, Import import) {
    char *candidate = join_path(directory, length, "paperclip.json", "");
    FILE *file = open_source(candidate, canonical, import.file, import.location, true);
    free(candidate);
    return file;
}

static bool safe_components(const char *path) {
    for (const char *component = path;;) {
        size_t length = strcspn(component, "/");
        if (!length || component[length - 1] == '.') return false;
        for (size_t i = 0; i < length; i++) {
            unsigned char ch = (unsigned char)component[i];
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')) return false;
        }
        if (!component[length]) return true;
        component += length + 1;
    }
}

static PaperSequence *manifest_text(const char *data, size_t length) {
    PaperSequence *text = paper_sequence_new(NULL, length, 1, "paperclip.json");
    text->length = length;
    paper_buffer_write(text->buffer, NULL, 0, data, length, "paperclip.json");
    return text;
}

static void drop_text(PaperSequence *text) {
    paper_buffer_release(text->buffer, NULL, "paperclip.json");
    paper_domain_free(text);
}

static void drop_json(JsonValue *value) {
    drop_text(value->text);
    paper_domain_free(value);
}

static JsonValue *manifest_field(JsonValue *value, const char *name) {
    PaperSequence *key = manifest_text(name, strlen(name));
    JsonValue *field = paper_json_get(value, key, NULL, "paperclip.json");
    drop_text(key);
    return field;
}

static char *package_entry(FILE *file, const char *subpath, Import import) {
    if (fseek(file, 0, SEEK_END)) import_error(import, "cannot read package manifest for");
    long length = ftell(file);
    if (length < 0 || length > 1024 * 1024 || fseek(file, 0, SEEK_SET))
        import_error(import, "invalid package manifest size for");
    char *data = malloc((size_t)length + 1);
    if (!data) die("out of memory");
    if (fread(data, 1, (size_t)length, file) != (size_t)length || fclose(file))
        import_error(import, "cannot read package manifest for");
    PaperSequence *text = manifest_text(data, (size_t)length);
    free(data);
    JsonParseResult *parsed = paper_json_parse(text, NULL, "paperclip.json");
    drop_text(text);
    if (!parsed->ok || paper_json_kind(parsed->value, "paperclip.json") != JSON_OBJECT)
        import_error(import, "invalid package manifest for");

    JsonValue *exports = manifest_field(parsed->value, "exports");
    int kind = paper_json_kind(exports, "paperclip.json");
    JsonValue *entry;
    const char *fallback = NULL;
    if (kind == JSON_OBJECT) {
        char *key = subpath ? join_path("./", 2, subpath, "") : NULL;
        entry = manifest_field(exports, key ? key : ".");
        free(key);
        if (paper_json_kind(entry, "paperclip.json") == JSON_NULL) import_error(import, "package does not export");
    } else if (kind == JSON_NULL) {
        entry = manifest_field(parsed->value, "main");
        if (subpath || paper_json_kind(entry, "paperclip.json") == JSON_NULL)
            fallback = subpath ? subpath : "index.paper";
    } else import_error(import, "invalid package exports for");

    char *result;
    if (fallback) result = join_path("./", 2, fallback, "");
    else {
        if (paper_json_kind(entry, "paperclip.json") != JSON_STRING) import_error(import, "invalid package entry for");
        PaperSequence *decoded = paper_json_as_string(entry, NULL, "paperclip.json");
        result = malloc((size_t)decoded->length + 1);
        if (!result) die("out of memory");
        paper_buffer_read(decoded->buffer, NULL, 0, result, decoded->length, "paperclip.json");
        if (memchr(result, 0, decoded->length)) import_error(import, "invalid package entry for");
        result[decoded->length] = 0;
        drop_text(decoded);
    }
    drop_json(entry);
    drop_json(exports);
    drop_json(parsed->value);
    drop_text(parsed->message);
    paper_domain_free(parsed);
    if (strncmp(result, "./", 2) || !safe_components(result + 2)) import_error(import, "invalid package entry for");
    return result;
}

static int32_t find_package(const char *directory, size_t length, const char *subpath, Import import) {
    char *modules = join_path(directory, length, "paper_modules/", "");
    size_t spec_length = subpath ? (size_t)(subpath - import.specifier) - 1 : strlen(import.specifier);
    char *name = join_path(import.specifier, spec_length, "/", "");
    char *package = join_path(modules, strlen(modules), name, "");
    free(name);
    char *canonical;
    FILE *manifest = find_manifest(package, strlen(package), &canonical, import);
    int32_t result;
    if (manifest) {
        char *entry = package_entry(manifest, subpath, import);
        char *candidate = join_path(package, strlen(package), entry, source_suffix(entry) ? "" : ".paper");
        char *source;
        FILE *file = open_source(candidate, &source, import.file, import.location, false);
        if (strncmp(source, canonical, directory_length(canonical)))
            import_error(import, "package entry escapes its package directory for");
        result = take_source(file, source);
        free(candidate);
        free(entry);
        free(canonical);
    } else {
        result = find_module(modules, strlen(modules), import.specifier, import, true);
        if (result < 0 && !subpath) result = find_module(package, strlen(package), "index", import, true);
    }
    free(package);
    free(modules);
    return result;
}

static int32_t resolve_bare(const char *path, size_t directory, Import import) {
    const char *name = import.specifier;
    const char *subpath = strchr(name, '/');
    if (name[0] == '@') {
        if (!subpath) import_error(import, "invalid scoped Paper module");
        subpath = strchr(subpath + 1, '/');
    }
    if (!safe_components(name + (name[0] == '@'))) import_error(import, "invalid Paper module specifier");
    if (subpath) subpath++;

    int32_t found = find_module(path, directory, name, import, true);
    if (found >= 0) return found;
    bool project_found = false;
    for (size_t current = directory; current; current = parent_length(path, current)) {
        char *canonical;
        FILE *manifest = find_manifest(path, current, &canonical, import);
        if (manifest) {
            project_found = true;
            fclose(manifest);
            free(canonical);
            if (current != directory) {
                found = find_module(path, current, name, import, true);
                if (found >= 0) return found;
            }
            break;
        }
    }
    if (!project_found) {
        const char *entry = sources[0].path;
        size_t entry_directory = directory_length(entry);
        if (entry_directory != directory || strncmp(entry, path, directory)) {
            found = find_module(entry, entry_directory, name, import, true);
            if (found >= 0) return found;
        }
    }
    for (size_t current = directory; current; current = parent_length(path, current)) {
        found = find_package(path, current, subpath, import);
        if (found >= 0) return found;
    }
    import_error(import, "cannot resolve Paper module");
}

int32_t paper_open_import(int32_t file, int32_t start, int32_t end) {
    Source *source = find_source(file);
    if (start < 0 || end < start || (size_t)end > source->length) die("invalid import source range");
    size_t size = (size_t)(end - start);
    char *specifier = join_path((const char *)source->data + start, size, "", "");
    Import import = {file, start - 1, specifier};
    if (memchr(specifier, 0, size)) import_error(import, "invalid Paper module specifier");
    size_t directory = directory_length(source->path);
    int32_t result;
    if (!strncmp(specifier, "./", 2) || !strncmp(specifier, "../", 3)) {
        result = find_module(source->path, directory, specifier, import, false);
    } else result = resolve_bare(source->path, directory, import);
    free(specifier);
    return result;
}

int32_t paper_file_count(void) { return file_count; }

int32_t paper_source_byte(int32_t file, int32_t position) {
    Source *source = find_source(file);
    if (position < 0 || (size_t)position >= source->length) return -1;
    return source->data[position];
}

int32_t paper_word(int32_t table, int32_t row, int32_t column) {
    if (table < 0 || table >= LIMIT_TABLES || row < 0 || row >= LIMIT_ROWS || column < 0 || column >= TABLE_WIDTH) {
        die("compiler storage index out of bounds");
    }
    Table *t = &tables[table];
    return (size_t)row < t->rows ? t->data[(size_t)row * TABLE_WIDTH + (size_t)column] : 0;
}

void paper_store(int32_t table, int32_t row, int32_t column, int32_t value) {
    if (table < 0 || table >= LIMIT_TABLES || row < 0 || row >= LIMIT_ROWS || column < 0 || column >= TABLE_WIDTH) {
        die("compiler storage index out of bounds");
    }
    Table *t = &tables[table];
    if ((size_t)row >= t->rows) {
        size_t rows = t->rows ? t->rows * 2 : 32;
        while (rows <= (size_t)row) rows *= 2;
        int32_t *items = realloc(t->data, rows * TABLE_WIDTH * sizeof(*items));
        if (!items) die("out of memory");
        memset(items + t->rows * TABLE_WIDTH, 0, (rows - t->rows) * TABLE_WIDTH * sizeof(*items));
        t->rows = rows;
        t->data = items;
    }
    t->data[(size_t)row * TABLE_WIDTH + (size_t)column] = value;
}

static FILE *output(void) {
    if (reporting) return stderr;
    if (!sections[section]) sections[section] = temporary_output();
    return sections[section];
}

void paper_output_section(int32_t number) {
    if (number < 0 || number >= 2) die("invalid output section");
    section = number;
}

void paper_mute_output(int32_t mute) { muted = mute != 0; }

void paper_write(int32_t byte) {
    if (muted && !reporting) return;
    if (fputc(byte, output()) == EOF) io_error("compiler output");
}

void paper_write_unsigned(uint64_t number) {
    if (muted && !reporting) return;
    if (fprintf(output(), "%" PRIu64, number) < 0) io_error("compiler output");
}

void paper_write_span(int32_t file, int32_t start, int32_t end) {
    if (muted && !reporting) return;
    Source *source = find_source(file);
    if (start < 0 || end < start || (size_t)end > source->length) die("invalid output source range");
    size_t size = (size_t)(end - start);
    if (size && fwrite(source->data + start, 1, size, output()) != size) io_error("compiler output");
}

void paper_diagnostic_start(int32_t file, int32_t position) {
    Source *source = find_source(file);
    if (position < 0 || (size_t)position > source->length) die("invalid diagnostic location");
    int line = 1, column = 1;
    for (int i = 0; i < position; i++) {
        if (source->data[i] == '\r' || source->data[i] == '\n') {
            if (source->data[i] != '\n' || i == 0 || source->data[i - 1] != '\r') line++;
            column = 1;
        } else {
            column++;
        }
    }
    fprintf(stderr, "%s:%d:%d: error: ", source->path, line, column);
    reporting = true;
}

void paper_abort(void) { exit(1); }

void paper_commit_output(void) {
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) < 0) io_error("compiler output");
#endif
    unsigned char buffer[8192];
    for (size_t i = 0; i < 2; i++) {
        FILE *file = sections[i];
        if (!file) continue;
        if (fflush(file) || fseek(file, 0, SEEK_SET)) io_error("temporary compiler output");
        size_t length;
        while ((length = fread(buffer, 1, sizeof(buffer), file))) {
            if (fwrite(buffer, 1, length, stdout) != length) io_error("compiler output");
        }
        if (ferror(file) || fclose(file)) io_error("temporary compiler output");
    }
    if (fflush(stdout)) io_error("compiler output");
}

void paper_write_path(int32_t file) {
    if (muted && !reporting) return;
    const unsigned char *path = (const unsigned char *)find_source(file)->path;
    FILE *stream = output();
    if (fputc('"', stream) == EOF) io_error("compiler output");
    for (; *path; path++) {
        if (fprintf(stream, "\\x%02x", *path) < 0) io_error("compiler output");
    }
    if (fputc('"', stream) == EOF) io_error("compiler output");
}

int32_t paper_ir_stage(void) {
    const char *stage = getenv("PAPER_BOOT_IR");
    if (stage && !strcmp(stage, "hir")) return 1;
    if (stage && !strcmp(stage, "mir")) return 2;
    return 0;
}

int32_t paper_target_windows(void) {
    const char *target = getenv("PAPER_BOOT_TARGET");
    if (target && *target) {
        if (!strcmp(target, "x86_64-w64-windows-gnu")) return 1;
        if (!strcmp(target, "x86_64-unknown-linux-gnu")) return 0;
        die("unsupported compilation target");
    }
#ifdef _WIN32
    return 1;
#else
    return 0;
#endif
}

void paper_write_json_path(int32_t file) {
    if (muted && !reporting) return;
    const unsigned char *path = (const unsigned char *)find_source(file)->path;
    FILE *stream = output();
    if (fputc('"', stream) == EOF) io_error("compiler output");
    for (; *path; path++) {
        if (*path < 32) {
            if (fprintf(stream, "\\u%04x", (unsigned)*path) < 0) io_error("compiler output");
        } else {
            if ((*path == '"' || *path == '\\') && fputc('\\', stream) == EOF) io_error("compiler output");
            if (fputc(*path, stream) == EOF) io_error("compiler output");
        }
    }
    if (fputc('"', stream) == EOF) io_error("compiler output");
}
