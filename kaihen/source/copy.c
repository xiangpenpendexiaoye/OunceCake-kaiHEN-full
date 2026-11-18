#include "copy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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


static unsigned char buffer[64 * 1024];

typedef struct {
    uint64_t bytes;
    unsigned files;
    bool (*progress)(uint64_t, unsigned, const char *);
} CopyState;

static int copy_file(const char *source, const char *destination, uint64_t size, CopyState *state)
{
    FILE *in = fopen(source, "rb");
    if (!in) {
        perror(source);
        return -1;
    }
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
                fprintf(stderr, "Split file path exceeds FS_MAX_PATH: %s\n", destination);
                failed = 1;
                break;
            }
            output = part_path;
        }
        int fd = open(output, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0) {
            perror(output);
            failed = 1;
            break;
        }
        FILE *out = fdopen(fd, "wb");
        if (!out) {
            perror(output);
            close(fd);
            failed = 1;
            break;
        }
        uint64_t part_left = split && left > PART_BYTES ? PART_BYTES : left;
        while (part_left && !failed) {
            size_t wanted = part_left < sizeof(buffer) ? (size_t)part_left : sizeof(buffer);
            size_t count = fread(buffer, 1, wanted, in);
            if (!count) {
                fprintf(stderr, "Unexpected end of game file: %s\n", source);
                if (ferror(in))
                    perror(source);
                failed = 1;
                break;
            }
            if (fwrite(buffer, 1, count, out) != count) {
                perror(output);
                failed = 1;
                break;
            }
            part_left -= count;
            left -= count;
            state->bytes += count;
            if (state->progress && (state->bytes / (1024 * 1024) !=
                                    (state->bytes - count) / (1024 * 1024)) &&
                !state->progress(state->bytes, state->files, source)) {
                fprintf(stderr, "Dump cancelled\n");
                failed = 1;
            }
        }
        if (fclose(out) != 0) {
            perror(output);
            failed = 1;
        }
    } while (left && !failed);
    if (fclose(in) != 0) {
        perror(source);
        failed = 1;
    }
    if (!failed) {
        state->files++;
        if (state->progress && !state->progress(state->bytes, state->files, source))
            failed = 1;
    }
    return failed ? -1 : 0;
}

static int copy_directory(char *source, char *destination, CopyState *state)
{
    if (mkdir(destination, 0777) != 0) {
        perror(destination);
        return -1;
    }
    DIR *dir = opendir(source);
    if (!dir) {
        perror(source);
        return -1;
    }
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
            fprintf(stderr, "Unsafe game path: %s\n", name);
            failed = 1;
            break;
        }
        size_t source_len = strlen(source), destination_len = strlen(destination);
        int a = snprintf(source + source_len, PATH_LIMIT - source_len, "%s%s",
                         source_len && source[source_len - 1] == '/' ? "" : "/", name);
        int b = snprintf(destination + destination_len, PATH_LIMIT - destination_len, "/%s", name);
        if (a < 0 || b < 0 || (size_t)a >= PATH_LIMIT - source_len ||
            (size_t)b >= PATH_LIMIT - destination_len) {
            fprintf(stderr, "Game path exceeds FS_MAX_PATH\n");
            failed = 1;
        } else {
            struct stat st;
            if (stat(source, &st) != 0) {
                perror(source);
                failed = 1;
            } else if (S_ISDIR(st.st_mode)) {
                failed = copy_directory(source, destination, state);
            } else if (S_ISREG(st.st_mode) && st.st_size >= 0) {
                failed = copy_file(source, destination, (uint64_t)st.st_size, state);
            } else {
                fprintf(stderr, "Unsupported game entry: %s\n", source);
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
        perror(source);
        failed = 1;
    }
    if (closedir(dir) != 0) {
        perror(source);
        failed = 1;
    }
    return failed ? -1 : 0;
}

int copy_tree(const char *source, const char *destination,
              bool (*progress)(uint64_t, unsigned, const char *))
{
    if (!source || !destination || strlen(source) >= PATH_LIMIT ||
        strlen(destination) >= PATH_LIMIT)
        return -1;
    char in[PATH_LIMIT], out[PATH_LIMIT];
    strcpy(in, source);
    strcpy(out, destination);
    CopyState state = { .progress = progress };
    return copy_directory(in, out, &state);
}
