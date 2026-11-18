#pragma once

#include <stdbool.h>
#include <stdint.h>

// Creates destination; refuses existing files or directories. A failed copy leaves partial output.
int copy_tree(const char *source, const char *destination,
              bool (*progress)(uint64_t bytes, unsigned files, const char *filename));
