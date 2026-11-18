#include "sd_fs.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef __SWITCH__
#define SD_ROOT "sdmc:"
#else
#ifndef SD_ROOT
#error Define an absolute SD_ROOT for the host integration test
#endif
#endif

static int sd_path(const char *path, char output[4096])
{
    if (path[0] != '/' || strchr(path, ':') || strchr(path, '\\')) {
        errno = EACCES;
        return -1;
    }
    for (const char *p = path; *p;) {
        while (*p == '/') ++p;
        size_t n = strcspn(p, "/");
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            errno = EACCES;
            return -1;
        }
        p += n;
    }
    int n = snprintf(output, 4096, "%s%s", SD_ROOT, path);
    if (n < 0 || n >= 4096) {
        errno = ENAMETOOLONG;
        return -1;
    }
#ifndef __SWITCH__
    // FAT SD cards have no symlinks; prevent host fixtures from escaping through one.
    char resolved[4096];
    if (!realpath(output, resolved))
        return -1;
    size_t root_len = strlen(SD_ROOT);
    if (strncmp(resolved, SD_ROOT, root_len) ||
        (resolved[root_len] && resolved[root_len] != '/')) {
        errno = EACCES;
        return -1;
    }
    strcpy(output, resolved);
#endif
    return 0;
}

FILE *sd_fopen(const char *path, const char *mode)
{
    char mapped[4096];
    if (strcmp(mode, "rb")) {
        errno = EROFS;
        return NULL;
    }
    return sd_path(path, mapped) == 0 ? fopen(mapped, mode) : NULL;
}

DIR *sd_opendir(const char *path)
{
    char mapped[4096];
    return sd_path(path, mapped) == 0 ? opendir(mapped) : NULL;
}

int sd_stat(const char *path, struct stat *st)
{
    char mapped[4096];
    return sd_path(path, mapped) == 0 ? stat(mapped, st) : -1;
}
