#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif
#include "path.h"
#include "os_cwd.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <locale.h>
#include <unistd.h>
#include <wctype.h>
#endif

typedef struct {
    const char *site;
    bool windows;
} Context;

typedef struct {
    char *data;
    size_t length, capacity;
} Buffer;

enum RootKind { ROOT_NONE, ROOT_DRIVE, ROOT_UNC, ROOT_DEVICE, ROOT_RESERVED };

typedef struct {
    enum RootKind kind;
    PaperPath first, second;
    size_t end;
    bool absolute;
} Root;

#define PATH_TEXT(s) ((PaperPath){s, sizeof(s) - 1})

static _Noreturn void fail(Context context, const char *message) {
    fprintf(stderr, "%s: runtime error: %s\n", context.site, message);
    exit(1);
}

static void *resize(Context context, void *memory, size_t count, size_t stride) {
    if (count > SIZE_MAX / stride) fail(context, "path exceeds address space");
    void *result = realloc(memory, (count ? count : 1) * stride);
    if (!result) fail(context, "path allocation failed");
    return result;
}

static PaperPath view(Buffer buffer) {
    return (PaperPath){buffer.data ? buffer.data : "", buffer.length};
}

static PaperPath part(PaperPath path, size_t start, size_t end) {
    return (PaperPath){path.data + start, end - start};
}

static void append(Context context, Buffer *out, PaperPath path) {
    if (path.length >= SIZE_MAX - out->length) fail(context, "path exceeds address space");
    size_t needed = out->length + path.length + 1;
    if (needed > out->capacity) {
        size_t next = out->capacity > SIZE_MAX / 2 ? needed : out->capacity * 2;
        if (next < needed) next = needed;
        out->data = resize(context, out->data, next, 1);
        out->capacity = next;
    }
    if (path.length) memcpy(out->data + out->length, path.data, path.length);
    out->length += path.length;
    out->data[out->length] = 0;
}

static void push(Context context, Buffer *out, char byte) {
    append(context, out, (PaperPath){&byte, 1});
}

static bool separator(Context context, char byte) {
    return byte == '/' || (context.windows && byte == '\\');
}

static char delimiter(Context context) {
    return context.windows ? '\\' : '/';
}

static unsigned char ascii_lower(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 'a' - 'A') : c;
}

static bool drive_letter(char c) {
    unsigned char lower = ascii_lower(c);
    return lower >= 'a' && lower <= 'z';
}

static bool drive_prefix(PaperPath path) {
    return path.length >= 2 && drive_letter(path.data[0]) && path.data[1] == ':';
}

static bool equal(PaperPath a, PaperPath b) {
    return a.length == b.length && (!a.length || !memcmp(a.data, b.data, a.length));
}

static bool reserved_name(PaperPath path) {
    static const char *const devices[] = {"con", "prn", "aux", "nul", "com", "lpt"};
    if (path.length < 3 || path.length > 5) return false;
    char first[3];
    for (size_t i = 0; i < sizeof(first); i++) first[i] = ascii_lower(path.data[i]);
    if (path.length == 3) {
        for (size_t i = 0; i < 4; i++) {
            if (!memcmp(first, devices[i], 3)) return true;
        }
        return false;
    }
    if (memcmp(first, devices[4], 3) && memcmp(first, devices[5], 3)) return false;
    unsigned char digit = path.data[3];
    if (path.length == 4) return digit >= '1' && digit <= '9';
    unsigned char last = path.data[4];
    return digit == 0xc2 && (last == 0xb9 || last == 0xb2 || last == 0xb3);
}

static size_t colon_offset(PaperPath path) {
    const char *colon = memchr(path.data, ':', path.length);
    return colon ? (size_t)(colon - path.data) : path.length;
}

static size_t skip_separators(Context context, PaperPath path, size_t offset) {
    while (offset < path.length && separator(context, path.data[offset])) offset++;
    return offset;
}

