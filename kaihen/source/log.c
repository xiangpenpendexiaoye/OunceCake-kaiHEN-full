#include "log.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

static FILE *run_log;

int dump_log_open(const char *path)
{
    run_log = fopen(path, "a");
    if (!run_log) {
        perror(path);
        return -1;
    }
    return 0;
}

int dump_log(const char *format, ...)
{
    int saved_errno = errno;
    int status = 0;
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    vprintf(format, args);
    if (run_log) {
        int written = vfprintf(run_log, format, copy);
        int flushed = fflush(run_log);
        if (written < 0 || flushed != 0 || fsync(fileno(run_log)) != 0) {
            perror("SD log could not be saved; error remains on screen");
            fclose(run_log);
            run_log = NULL;
            status = -1;
        }
    }
    va_end(copy);
    va_end(args);
    errno = saved_errno;
    return status;
}

void dump_log_close(void)
{
    if (run_log) {
        if (fclose(run_log) != 0)
            perror("Could not close SD log");
        run_log = NULL;
    }
}
