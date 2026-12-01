#include "manifest.h"
#include "registry.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int report(const char *path)
{
    fprintf(stderr, "gem: %s: %s\n", path, strerror(errno));
    return -1;
}

static ssize_t read_manifest_bytes(int fd, char data[GEM_MANIFEST_LIMIT + 1])
{
    size_t size = 0;
    while (size <= GEM_MANIFEST_LIMIT) {
        ssize_t bytes = read(fd, data + size, GEM_MANIFEST_LIMIT + 1 - size);
        if (bytes < 0) {
            if (errno == EINTR)
                continue;
            return report("read gem.scm");
        }
        if (!bytes)
            break;
        size += (size_t)bytes;
    }
    return (ssize_t)size;
}

static int read_manifest(int fd, struct gem_manifest *manifest)
{
    char data[GEM_MANIFEST_LIMIT + 1];
    ssize_t size = read_manifest_bytes(fd, data);
    return size < 0 ? -1 : gem_parse_manifest(data, (size_t)size, manifest);
}

static int wait_tool(pid_t child, const char *tool)
{
    int status;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR)
            return report(tool);
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 0;
    fprintf(stderr, "gem: %s did not finish successfully\n", tool);
    return -1;
}

static int file_type(int fd, const char *path, bool executable)
{
    struct stat entry;
    if (fstat(fd, &entry) < 0)
        return report(path);
    if (!S_ISREG(entry.st_mode) || (executable && !(entry.st_mode & 0111))) {
        fprintf(stderr, "gem: %s must be a %sregular file\n",
                path, executable ? "executable " : "");
        return -1;
    }
    return 0;
}

static int verify_entry(int root, const char *path)
{
    char relative[GEM_TEXT_LIMIT];
    strcpy(relative, path);
    int dir = root;
    char *component = relative;

    /* Check each path component without traversing a symlink in the staging tree. */
    for (;;) {
        char *slash = strchr(component, '/');
        if (slash)
            *slash = '\0';
        int next = openat(dir, component, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC |
                         (slash ? O_DIRECTORY : 0));
        int saved = errno;
        if (dir != root)
            close(dir);
        if (next < 0) {
            errno = saved;
            return report(path);
        }
        if (!slash) {
            int result = file_type(next, path, true);
            close(next);
            return result;
        }
        dir = next;
        component = slash + 1;
    }
}

static int verify_payload(const char *directory)
{
    int root = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0)
        return report(directory);
    int fd = openat(root, "gem.scm", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        int status = report("gem.scm");
        close(root);
        return status;
    }
    struct gem_manifest manifest;
    int status = file_type(fd, "gem.scm", false);
    if (!status)
        status = read_manifest(fd, &manifest);
    close(fd);
    for (size_t i = 0; !status && i < manifest.count; ++i)
        status = verify_entry(root, manifest.entries[i].path);
    close(root);
    return status;
}

static char *output_path(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    size_t size = strlen(name);
    if (size <= 4 || strcmp(name + size - 4, ".gem")) {
        fprintf(stderr, "gem: output filename must end in .gem\n");
        return NULL;
    }
    char *parent = !slash ? strdup(".") : slash == path ? strdup("/") :
                                                           strndup(path, (size_t)(slash - path));
    if (!parent) {
        report(path);
        return NULL;
    }
    char *directory = realpath(parent, NULL);
    free(parent);
    if (!directory) {
        report(path);
        return NULL;
    }
    size_t length = strlen(directory) + size + 2;
    char *output = malloc(length);
    if (output)
        snprintf(output, length, "%s%s%s", directory, !strcmp(directory, "/") ? "" : "/", name);
    else
        report(path);
    free(directory);
    return output;
}

static int squash(const char *source, const char *destination)
{
    pid_t child = fork();
    if (child < 0)
        return report("fork mksquashfs");
    if (!child) {
        execlp("mksquashfs", "mksquashfs", source, destination, "-noappend",
               "-comp", "zstd", "-all-root", "-no-xattrs", "-no-progress",
               "-processors", "1", "-exit-on-error", (char *)NULL);
        report("mksquashfs");
        _exit(127);
    }
    return wait_tool(child, "mksquashfs");
}

