#include "copy.h"
#include "log.h"

#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __SWITCH__
// The read-only cartridge mounts have no symlinks.
#define lstat stat
#endif

// shortcut: the source mount still limits paths to FS_MAX_PATH and names to 255 bytes.
#define PATH_LIMIT 0x301
#ifndef ARCHIVE_PART_BYTES
#define ARCHIVE_PART_BYTES (2ULL * 1024 * 1024 * 1024)
#endif
static _Alignas(0x1000) unsigned char buffer[1024 * 1024];

typedef struct {
    struct archive *writer;
    struct archive_entry *entry;
    const char *prefix;
    char source[PATH_LIMIT], output[PATH_LIMIT];
    uint64_t bytes, file_offset, archive_offset, part_offset;
    unsigned files, part;
    int fd;
    bool failed;
    bool (*progress)(uint64_t, unsigned, const char *);
} ArchiveState;

static int fail(ArchiveState *state, const char *operation, int error)
{
    if (!state->failed) {
        state->failed = true;
        dump_log("ARCHIVE ERROR: %s\nerrno=%d (%s)\nsource=%s\ndestination=%s\n"
                 "source_offset=%" PRIu64 "\narchive_offset=%" PRIu64 "\n",
                 operation, error, strerror(error), state->source,
                 state->output[0] ? state->output : state->prefix,
                 state->file_offset, state->archive_offset);
    }
    errno = error;
    return -1;
}

static int tar_error(ArchiveState *state, const char *operation)
{
    if (!state->failed) {
        const char *message = archive_error_string(state->writer);
        dump_log("TAR writer: %s\n", message ? message : "unknown error");
        int error = archive_errno(state->writer);
        return fail(state, operation, error ? error : EIO);
    }
    return -1;
}

static int close_part(ArchiveState *state)
{
    if (state->fd < 0)
        return state->failed ? -1 : 0;
    if (fsync(state->fd) != 0)
        fail(state, "flush archive part", errno);
    if (close(state->fd) != 0)
        fail(state, "close archive part", errno);
    state->fd = -1;
    return state->failed ? -1 : 0;
}

static int open_part(ArchiveState *state)
{
    int n = snprintf(state->output, sizeof(state->output), "%s", state->prefix);
    if (n < 0 || (size_t)n >= sizeof(state->output))
        return fail(state, "archive path too long", ENAMETOOLONG);
    state->fd = open(state->output, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (state->fd < 0)
        return fail(state, "create archive", errno);
    state->part_offset = 0;
    return 0;
}

static la_ssize_t write_archive(struct archive *writer, void *context,
                               const void *data, size_t size)
{
    ArchiveState *state = context;
    const unsigned char *cursor = data;
    size_t left = size;
    while (left) {
        size_t wanted = left;
        ssize_t n = write(state->fd, cursor, wanted);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            int error = n ? errno : EIO;
            archive_set_error(writer, error, "%s", strerror(error));
            return fail(state, "write archive part", error);
        }
        cursor += n;
        left -= (size_t)n;
        state->part_offset += (uint64_t)n;
        state->archive_offset += (uint64_t)n;
    }
    return (la_ssize_t)size;
}

static int pack_file(const char *path, uint64_t size, ArchiveState *state)
{
    int input = open(path, O_RDONLY);
    if (input < 0)
        return fail(state, "open source", errno);
    uint64_t left = size;
    int status = 0;
    while (left) {
        size_t wanted = left < sizeof(buffer) ? (size_t)left : sizeof(buffer);
        ssize_t count = read(input, buffer, wanted);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            status = fail(state, count ? "read source" : "unexpected end of source",
                          count ? errno : EIO);
            break;
        }
        size_t accepted = 0;
        while (accepted < (size_t)count) {
            la_ssize_t n = archive_write_data(state->writer, buffer + accepted,
                                             (size_t)count - accepted);
            if (n <= 0) {
                status = tar_error(state, "pack file data");
                break;
            }
            accepted += (size_t)n;
            state->bytes += (uint64_t)n;
            state->file_offset += (uint64_t)n;
        }
        if (status)
            break;
        left -= (uint64_t)count;
        if (state->progress && (state->bytes / sizeof(buffer) !=
                               (state->bytes - (uint64_t)count) / sizeof(buffer)) &&
            !state->progress(state->bytes, state->files, path)) {
            status = fail(state, "cancelled", ECANCELED);
            break;
        }
    }
    if (close(input) != 0 && !status)
        status = fail(state, "close source", errno);
    return status;
}