static size_t segment_end(Context context, PaperPath path, size_t offset) {
    while (offset < path.length && !separator(context, path.data[offset])) offset++;
    return offset;
}

static Root parse_root(Context context, PaperPath path, bool device_names, bool normalize) {
    Root root = {0};
    if (!path.length) return root;
    if (separator(context, path.data[0])) {
        root.absolute = true;
        root.end = 1;
        if (!context.windows || path.length < 3 || !separator(context, path.data[1]) ||
            separator(context, path.data[2])) return root;
        size_t host_end = segment_end(context, path, 2);
        size_t share_start = skip_separators(context, path, host_end);
        if (share_start == path.length) return root;
        root.first = part(path, 2, host_end);
        if (device_names && (equal(root.first, PATH_TEXT("?")) || equal(root.first, PATH_TEXT(".")))) {
            root.kind = ROOT_DEVICE;
            root.end = 4;
            if (normalize) {
                PaperPath tail = part(path, 4, path.length);
                size_t colon = colon_offset(tail);
                if (colon < tail.length && reserved_name(part(tail, 0, colon))) {
                    root.first = PATH_TEXT("?");
                    root.second = part(tail, 0, colon + 1);
                    root.end += colon + 1;
                }
            }
        } else {
            root.kind = ROOT_UNC;
            root.end = segment_end(context, path, share_start);
            root.second = part(path, share_start, root.end);
        }
    } else if (context.windows && drive_prefix(path)) {
        root.kind = ROOT_DRIVE;
        root.first = part(path, 0, 2);
        root.absolute = path.length > 2 && separator(context, path.data[2]);
        root.end = root.absolute ? 3 : 2;
    } else if (context.windows && normalize) {
        size_t colon = colon_offset(path);
        if (colon < path.length && reserved_name(part(path, 0, colon))) {
            root.kind = ROOT_RESERVED;
            root.first = part(path, 0, colon + 1);
            root.end = colon + 1;
        }
    }
    return root;
}

static void append_root(Context context, Buffer *out, Root root) {
    char sep = delimiter(context);
    if (root.kind == ROOT_UNC || root.kind == ROOT_DEVICE) {
        push(context, out, sep);
        push(context, out, sep);
    }
    append(context, out, root.first);
    if (root.second.length) {
        push(context, out, sep);
        append(context, out, root.second);
    }
    if (root.absolute) push(context, out, sep);
}

// A normalized tail is a stack of segments. Removing a segment scans only
// the bytes about to be removed, so each input byte is processed linearly.
static void normalize_tail(Context context, Buffer *tail, PaperPath path, bool absolute) {
    for (size_t start = 0; start < path.length;) {
        start = skip_separators(context, path, start);
        size_t end = segment_end(context, path, start);
        PaperPath segment = part(path, start, end);
        start = end;
        if (!segment.length || equal(segment, PATH_TEXT("."))) continue;
        if (equal(segment, PATH_TEXT(".."))) {
            char sep = delimiter(context);
            size_t previous = tail->length;
            while (previous && tail->data[previous - 1] != sep) previous--;
            if (tail->length && !equal(part(view(*tail), previous, tail->length), PATH_TEXT(".."))) {
                tail->length = previous ? previous - 1 : 0;
                continue;
            }
            if (absolute) continue;
        }
        if (tail->length) push(context, tail, delimiter(context));
        append(context, tail, segment);
    }
}

