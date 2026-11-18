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
    if (state->part > 999999)
        return fail(state, "too many archive parts", EFBIG);
    int n = snprintf(state->output, sizeof(state->output), "%s.part%06u",
                     state->prefix, state->part);
    if (n < 0 || (size_t)n >= sizeof(state->output))
        return fail(state, "archive path too long", ENAMETOOLONG);
    state->fd = open(state->output, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (state->fd < 0)
        return fail(state, "create archive part", errno);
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
        if (state->part_offset == ARCHIVE_PART_BYTES) {
            if (close_part(state) != 0)
                return -1;
            state->part++;
            if (open_part(state) != 0)
                return -1;
        }
        size_t wanted = left;
        uint64_t available = ARCHIVE_PART_BYTES - state->part_offset;
        if (available < wanted)
            wanted = (size_t)available;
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