static int pack_path(char *path, size_t root_length, ArchiveState *state)
{
    strcpy(state->source, path);
    state->file_offset = 0;
    struct stat st;
    if (lstat(path, &st) != 0)
        return fail(state, "stat source", errno);
    bool directory = S_ISDIR(st.st_mode);
    if ((!directory && !S_ISREG(st.st_mode)) || st.st_size < 0)
        return fail(state, "unsupported game entry", EINVAL);
    const char *relative = path + root_length;
    if (*relative == '/')
        relative++;
    if (!directory && !*relative)
        return fail(state, "source must be a directory", ENOTDIR);
    archive_entry_clear(state->entry);
    archive_entry_set_pathname_utf8(state->entry, *relative ? relative : ".");
    archive_entry_set_filetype(state->entry, directory ? AE_IFDIR : AE_IFREG);
    archive_entry_set_perm(state->entry, directory ? 0777 : 0666);
    archive_entry_set_size(state->entry, directory ? 0 : st.st_size);
    archive_entry_set_mtime(state->entry, st.st_mtime, 0);
    if (archive_write_header(state->writer, state->entry) != ARCHIVE_OK)
        return tar_error(state, "write TAR header");
    if (!directory && pack_file(path, (uint64_t)st.st_size, state) != 0)
        return -1;
    if (archive_write_finish_entry(state->writer) != ARCHIVE_OK)
        return tar_error(state, "finish TAR entry");
    if (!directory) {
        state->files++;
        if (state->progress && !state->progress(state->bytes, state->files, path))
            return fail(state, "cancelled", ECANCELED);
        return 0;
    }
    DIR *dir = opendir(path);
    if (!dir)
        return fail(state, "open directory", errno);
    int status = 0;
    struct dirent *item;
    errno = 0;
    while ((item = readdir(dir)) != NULL) {
        const char *name = item->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) {
            errno = 0;
            continue;
        }
        if (strchr(name, '/') || strchr(name, '\\') || strchr(name, ':')) {
            dump_log("Invalid game entry '%s' in '%s'\n", name, path);
            status = fail(state, "unsafe game name", EINVAL);
            break;
        }
        size_t length = strlen(path);
        int n = snprintf(path + length, PATH_LIMIT - length, "%s%s",
                         length && path[length - 1] == '/' ? "" : "/", name);
        if (n < 0 || (size_t)n >= PATH_LIMIT - length) {
            path[length] = 0;
            dump_log("Game path too long: %s/%s\n", path, name);
            status = fail(state, "source path too long", ENAMETOOLONG);
        } else {
            status = pack_path(path, root_length, state);
        }
        path[length] = 0;
        if (status)
            break;
        errno = 0;
    }
    if (!status && errno) {
        strcpy(state->source, path);
        state->file_offset = 0;
        status = fail(state, "read directory", errno);
    }
    if (closedir(dir) != 0 && !status) {
        strcpy(state->source, path);
        state->file_offset = 0;
        status = fail(state, "close directory", errno);
    }
    return status;
}

int archive_tree(const char *source, const char *prefix,
                 bool (*progress)(uint64_t, unsigned, const char *))
{
    if (!source || !prefix) {
        errno = EINVAL;
        return -1;
    }
    ArchiveState state = { .prefix = prefix, .fd = -1, .progress = progress };
    if (strlen(source) >= PATH_LIMIT)
        return fail(&state, "source path too long", ENAMETOOLONG);
    char path[PATH_LIMIT];
    strcpy(path, source);
    strcpy(state.source, source);
    state.writer = archive_write_new();
    state.entry = archive_entry_new();
    if (!state.writer || !state.entry) {
        fail(&state, "allocate TAR writer", ENOMEM);
    } else if (archive_write_set_format_pax_restricted(state.writer) != ARCHIVE_OK ||
               archive_write_add_filter_none(state.writer) != ARCHIVE_OK ||
               archive_write_set_bytes_per_block(state.writer, sizeof(buffer)) != ARCHIVE_OK ||
               archive_write_set_bytes_in_last_block(state.writer, 512) != ARCHIVE_OK) {
        tar_error(&state, "configure TAR writer");
    } else if (open_part(&state) == 0) {
        if (archive_write_open2(state.writer, &state, NULL, write_archive, NULL, NULL) != ARCHIVE_OK) {
            tar_error(&state, "open TAR writer");
        } else if (pack_path(path, strlen(source), &state) == 0 &&
                   archive_write_close(state.writer) != ARCHIVE_OK) {
            tar_error(&state, "finish TAR archive");
        }
    }
    if (state.writer) {
        if (state.failed)
            archive_write_fail(state.writer);
        int result = archive_write_free(state.writer);
        if (result != ARCHIVE_OK)
            fail(&state, "release TAR writer", EIO);
    }
    archive_entry_free(state.entry);
    close_part(&state);
    return state.failed ? -1 : 0;
}

