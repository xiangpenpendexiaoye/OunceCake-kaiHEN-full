#include "log.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static FILE *run_log;
static void (*display_message)(const char *);

void dump_log_set_display(void (*display)(const char *message))
{
    display_message = display;
}

static void log_error(const char *operation)
{
    int error = errno;
    char message[256];
    snprintf(message, sizeof(message), "%s: %s\n", operation, strerror(error));
    fputs(message, stderr);
    if (display_message)
        display_message(message);
    errno = error;
}

int dump_log_open(const char *path)
{
    run_log = fopen(path, "a");
    if (!run_log) {
        log_error(path);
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
    if (display_message) {
        char message[2048];
        va_list display_args;
        va_copy(display_args, args);
        vsnprintf(message, sizeof(message), format, display_args);
        va_end(display_args);
        display_message(message);
    }
    vprintf(format, args);
    if (run_log) {
        int written = vfprintf(run_log, format, copy);
        int flushed = fflush(run_log);
        if (written < 0 || flushed != 0 || fsync(fileno(run_log)) != 0) {
            log_error("SD log could not be saved; error remains on screen");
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
            log_error("Could not close SD log");
        run_log = NULL;
    }
}
