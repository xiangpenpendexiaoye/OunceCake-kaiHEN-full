#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Streams a relative-path TAR into the one file `prefix` (no splitting; the
// card is exFAT and a layer can be one big .tar). Failures leave an incomplete
// archive.
int archive_tree(const char *source, const char *prefix,
                 bool (*progress)(uint64_t bytes, unsigned files, const char *filename));

// Extracted output: copies the source tree under destination (created here).
int extract_tree(const char *source, const char *destination,
                 bool (*progress)(uint64_t bytes, unsigned files, const char *filename));

// Atomically creates an unused title directory, adding -001, -002, ... on collisions.
int create_dump_directory(const char *root, uint64_t id, char *path, size_t size);
