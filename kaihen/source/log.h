#pragma once

int dump_log_open(const char *path);
int dump_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
void dump_log_close(void);
