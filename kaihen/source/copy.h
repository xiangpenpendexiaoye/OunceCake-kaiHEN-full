#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Creates destination; refuses existing files or directories. A failed copy leaves partial output.
int copy_tree(const char *source, const char *destination,
              bool (*progress)(uint64_t bytes, unsigned files, const char *filename));

// Atomically creates an unused title directory, adding -001, -002, ... on collisions.
int create_dump_directory(const char *root, uint64_t id, char *path, size_t size);