static Buffer normalize_path(Context context, PaperPath path) {
    Root root = parse_root(context, path, true, true);
    Buffer tail = {0}, out = {0};
    normalize_tail(context, &tail, part(path, root.end, path.length), root.absolute);
    if (!tail.length && !root.absolute) push(context, &tail, '.');
    if (tail.length && path.length && separator(context, path.data[path.length - 1])) {
        push(context, &tail, delimiter(context));
    }

    bool protect = root.kind == ROOT_RESERVED;
    if (context.windows && !root.absolute && root.kind == ROOT_NONE) {
        protect = drive_prefix(view(tail));
        for (size_t i = 0; i < path.length && !protect; i++) {
            if (path.data[i] == ':' && (i + 1 == path.length || separator(context, path.data[i + 1]))) {
                protect = true;
            }
        }
    }
    if (protect) append(context, &out, PATH_TEXT(".\\"));
    append_root(context, &out, root);
    append(context, &out, view(tail));
    free(tail.data);
    return out;
}

static bool has_reserved_component(PaperPath path) {
    for (size_t start = 0; start < path.length;) {
        size_t end = start;
        while (end < path.length && path.data[end] != '\\') end++;
        PaperPath name = part(path, start, end);
        size_t colon = colon_offset(name);
        if (colon < name.length && reserved_name(part(name, 0, colon))) return true;
        start = end < path.length ? end + 1 : end;
    }
    return false;
}

static Buffer join_paths(Context context, size_t count, const PaperPath *args) {
    Buffer joined = {0};
    PaperPath first = PATH_TEXT("");
    for (size_t i = 0; i < count; i++) {
        if (!args[i].length) continue;
        if (joined.length) push(context, &joined, delimiter(context));
        else first = args[i];
        append(context, &joined, args[i]);
    }
    PaperPath path = view(joined);
    if (context.windows) {
        size_t leading = skip_separators(context, path, 0);
        // Keep a UNC prefix only when the first argument starts with a
        // server name. A separator introduced by join cannot form one.
        if (leading > 1 && !(first.length > 2 && skip_separators(context, first, 0) == 2)) {
            joined.data[leading - 1] = '\\';
            path = part(path, leading - 1, path.length);
        }
        if (has_reserved_component(path)) {
            Buffer out = {0};
            append(context, &out, path);
            for (size_t i = 0; i < out.length; i++) {
                if (out.data[i] == '/') out.data[i] = '\\';
            }
            free(joined.data);
            return out;
        }
    }
    Buffer out = normalize_path(context, path);
    free(joined.data);
    return out;
}

#ifdef _WIN32
static wchar_t *wide(Context context, PaperPath path, int *length) {
    if (path.length > INT_MAX) fail(context, "path exceeds Windows string limit");
    *length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data, (int)path.length, NULL, 0);
    if (!*length) return NULL;
    wchar_t *result = resize(context, NULL, *length, sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data, (int)path.length, result, *length);
    return result;
}

static char *drive_directory(Context context, Root device) {
    if (!context.windows || device.kind != ROOT_DRIVE) return NULL;
    wchar_t key[] = {L'=', ascii_lower(device.first.data[0]) - 'a' + 'A', L':', 0};
    DWORD size = GetEnvironmentVariableW(key, NULL, 0);
    if (!size) return NULL;
    wchar_t *directory = resize(context, NULL, size, sizeof(*directory));
    DWORD length = GetEnvironmentVariableW(key, directory, size);
    char *result = NULL;
    if (length && length < size) {
        result = paper_os_utf8(directory);
        if (!result) fail(context, "cannot convert the working directory to UTF-8");
    }
    free(directory);
    return result;
}
#endif

static Buffer current_directory(Context context, Root device) {
    char *directory = NULL;
#ifdef _WIN32
    directory = drive_directory(context, device);
#else
    (void)device;
#endif
    if (!directory) directory = paper_os_cwd();
    if (!directory) fail(context, "cannot read the working directory");
    size_t length = strlen(directory);
    return (Buffer){.data = directory, .length = length, .capacity = length + 1};
}

