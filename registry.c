#include "registry.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct locations {
    char *apps;
    char *index;
};

static int reconcile(const struct locations *paths);

static int failure(const char *name)
{
    fprintf(stderr, "gem: %s: %s\n", name, strerror(errno));
    return -1;
}

static char *join(const char *parent, const char *name)
{
    size_t size = strlen(parent) + strlen(name) + 2;
    char *path = malloc(size);
    if (path)
        snprintf(path, size, "%s/%s", parent, name);
    return path;
}

static bool suffix(const char *text, const char *end)
{
    size_t size = strlen(text);
    size_t ending = strlen(end);
    return size > ending && !strcmp(text + size - ending, end);
}

static int directories(const char *path)
{
    char *copy = strdup(path);
    if (!copy)
        return -1;
    for (char *p = copy + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            int status = mkdir(copy, 0755);
            *p = '/';
            if (status < 0 && errno != EEXIST) {
                free(copy);
                return -1;
            }
        }
    }
    int status = mkdir(copy, 0755);
    int saved = errno;
    free(copy);
    errno = saved;
    return status == 0 || errno == EEXIST ? 0 : -1;
}

static void release(struct locations *paths)
{
    free(paths->apps);
    free(paths->index);
}

static int locations(struct locations *paths)
{
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') {
        fputs("gem: expected an absolute HOME\n", stderr);
        return -1;
    }

    char *apps = join(home, "Applications");
    const char *xdg = getenv("XDG_STATE_HOME");
    char *default_xdg = xdg && xdg[0] == '/' ? NULL : join(home, ".local/state");
    char *state = xdg && xdg[0] == '/' ? join(xdg, "quartz") :
                   default_xdg ? join(default_xdg, "quartz") : NULL;
    free(default_xdg);
    if (!apps || !state || directories(apps) < 0 || directories(state) < 0) {
        failure("prepare application directories");
        free(apps);
        free(state);
        return -1;
    }
    paths->apps = realpath(apps, NULL);
    paths->index = join(state, "gem-registrations");
    free(state);
    free(apps);
    if (!paths->apps || !paths->index) {
        failure("resolve application paths");
        release(paths);
        return -1;
    }
    return 0;
}

static bool readable_bundle(const char *path)
{
    struct stat info;
    return lstat(path, &info) == 0 && S_ISREG(info.st_mode);
}

static size_t find_installed(const struct locations *paths, const char *id, char **match)
{
    *match = NULL;
    DIR *dir = opendir(paths->apps);
    if (!dir) {
        failure(paths->apps);
        return 0;
    }
    size_t count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.' || !suffix(entry->d_name, ".gem"))
            continue;
        char *path = join(paths->apps, entry->d_name);
        struct gem_manifest manifest;
        if (!path)
            continue;
        if (readable_bundle(path) && gem_read_bundle(path, &manifest) == 0 &&
            !strcmp(strchr(id, '.') ? manifest.id : strrchr(manifest.id, '.') + 1, id)) {
            if (count++ == 0) {
                *match = path;
                continue;
            }
        }
        free(path);
    }
    closedir(dir);
    return count;
}

static bool same_bytes(const char *a, const char *b)
{
    FILE *first = fopen(a, "rb");
    if (!first)
        return false;
    FILE *second = fopen(b, "rb");
    if (!second) {
        fclose(first);
        return false;
    }
    bool equal = true;
    char left[32768];
    char right[32768];
    for (;;) {
        size_t n = fread(left, 1, sizeof left, first);
        size_t m = fread(right, 1, sizeof right, second);
        if (n != m || memcmp(left, right, n)) {
            equal = false;
            break;
        }
        if (n < sizeof left) {
            equal = !ferror(first) && !ferror(second);
            break;
        }
    }
    fclose(first);
    fclose(second);
    return equal;
}

