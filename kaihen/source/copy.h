#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Streams a relative-path TAR into prefix.part000000, ... (2 GiB each).
// Existing parts are never overwritten; failures leave an incomplete archive.
int archive_tree(const char *source, const char *prefix,
                 bool (*progress)(uint64_t bytes, unsigned files, const char *filename));

// Atomically creates an unused title directory, adding -001, -002, ... on collisions.
int create_dump_directory(const char *root, uint64_t id, char *path, size_t size);