static bool equal_component(Context context, PaperPath a, PaperPath b) {
    if (equal(a, b)) return true;
    if (!context.windows || !a.length || !b.length) return false;
    bool ascii = a.length == b.length;
    if (ascii) {
        bool match = true;
        for (size_t i = 0; i < a.length; i++) {
            if ((unsigned char)a.data[i] >= 128 || (unsigned char)b.data[i] >= 128) ascii = false;
            if (ascii_lower(a.data[i]) != ascii_lower(b.data[i])) match = false;
        }
        if (ascii) return match;
    }
#ifdef _WIN32
    int alen, blen;
    wchar_t *left = wide(context, a, &alen);
    wchar_t *right = wide(context, b, &blen);
    bool match = left && right && CompareStringOrdinal(left, alen, right, blen, TRUE) == CSTR_EQUAL;
    free(left);
    free(right);
    return match;
#else
    // Win32 syntax remains useful on POSIX. Use a UTF-8 locale just for
    // this comparison, without changing the embedding process's locale.
    locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (!utf8) return false;
    locale_t prior = uselocale(utf8);
    bool match = prior != (locale_t)0;
    mbstate_t left_state = {0}, right_state = {0};
    while (match && a.length && b.length) {
        wchar_t left = 0, right = 0;
        size_t la = mbrtowc(&left, a.data, a.length, &left_state);
        size_t lb = mbrtowc(&right, b.data, b.length, &right_state);
        if (la > a.length || lb > b.length || towlower_l(left, utf8) != towlower_l(right, utf8)) {
            match = false;
            break;
        }
        if (!la) la = 1;
        if (!lb) lb = 1;
        a = part(a, la, a.length);
        b = part(b, lb, b.length);
    }
    if (prior) uselocale(prior);
    freelocale(utf8);
    return match && !a.length && !b.length;
#endif
}

static bool equal_device(Context context, Root a, Root b) {
    return a.kind == b.kind && equal_component(context, a.first, b.first) &&
           equal_component(context, a.second, b.second);
}

static PaperPath resolve_directory(Context context, Root device, Buffer *cwd) {
    *cwd = current_directory(context, device);
    PaperPath path = view(*cwd);
    if (!context.windows) {
#ifdef _WIN32
        for (size_t i = 0; i < path.length; i++) {
            if (cwd->data[i] == '\\') cwd->data[i] = '/';
        }
        size_t root = 0;
        while (root < path.length && cwd->data[root] != '/') root++;
        return part(path, root, path.length);
#else
        return path;
#endif
    }
    Root root = parse_root(context, path, true, false);
    if (device.kind == ROOT_DRIVE && root.kind == ROOT_DRIVE && root.absolute &&
        !equal_device(context, root, device)) {
        cwd->data[0] = device.first.data[0];
        cwd->length = 3;
        cwd->data[2] = '\\';
        cwd->data[3] = 0;
        return view(*cwd);
    }
    return path;
}

static Buffer resolve_paths(Context context, size_t count, const PaperPath *args) {
    if (count == SIZE_MAX) fail(context, "path argument list exceeds address space");
    PaperPath *parts = resize(context, NULL, count + 1, sizeof(*parts));
    size_t used = 0;
    Root device = {0};
    bool absolute = false;
    Buffer cwd = {0}, tail = {0}, out = {0};
    for (size_t i = count + 1; i > 0; i--) {
        if (absolute && (!context.windows || device.kind != ROOT_NONE)) break;
        PaperPath path = i > 1 ? args[i - 2] : resolve_directory(context, device, &cwd);
        if (!path.length) continue;
        Root root = parse_root(context, path, true, false);
        if (root.kind != ROOT_NONE) {
            if (device.kind == ROOT_NONE) device = root;
            else if (!equal_device(context, root, device)) continue;
        }
        if (!absolute) {
            parts[used++] = part(path, root.end, path.length);
            absolute = root.absolute;
        }
    }
    while (used) normalize_tail(context, &tail, parts[--used], absolute);
    device.absolute = absolute;
    append_root(context, &out, device);
    append(context, &out, view(tail));
    if (!out.length) push(context, &out, '.');
    free(cwd.data);
    free(tail.data);
    free(parts);
    return out;
}