static int pack(const char *directory, const char *path)
{
    char *source = realpath(directory, NULL);
    if (!source)
        return report(directory);
    char *destination = output_path(path);
    int result = -1;
    if (!destination)
        goto done;

    size_t prefix = strlen(source);
    if (!strcmp(source, "/") ||
        (!strncmp(source, destination, prefix) &&
         (destination[prefix] == '/' || destination[prefix] == '\0'))) {
        fprintf(stderr, "gem: output must be outside the staging directory\n");
        goto done;
    }
    if (verify_payload(source) < 0)
        goto done;
    struct stat entry;
    if (lstat(destination, &entry) == 0) {
        errno = EEXIST;
        report(path);
        goto done;
    }
    if (errno != ENOENT) {
        report(path);
        goto done;
    }

    /* Build beside the destination. Publish only a completed archive, without overwrite. */
    const char suffix[] = ".tmp.XXXXXX";
    size_t length = strlen(destination) + sizeof suffix;
    char *temporary = malloc(length);
    if (!temporary) {
        report(path);
        goto done;
    }
    snprintf(temporary, length, "%s%s", destination, suffix);
    int fd = mkstemp(temporary);
    if (fd < 0) {
        report(path);
        free(temporary);
        goto done;
    }
    if (close(fd) < 0) {
        report(temporary);
    } else if (squash(source, temporary) == 0) {
        if (link(temporary, destination) == 0)
            result = 0;
        else
            report(path);
    }
    if (unlink(temporary) < 0)
        report(temporary);
    free(temporary);

done:
    free(destination);
    free(source);
    return result;
}

static int copy_build_manifest(const char *directory, const char *data, size_t size)
{
    int root = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0)
        return report(directory);
    int output = openat(root, "gem.scm", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    int result = -1;
    if (output < 0) {
        report("create staged gem.scm");
    } else {
        size_t offset = 0;
        while (offset < size) {
            ssize_t count = write(output, data + offset, size - offset);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            offset += (size_t)count;
        }
        if (offset == size)
            result = 0;
        else
            report("write staged gem.scm");
    }
    if (output >= 0 && close(output) < 0)
        result = report("close staged gem.scm");
    close(root);
    return result;
}

static int remove_staged(const char *path, const struct stat *entry, int type, struct FTW *walk)
{
    (void)entry;
    (void)type;
    (void)walk;
    return remove(path);
}

static int install_project(const char *project, const char *staging, char **command)
{
    pid_t child = fork();
    if (child < 0)
        return report("fork install command");
    if (!child) {
        if (chdir(project) < 0 || setenv("DESTDIR", staging, 1) < 0) {
            report("prepare install command");
            _exit(126);
        }
        execvp(command[0], command);
        report(command[0]);
        _exit(127);
    }
    return wait_tool(child, command[0]);
}

