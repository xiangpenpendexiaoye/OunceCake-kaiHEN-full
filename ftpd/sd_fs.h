#pragma once

#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>

FILE *sd_fopen(const char *path, const char *mode);
DIR *sd_opendir(const char *path);
int sd_stat(const char *path, struct stat *st);