static int extract_fail(const char *operation, const char *path, int error)
{
    dump_log("EXTRACT ERROR: %s\n%s\n%s\n", operation, path, strerror(error));
    errno = error;
    return -1;
}

static int extract_file(const char *source, const char *destination, uint64_t *bytes)
{
    int input = open(source, O_RDONLY);
    if (input < 0)
        return extract_fail("open source", source, errno);
    int output = open(destination, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (output < 0) {
        int error = errno;
        close(input);
        return extract_fail("create destination", destination, error);
    }
    int status = 0;
    for (;;) {
        ssize_t count = read(input, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (count < 0)
                status = extract_fail("read source", source, errno);
            break;
        }
        size_t accepted = 0;
        while (accepted < (size_t)count) {
            ssize_t n = write(output, buffer + accepted, (size_t)count - accepted);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                status = extract_fail("write destination", destination, n ? errno : EIO);
                break;
            }
            accepted += (size_t)n;
            *bytes += (uint64_t)n;
        }
        if (status)
            break;
    }
    close(input);
    if (close(output) != 0 && !status)
        status = extract_fail("close destination", destination, errno);
    return status;
}

static int extract_path(char *path, size_t root_length, const char *destination,
                        uint64_t *bytes, unsigned *files,
                        bool (*progress)(uint64_t, unsigned, const char *))
{
    struct stat info;
    if (lstat(path, &info) != 0)
        return extract_fail("stat source", path, errno);
    const char *relative = path + root_length;
    if (*relative == '/')
        relative++;
    char target[PATH_LIMIT];
    int written = snprintf(target, sizeof(target), "%s/%s", destination,
                           *relative ? relative : ".");
    if (written < 0 || (size_t)written >= sizeof(target))
        return extract_fail("destination path too long", path, ENAMETOOLONG);

    if (S_ISDIR(info.st_mode)) {
        if (mkdir(target, 0777) != 0 && errno != EEXIST)
            return extract_fail("create directory", target, errno);
        DIR *dir = opendir(path);
        if (!dir)
            return extract_fail("open directory", path, errno);
        int status = 0;
        struct dirent *item;
        while ((item = readdir(dir)) != NULL) {
            const char *name = item->d_name;
            if (!strcmp(name, ".") || !strcmp(name, ".."))
                continue;
            size_t length = strlen(path);
            int n = snprintf(path + length, PATH_LIMIT - length, "%s%s",
                             length && path[length - 1] == '/' ? "" : "/", name);
            if (n < 0 || (size_t)n >= PATH_LIMIT - length) {
                path[length] = 0;
                dump_log("Game path too long: %s/%s\n", path, name);
                status = extract_fail("source path too long", path, ENAMETOOLONG);
                break;
            }
            status = extract_path(path, root_length, destination, bytes, files, progress);
            path[length] = 0;
            if (status)
                break;
        }
        closedir(dir);
        return status;
    }
    if (!S_ISREG(info.st_mode))
        return 0;
    if (extract_file(path, target, bytes) != 0)
        return -1;
    (*files)++;
    if (progress && !progress(*bytes, *files, path))
        return extract_fail("cancelled", path, ECANCELED);
    return 0;
}

int extract_tree(const char *source, const char *destination,
                 bool (*progress)(uint64_t, unsigned, const char *))
{
    if (!source || !destination) {
        errno = EINVAL;
        return -1;
    }
    if (strlen(source) >= PATH_LIMIT)
        return extract_fail("source path too long", source, ENAMETOOLONG);
    if (mkdir(destination, 0777) != 0 && errno != EEXIST)
        return extract_fail("create destination directory", destination, errno);
    char path[PATH_LIMIT];
    strcpy(path, source);
    uint64_t bytes = 0;
    unsigned files = 0;
    return extract_path(path, strlen(source), destination, &bytes, &files, progress);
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