static int build(const char *project, const char *output, char **command)
{
    char *destination = output_path(output);
    if (!destination)
        return -1;
    int status = -1;
    struct stat existing;
    if (lstat(destination, &existing) == 0) {
        errno = EEXIST;
        report(output);
        goto done;
    }
    if (errno != ENOENT) {
        report(output);
        goto done;
    }
    int root = open(project, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0) {
        report(project);
        goto done;
    }
    int manifest_fd = openat(root, "gem.scm", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    close(root);
    if (manifest_fd < 0) {
        report("project gem.scm");
        goto done;
    }

    struct gem_manifest manifest;
    char data[GEM_MANIFEST_LIMIT + 1];
    ssize_t bytes = file_type(manifest_fd, "project gem.scm", false) < 0 ?
                    -1 : read_manifest_bytes(manifest_fd, data);
    close(manifest_fd);
    if (bytes < 0 || gem_parse_manifest(data, (size_t)bytes, &manifest) < 0)
        goto done;

    const char *temp_dir = getenv("TMPDIR");
    char *temp_root = realpath(temp_dir && *temp_dir ? temp_dir : "/tmp", NULL);
    if (!temp_root) {
        report("resolve build staging directory");
        goto done;
    }
    size_t size = strlen(temp_root) + sizeof "/gem-build.XXXXXX";
    char *staging = malloc(size);
    if (!staging) {
        report("allocate staging path");
        free(temp_root);
        goto done;
    }
    snprintf(staging, size, "%s/gem-build.XXXXXX", temp_root);
    free(temp_root);
    if (!mkdtemp(staging)) {
        report(staging);
    } else {
        if (install_project(project, staging, command) == 0 &&
            copy_build_manifest(staging, data, (size_t)bytes) == 0)
            status = pack(staging, destination);
        /* Keep cleanup inside this temporary tree, including when install fails. */
        if (nftw(staging, remove_staged, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT) < 0)
            report(staging);
    }
    free(staging);

done:
    free(destination);
    return status;
}

static int archive_manifest(int archive, struct gem_manifest *manifest)
{
    int pipes[2];
    if (pipe(pipes) < 0)
        return report("create manifest pipe");
    pid_t child = fork();
    if (!child) {
        close(pipes[0]);
        if (dup2(pipes[1], STDOUT_FILENO) < 0 || fcntl(archive, F_SETFD, 0) < 0) {
            report("prepare unsquashfs descriptors");
            _exit(126);
        }
        if (pipes[1] != STDOUT_FILENO)
            close(pipes[1]);
        char filename[64];
        snprintf(filename, sizeof filename, "/proc/self/fd/%d", archive);
        execlp("unsquashfs", "unsquashfs", "-processors", "1", "-strict-errors",
               "-cat", filename, "gem.scm", (char *)NULL);
        report("unsquashfs");
        _exit(127);
    }
    int status = child < 0 ? report("fork unsquashfs") : 0;
    close(pipes[1]);
    if (child > 0)
        status = read_manifest(pipes[0], manifest);
    close(pipes[0]);
    if (child > 0 && wait_tool(child, "unsquashfs") < 0)
        status = -1;
    return status;
}

int gem_read_bundle(const char *path, struct gem_manifest *manifest)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return report(path);
    int result = -1;
    unsigned char header[32];
    if (file_type(fd, path, false) < 0)
        goto done;
    if (pread(fd, header, sizeof header, 0) != sizeof header ||
        memcmp(header, "hsqs", 4) || header[20] != 6 || header[21] != 0 ||
        header[28] != 4 || header[29] != 0 || header[30] != 0 || header[31] != 0) {
        fprintf(stderr, "gem: %s: expected a SquashFS 4.0 bundle with zstd compression\n", path);
        goto done;
    }
    result = archive_manifest(fd, manifest);

done:
    close(fd);
    return result;
}

static int inspect(const char *path)
{
    struct gem_manifest manifest;
    if (gem_read_bundle(path, &manifest) < 0)
        return -1;
    printf("format: 1\nid: %s\nversion: %s\nname: %s\n",
           manifest.id, manifest.version, manifest.name);
    for (size_t i = 0; i < manifest.count; ++i)
        printf("entry: %s %s\n", manifest.entries[i].name, manifest.entries[i].path);
    return fflush(stdout) == EOF || ferror(stdout) ? report("stdout") : 0;
}

static void usage(FILE *stream)
{
    fputs("usage: gem pack DIRECTORY OUTPUT.gem\n"
          "       gem build PROJECT OUTPUT.gem -- INSTALL-COMMAND [ARG ...]\n"
          "       gem inspect FILE.gem\n"
          "       gem install FILE.gem | APPLICATION [VERSION]\n"
          "       gem remove APPLICATION\n"
          "       gem open FILE.gem\n"
          "       gem launch-id APPLICATION-ID\n"
          "       gem rescan | watch\n", stream);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(stdout);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "pack"))
        return pack(argv[2], argv[3]) < 0;
    if (argc >= 6 && !strcmp(argv[1], "build") && !strcmp(argv[4], "--"))
        return build(argv[2], argv[3], argv + 5) < 0;
    if (argc == 3 && !strcmp(argv[1], "inspect"))
        return inspect(argv[2]) < 0;
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "install")) {
        const char *target = argv[2];
        const char *extension = strrchr(target, '.');
        if (argc == 3 && (strchr(target, '/') || access(target, F_OK) == 0 ||
                          (extension && !strcmp(extension, ".gem"))))
            return gem_install(target) < 0;
        execlp("gem-remote", "gem-remote", "--gem", argv[0], "--",
               target, argc == 4 ? argv[3] : NULL, (char *)NULL);
        return report("gem-remote") < 0;
    }
    if (argc == 3 && !strcmp(argv[1], "remove"))
        return gem_remove(argv[2]) < 0;
    if (argc == 3 && !strcmp(argv[1], "open"))
        return gem_open_app(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "launch-id"))
        return gem_launch_id(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "rescan"))
        return gem_rescan(false) < 0;
    if (argc == 2 && !strcmp(argv[1], "watch"))
        return gem_rescan(true) < 0;
    usage(stderr);
    return 2;
}