static int copy_bundle(const char *from, int target)
{
    int source = open(from, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (source < 0)
        return failure(from);
    struct stat info;
    if (fstat(source, &info) < 0 || !S_ISREG(info.st_mode)) {
        close(source);
        fputs("gem: expected a regular bundle\n", stderr);
        return -1;
    }
    char buffer[32768];
    int status = 0;
    for (;;) {
        ssize_t bytes = read(source, buffer, sizeof buffer);
        if (bytes < 0 && errno == EINTR)
            continue;
        if (bytes <= 0) {
            if (bytes < 0)
                status = failure(from);
            break;
        }
        for (ssize_t offset = 0; offset < bytes;) {
            ssize_t count = write(target, buffer + offset, (size_t)(bytes - offset));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0) {
                status = failure("write temporary gem");
                goto done;
            }
            offset += count;
        }
    }
done:
    close(source);
    return status;
}

static bool direct_child(const char *directory, const char *path)
{
    size_t length = strlen(directory);
    return !strncmp(directory, path, length) && path[length] == '/' &&
           !strchr(path + length + 1, '/') && suffix(path, ".gem");
}

static char *install_bundle(const struct locations *paths, const char *from,
                            const struct gem_manifest *expected)
{
    char *existing;
    size_t count = find_installed(paths, expected->id, &existing);
    if (count == 1 && same_bytes(from, existing))
        return existing;
    free(existing);
    if (count) {
        fprintf(stderr, "gem: %s is already installed with different or ambiguous bytes\n",
                expected->id);
        return NULL;
    }

    char *temporary = join(paths->apps, ".quartz-install-XXXXXX");
    char *destination = NULL;
    if (!temporary)
        return NULL;
    int fd = mkstemp(temporary);
    if (fd < 0) {
        failure(temporary);
        free(temporary);
        return NULL;
    }

    int status = copy_bundle(from, fd);
    if (status == 0 && fsync(fd) < 0)
        status = failure(temporary);
    if (close(fd) < 0)
        status = failure(temporary);
    struct gem_manifest actual;
    if (!status && gem_read_bundle(temporary, &actual) == 0 &&
        !strcmp(actual.id, expected->id) && same_bytes(from, temporary)) {
        char name[GEM_TEXT_LIMIT + sizeof ".gem"];
        snprintf(name, sizeof name, "%s.gem", actual.id);
        destination = join(paths->apps, name);
        if (destination && link(temporary, destination) < 0) {
            if (errno != EEXIST || !same_bytes(temporary, destination)) {
                failure(destination);
                free(destination);
                destination = NULL;
            }
        }
    }
    unlink(temporary);
    free(temporary);
    return destination;
}

int gem_install(const char *path)
{
    struct locations paths = {0};
    struct gem_manifest manifest;
    char *source = realpath(path, NULL);
    if (!source)
        return failure(path);
    int result = -1;
    if (locations(&paths) == 0) {
        if (gem_read_bundle(source, &manifest) == 0) {
            char *installed = install_bundle(&paths, source, &manifest);
            if (installed) {
                result = reconcile(&paths);
                if (!result)
                    puts(installed);
                free(installed);
            }
        }
        release(&paths);
    }
    free(source);
    return result;
}

int gem_remove(const char *id)
{
    struct locations paths = {0};
    if (locations(&paths) < 0)
        return -1;

    char *installed;
    size_t count = find_installed(&paths, id, &installed);
    int result = -1;
    if (count != 1) {
        fprintf(stderr, "gem: expected one installed bundle for %s\n", id);
    } else if (unlink(installed) < 0) {
        result = failure(installed);
    } else {
        result = reconcile(&paths);
    }
    free(installed);
    release(&paths);
    return result;
}

