#ifndef GEM_MANIFEST_H
#define GEM_MANIFEST_H

#include <stddef.h>

enum { GEM_MANIFEST_LIMIT = 16384, GEM_ENTRIES = 16, GEM_TEXT_LIMIT = 256 };

struct gem_entry {
    char name[GEM_TEXT_LIMIT];
    char path[GEM_TEXT_LIMIT];
};

struct gem_manifest {
    char id[GEM_TEXT_LIMIT];
    char version[GEM_TEXT_LIMIT];
    char name[GEM_TEXT_LIMIT];
    struct gem_entry entries[GEM_ENTRIES];
    size_t count;
};

int gem_parse_manifest(const char *data, size_t size, struct gem_manifest *manifest);

#endif
