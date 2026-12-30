#ifndef PAPER_PATH_TARGET_H
#define PAPER_PATH_TARGET_H

#include "path.h"

static inline P_string P_path_call(enum PaperPathOperation op, enum PaperPathFlavor flavor,
                                   size_t count, const P_string *args, P_text_home home, P_site site) {
    if (count > SIZE_MAX / sizeof(PaperPath)) P_panic(site, "path argument list exceeds address space");
    PaperPath *paths = P_allocate(count * sizeof(*paths), site);
#ifdef P_MEMORY_DOMAINS
    size_t total = 0;
    for (size_t i = 0; i < count; i++) {
        // The suffix and the origin of a relative path are comparison
        // operands. Only the other operands can contribute bytes.
        if ((op != PATH_BASENAME || i == 0) && (op != PATH_RELATIVE || i == 1)) {
            P_text_export(args[i], home, site);
        }
        uint64_t length = P_text_length(args[i]);
        if (length > SIZE_MAX - total) P_panic(site, "path arguments exceed address space");
        total += (size_t)length;
    }
    char *bytes = P_allocate(total, site);
    size_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        size_t length = (size_t)P_text_length(args[i]);
        if (length) P_text_read(args[i], 0, bytes + offset, length, site);
        paths[i] = (PaperPath){bytes + offset, length};
        offset += length;
    }
    const char *at = P_location(site);
#else
    (void)home;
    for (size_t i = 0; i < count; i++) {
        paths[i] = (PaperPath){args[i].length ? (const char *)args[i].data : "", (size_t)args[i].length};
    }
    char at[4096];
    snprintf(at, sizeof(at), "%s:%d:%d", site.path, site.line, site.column);
#endif
    size_t length;
    char *result = paper_path(op, flavor, count, paths, &length, at);
    free(paths);
#ifdef P_MEMORY_DOMAINS
    free(bytes);
    P_string text = P_text(result, length, home, site);
    free(result);
    return text;
#else
    return (P_string){(const unsigned char *)result, length, true};
#endif
}

#endif