static int choose(const char *path, const char *name)
{
    const char *helper = getenv("QUARTZ_GEM_PROMPT");
    if (!helper || !*helper) {
        if (isatty(STDIN_FILENO)) {
            fprintf(stderr, "gem: %s (%s)\n[L]aunch in place, [I]nstall and launch, or [C]ancel? ",
                    name, path);
            char input[32];
            if (!fgets(input, sizeof input, stdin))
                return 2;
            if (input[0] == 'l' || input[0] == 'L')
                return 0;
            if (input[0] == 'i' || input[0] == 'I')
                return 1;
            return 2;
        }
        fputs("gem: interactive input or a prompt adapter is required\n", stderr);
        return -1;
    }

    pid_t child = fork();
    if (child < 0)
        return failure(helper);
    if (!child) {
        execlp(helper, helper, name, path, (char *)NULL);
        failure(helper);
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            return failure(helper);
    if (!WIFEXITED(status) || WEXITSTATUS(status) > 2) {
        fputs("gem: installation choice unavailable\n", stderr);
        return -1;
    }
    return WEXITSTATUS(status);
}

static int launch(const char *path, const struct gem_manifest *manifest)
{
    const char *entry = manifest->entries[0].path;
    for (size_t i = 0; i < manifest->count; ++i)
        if (!strcmp(manifest->entries[i].name, "main"))
            entry = manifest->entries[i].path;

    /* The launcher owns confinement and maps the bundle read-only. */
    const char *runner = getenv("QUARTZ_GEM_RUNNER");
    if (!runner || !*runner)
        runner = "quartz-gem-runner";
    execlp(runner, runner, path, manifest->id, entry, (char *)NULL);
    failure(runner);
    return 1;
}

int gem_open_app(const char *path)
{
    struct gem_manifest manifest;
    struct locations paths = {0};
    char *source = realpath(path, NULL);
    if (!source) {
        failure(path);
        return 1;
    }
    int status = 1;
    if (locations(&paths) < 0)
        goto done;
    if (gem_read_bundle(source, &manifest) < 0)
        goto release_paths;

    char *registered;
    size_t count = find_installed(&paths, manifest.id, &registered);
    if (count == 1 && same_bytes(source, registered)) {
        if (reconcile(&paths) == 0)
            status = launch(registered, &manifest);
    } else if (direct_child(paths.apps, source)) {
        fputs("gem: more than one installed gem claims this application ID\n", stderr);
    } else {
        int choice = choose(source, manifest.name);
        if (choice == 0)
            status = launch(source, &manifest);
        if (choice == 1) {
            char *installed = install_bundle(&paths, source, &manifest);
            if (installed && reconcile(&paths) == 0)
                status = launch(installed, &manifest);
            free(installed);
        }
        if (choice == 2)
            status = 0;
    }
    free(registered);
release_paths:
    release(&paths);
done:
    free(source);
    return status;
}

int gem_launch_id(const char *id)
{
    struct locations paths = {0};
    if (locations(&paths) < 0)
        return 1;
    char *installed;
    size_t count = find_installed(&paths, id, &installed);
    int result = 1;
    struct gem_manifest manifest;
    if (count != 1)
        fprintf(stderr, "gem: expected one installed gem for %s\n", id);
    else if (gem_read_bundle(installed, &manifest) == 0)
        result = launch(installed, &manifest);
    free(installed);
    release(&paths);
    return result;
}

struct registration {
    struct gem_manifest manifest;
    char *path;
};

static int compare_registrations(const void *left, const void *right)
{
    const struct registration *a = left;
    const struct registration *b = right;
    return strcmp(a->manifest.id, b->manifest.id);
}

static int save_registrations(const char *index, const struct registration *items, size_t count)
{
    const char suffix[] = ".tmp.XXXXXX";
    size_t size = strlen(index) + sizeof suffix;
    char *temporary = malloc(size);
    if (!temporary)
        return failure("allocate registration path");
    snprintf(temporary, size, "%s%s", index, suffix);

    int fd = mkstemp(temporary);
    if (fd < 0) {
        int status = failure(temporary);
        free(temporary);
        return status;
    }
    int status = -1;
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        failure(temporary);
        close(fd);
        goto done;
    }

    fputs("quartz-gems-v1\n", file);
    for (size_t i = 0; i < count; ++i) {
        const struct gem_manifest *manifest = &items[i].manifest;
        /* Suppress ambiguous IDs until the user resolves the conflict. */
        if ((i && !strcmp(items[i - 1].manifest.id, manifest->id)) ||
            (i + 1 < count && !strcmp(items[i + 1].manifest.id, manifest->id)))
            continue;
        fprintf(file, "%s%c%s%c%s%c%s%c", manifest->id, 0, manifest->version, 0,
                manifest->name, 0, items[i].path, 0);
    }
    bool written = !ferror(file) && fflush(file) == 0 && fsync(fd) == 0;
    if (fclose(file) < 0 || !written) {
        failure(temporary);
    } else if (readable_bundle(index) && same_bytes(temporary, index)) {
        status = 0;
    } else if (rename(temporary, index) < 0) {
        failure(index);
    } else {
        status = 0;
    }

done:
    unlink(temporary);
    free(temporary);
    return status;
}