static bool is_ascii(PaperPath path) {
    for (size_t i = 0; i < path.length; i++) {
        if ((unsigned char)path.data[i] >= 128) return false;
    }
    return true;
}

/*
 * The Win32 relative-path compatibility rules below are adapted from
 * Node.js lib/path.js.
 * Copyright Joyent, Inc. and other Node contributors.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to permit
 * persons to whom the Software is furnished to do so, subject to the
 * following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
 * NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
// The Win32 path API compares relative paths from the first nonseparator
// byte, with special handling for a drive root and exact ancestor paths.
static Buffer relative_win32_ascii(Context context, PaperPath a, PaperPath b) {
    Buffer out = {0};
    size_t left = skip_separators(context, a, 0), right = skip_separators(context, b, 0);
    size_t a_end = a.length, b_end = b.length;
    while (a_end > left && a.data[a_end - 1] == '\\') a_end--;
    while (b_end > right && b.data[b_end - 1] == '\\') b_end--;
    size_t a_len = a_end - left, b_len = b_end - right;
    size_t common = a_len < b_len ? a_len : b_len;
    size_t last_separator = SIZE_MAX;
    size_t i = 0;
    for (; i < common && ascii_lower(a.data[left + i]) == ascii_lower(b.data[right + i]); i++) {
        if (a.data[left + i] == '\\') last_separator = i;
    }
    if (i < common && last_separator == SIZE_MAX) {
        append(context, &out, b);
        return out;
    }
    if (i == common) {
        if (a_len == b_len) {
            append(context, &out, PATH_TEXT(""));
            return out;
        }
        if (b_len > common && (b.data[right + i] == '\\' || i == 2)) {
            size_t start = right + i + (b.data[right + i] == '\\');
            append(context, &out, part(b, start, b.length));
            return out;
        }
        if (a_len > common) {
            if (a.data[left + i] == '\\') last_separator = i;
            else if (i == 2) last_separator = 3;
        }
    }
    if (last_separator == SIZE_MAX) last_separator = 0;
    for (size_t index = left + last_separator + 1; index <= a_end; index++) {
        if (index == a_end || a.data[index] == '\\') {
            if (out.length) push(context, &out, '\\');
            append(context, &out, PATH_TEXT(".."));
        }
    }
    right += last_separator;
    if (!out.length && right < b_end && b.data[right] == '\\') right++;
    if (right < b_end) append(context, &out, part(b, right, b_end));
    else append(context, &out, PATH_TEXT(""));
    return out;
}

static Buffer relative_path(Context context, const PaperPath *args) {
    Buffer out = {0};
    if (equal(args[0], args[1])) {
        append(context, &out, PATH_TEXT(""));
        return out;
    }
    Buffer from = resolve_paths(context, 1, args);
    Buffer to = resolve_paths(context, 1, args + 1);
    PaperPath a = view(from), b = view(to);
    if (context.windows && is_ascii(a) && is_ascii(b)) {
        out = relative_win32_ascii(context, a, b);
        free(from.data);
        free(to.data);
        return out;
    }
    size_t left = skip_separators(context, a, 0), right = skip_separators(context, b, 0);
    while (a.length > left && separator(context, a.data[a.length - 1])) a.length--;
    while (b.length > right && separator(context, b.data[b.length - 1])) b.length--;
    size_t first_left = left, first_right = right;
    while (left < a.length && right < b.length) {
        size_t a_end = segment_end(context, a, left), b_end = segment_end(context, b, right);
        if (!equal_component(context, part(a, left, a_end), part(b, right, b_end))) break;
        left = skip_separators(context, a, a_end);
        right = skip_separators(context, b, b_end);
    }
    if (context.windows && left == first_left && right == first_right &&
        left < a.length && right < b.length) {
        free(from.data);
        return to;
    }
    while (left < a.length) {
        if (out.length) push(context, &out, delimiter(context));
        append(context, &out, PATH_TEXT(".."));
        left = skip_separators(context, a, segment_end(context, a, left));
    }
    if (out.length && right < b.length) push(context, &out, delimiter(context));
    size_t end = context.windows && left > first_left && !out.length && right < b.length ? to.length : b.length;
    append(context, &out, part(b, right, end));
    free(from.data);
    free(to.data);
    return out;
}

static PaperPath basename_part(Context context, PaperPath path, size_t offset) {
    size_t end = path.length;
    while (end > offset && separator(context, path.data[end - 1])) end--;
    size_t start = end;
    while (start > offset && !separator(context, path.data[start - 1])) start--;
    return part(path, start, end);
}

static PaperPath basename_path(Context context, PaperPath path, PaperPath suffix, size_t offset) {
    PaperPath leaf = basename_part(context, path, offset);
    if (!suffix.length) return leaf;
    if (equal(path, suffix)) return PATH_TEXT("");
    if (!leaf.length) {
        // With only separators (or a drive prefix), Node compares the
        // suffix length in UTF-16 code units before returning the path.
        size_t units = 0;
        for (size_t i = 0; i < suffix.length; i++) {
            unsigned char byte = suffix.data[i];
            if ((byte & 0xc0) != 0x80) units += byte >= 0xf0 ? 2 : 1;
        }
        if (units <= path.length) return part(path, offset, path.length);
    }
    if (suffix.length < leaf.length &&
        equal(suffix, part(leaf, leaf.length - suffix.length, leaf.length))) {
        leaf.length -= suffix.length;
    }
    return leaf;
}

static PaperPath dirname_path(Context context, PaperPath path) {
    Root root = parse_root(context, path, false, false);
    size_t offset = root.end;
    if (root.kind == ROOT_UNC) {
        if (offset == path.length) return path;
        offset++;
    }
    PaperPath leaf = basename_part(context, path, offset);
    size_t start = (size_t)(leaf.data - path.data);
    if (!leaf.length || start <= offset) return offset ? part(path, 0, offset) : PATH_TEXT(".");
    if (!context.windows && root.absolute && start == 2) return part(path, 0, 2);
    return part(path, 0, start - 1);
}

static PaperPath extension_path(Context context, PaperPath path, size_t offset) {
    PaperPath leaf = basename_part(context, path, offset);
    if (equal(leaf, PATH_TEXT(".."))) return PATH_TEXT("");
    for (size_t i = leaf.length; i > 1; i--) {
        if (leaf.data[i - 1] == '.') return part(leaf, i - 1, leaf.length);
    }
    return PATH_TEXT("");
}

char *paper_path(enum PaperPathOperation op, enum PaperPathFlavor flavor,
                 size_t count, const PaperPath *args, size_t *length, const char *site) {
#ifdef _WIN32
    Context context = {site, flavor != PATH_POSIX};
#else
    Context context = {site, flavor == PATH_WIN32};
#endif
    Buffer result = {0};
    if (op == PATH_JOIN) result = join_paths(context, count, args);
    else if (op == PATH_RESOLVE) result = resolve_paths(context, count, args);
    else if (op == PATH_RELATIVE) result = relative_path(context, args);
    else if (op == PATH_NORMALIZE) result = normalize_path(context, args[0]);
    else {
        const size_t offset = context.windows && drive_prefix(args[0]) ? 2 : 0;
        PaperPath part;
        if (op == PATH_BASENAME) part = basename_path(context, args[0], count == 2 ? args[1] : PATH_TEXT(""), offset);
        else if (op == PATH_DIRNAME) part = dirname_path(context, args[0]);
        else if (op == PATH_EXTNAME) part = extension_path(context, args[0], offset);
        else fail(context, "unknown path operation");
        append(context, &result, part);
    }
    *length = result.length;
    return result.data;
}
