#include "copy.h"
#include "log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// shortcut: devoptab's 255-byte names and SD's path limit need remapping if a game exceeds them.
#define PATH_LIMIT 0x301
#ifdef COPY_TEST
#define FAT32_MAX_FILE 16ULL
#define PART_BYTES 8ULL
#else
#define FAT32_MAX_FILE 0xffffffffULL
#define PART_BYTES (2ULL * 1024 * 1024 * 1024)
#endif


static _Alignas(0x1000) unsigned char buffer[1024 * 1024];

typedef struct {
    uint64_t bytes;
    unsigned files;
    bool (*progress)(uint64_t, unsigned, const char *);
} CopyState;

static int copy_error(const char *operation, const char *source,
                      const char *destination, uint64_t offset, int error)
{
    dump_log("COPY ERROR: %s\nerrno=%d (%s)\nsource=%s\ndestination=%s\n"
             "file_offset=%" PRIu64 "\n", operation, error, strerror(error),
             source, destination, offset);
    errno = error;
    return -1;
}

static int copy_file(const char *source, const char *destination, uint64_t size, CopyState *state)
{
    int in = open(source, O_RDONLY);
    if (in < 0)
        return copy_error("open source", source, destination, 0, errno);
    bool split = size > FAT32_MAX_FILE;
    uint64_t left = size;
    unsigned part = 0;
    int failed = 0;
    do {
        char part_path[PATH_LIMIT];
        const char *output = destination;
        if (split) {
            int length = snprintf(part_path, sizeof(part_path), "%s.part%06u", destination, part++);
            if (length < 0 || (size_t)length >= sizeof(part_path)) {
                failed = copy_error("split path too long", source, destination,
                                    size - left, ENAMETOOLONG);
                break;
            }
            output = part_path;
        }
        int out = open(output, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (out < 0) {
            failed = copy_error("create output", source, output, size - left, errno);
            break;
        }
        uint64_t part_left = split && left > PART_BYTES ? PART_BYTES : left;
        while (part_left && !failed) {
            size_t wanted = part_left < sizeof(buffer) ? (size_t)part_left : sizeof(buffer);
            ssize_t count = read(in, buffer, wanted);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0) {
                failed = copy_error(count ? "read source" : "unexpected end of source",
                                    source, output, size - left, count ? errno : EIO);
                break;
            }
            size_t written = 0;
            while (written < (size_t)count) {
                ssize_t n = write(out, buffer + written, (size_t)count - written);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0) {
                    failed = copy_error("write output", source, output,
                                        size - left + written, n ? errno : EIO);
                    break;
                }
                written += (size_t)n;
                state->bytes += (uint64_t)n;
            }
            if (failed)
                break;
            part_left -= (uint64_t)count;
            left -= (uint64_t)count;
            if (state->progress && (state->bytes / (1024 * 1024) !=
                                    (state->bytes - (uint64_t)count) / (1024 * 1024)) &&
                !state->progress(state->bytes, state->files, source))
                failed = copy_error("cancelled", source, output, size - left, ECANCELED);
        }
        if (close(out) != 0 && !failed)
            failed = copy_error("close output", source, output, size - left, errno);
    } while (left && !failed);
    if (close(in) != 0 && !failed)
        failed = copy_error("close source", source, destination, size - left, errno);
    if (!failed) {
        state->files++;
        if (state->progress && !state->progress(state->bytes, state->files, source))
            failed = copy_error("cancelled", source, destination, size, ECANCELED);
    }
    return failed ? -1 : 0;
}

static int copy_directory(char *source, char *destination, CopyState *state)
{
    if (mkdir(destination, 0777) != 0)
        return copy_error("create directory", source, destination, 0, errno);
    DIR *dir = opendir(source);
    if (!dir)
        return copy_error("open directory", source, destination, 0, errno);
    int failed = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) {
            errno = 0;
            continue;
        }
        if (strchr(name, '/') || strchr(name, '\\') || strchr(name, ':')) {
            dump_log("Invalid game entry '%s' in '%s'\n", name, source);
            copy_error("unsafe game name", source, destination, 0, EINVAL);
            failed = 1;
            break;
        }
        size_t source_len = strlen(source), destination_len = strlen(destination);
        int a = snprintf(source + source_len, PATH_LIMIT - source_len, "%s%s",
                         source_len && source[source_len - 1] == '/' ? "" : "/", name);
        int b = snprintf(destination + destination_len, PATH_LIMIT - destination_len, "/%s", name);
        if (a < 0 || b < 0 || (size_t)a >= PATH_LIMIT - source_len ||
            (size_t)b >= PATH_LIMIT - destination_len) {
            source[source_len] = 0;
            destination[destination_len] = 0;
            dump_log("Game path too long: %s/%s -> %s/%s\n",
                     source, name, destination, name);
            copy_error("path too long", source, destination, 0, ENAMETOOLONG);
            failed = 1;
        } else {
            struct stat st;
            if (stat(source, &st) != 0) {
                copy_error("stat source", source, destination, 0, errno);
                failed = 1;
            } else if (S_ISDIR(st.st_mode)) {
                failed = copy_directory(source, destination, state);
            } else if (S_ISREG(st.st_mode) && st.st_size >= 0) {
                failed = copy_file(source, destination, (uint64_t)st.st_size, state);
            } else {
                copy_error("unsupported game entry", source, destination, 0, EINVAL);
                failed = 1;
            }
        }
        source[source_len] = 0;
        destination[destination_len] = 0;
        if (failed)
            break;
        errno = 0;
    }
    if (!failed && errno) {
        copy_error("read directory", source, destination, 0, errno);
        failed = 1;
    }
    if (closedir(dir) != 0 && !failed) {
        copy_error("close directory", source, destination, 0, errno);
        failed = 1;
    }
    return failed ? -1 : 0;
}

int copy_tree(const char *source, const char *destination,
              bool (*progress)(uint64_t, unsigned, const char *))
{
    if (!source || !destination) {
        errno = EINVAL;
        return -1;
    }
    if (strlen(source) >= PATH_LIMIT || strlen(destination) >= PATH_LIMIT)
        return copy_error("path too long", source, destination, 0, ENAMETOOLONG);
    char in[PATH_LIMIT], out[PATH_LIMIT];
    strcpy(in, source);
    strcpy(out, destination);
    CopyState state = { .progress = progress };
    return copy_directory(in, out, &state);
}

int create_dump_directory(const char *root, uint64_t id, char *path, size_t size)
{
    for (unsigned attempt = 0; ; ++attempt) {
        int n = attempt
            ? snprintf(path, size, "%s/%016" PRIx64 "-%03u", root, id, attempt)
            : snprintf(path, size, "%s/%016" PRIx64, root, id);
        if (n < 0 || (size_t)n >= size) {
            errno = ENAMETOOLONG;
            return -1;
        }
        if (mkdir(path, 0777) == 0)
            return 0;
        if (errno != EEXIST || attempt == UINT_MAX)
            return -1;
    }
}