static int publish_directory(const struct locations *paths)
{
    DIR *apps = opendir(paths->apps);
    if (!apps)
        return failure(paths->apps);
    struct dirent *entry;
    int status = 0;
    size_t count = 0;
    size_t capacity = 0;
    struct registration *registered = NULL;
    while ((entry = readdir(apps))) {
        if (entry->d_name[0] == '.' || !suffix(entry->d_name, ".gem"))
            continue;
        char *path = join(paths->apps, entry->d_name);
        struct gem_manifest manifest;
        if (!path) {
            status = failure("index Applications");
            break;
        }
        if (!readable_bundle(path) || gem_read_bundle(path, &manifest) < 0) {
            free(path);
            continue;
        }
        if (count == capacity) {
            size_t next_capacity = capacity ? capacity * 2 : 16;
            struct registration *next = realloc(registered, next_capacity * sizeof *next);
            if (!next) {
                status = failure("index Applications");
                free(path);
                break;
            }
            registered = next;
            capacity = next_capacity;
        }
        registered[count++] = (struct registration){manifest, path};
    }
    closedir(apps);

    if (!status) {
        if (count > 1)
            qsort(registered, count, sizeof *registered, compare_registrations);
        status = save_registrations(paths->index, registered, count);
    }
    for (size_t i = 0; i < count; ++i)
        free(registered[i].path);
    free(registered);
    return status;
}

static int reconcile(const struct locations *paths)
{
    size_t size = strlen(paths->index) + sizeof ".lock";
    char *path = malloc(size);
    if (!path)
        return failure("allocate registration lock");
    snprintf(path, size, "%s.lock", paths->index);
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    free(path);
    if (fd < 0)
        return failure("open registration lock");
    /* Serialize the scan and publication so a stale scan cannot win a race. */
    int result = flock(fd, LOCK_EX) < 0 ? failure("lock registrations")
                                       : publish_directory(paths);
    close(fd);
    return result;
}

int gem_rescan(bool watch)
{
    struct locations paths = {0};
    if (locations(&paths) < 0)
        return -1;
    int fd = -1;
    int result = 0;
    if (watch) {
        fd = inotify_init1(IN_CLOEXEC);
        if (fd < 0 || inotify_add_watch(fd, paths.apps, IN_CLOSE_WRITE | IN_MOVED_TO |
            IN_MOVED_FROM | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_CREATE) < 0)
            result = failure(paths.apps);
    }
    while (!result) {
        result = reconcile(&paths);
        if (!watch || result)
            break;
        /* Reconcile the directory instead of trusting individual change events. */
        char events[8192];
        ssize_t bytes;
        do {
            bytes = read(fd, events, sizeof events);
        } while (bytes < 0 && errno == EINTR);
        if (bytes <= 0)
            result = failure("watch Applications");
    }
    if (fd >= 0)
        close(fd);
    release(&paths);
    return result;
}
