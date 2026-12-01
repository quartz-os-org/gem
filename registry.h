#ifndef GEM_REGISTRY_H
#define GEM_REGISTRY_H

#include "manifest.h"
#include <stdbool.h>

int gem_read_bundle(const char *path, struct gem_manifest *manifest);
int gem_install(const char *path);
int gem_remove(const char *id);
int gem_open_app(const char *path);
int gem_launch_id(const char *id);
int gem_rescan(bool watch);

#endif
