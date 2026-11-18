#include "../source/copy.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned reported_files;
static uint64_t reported_bytes;

static bool progress(uint64_t bytes, unsigned files, const char *filename)
{
    struct stat st;
    assert(stat(filename, &st) == 0 && S_ISREG(st.st_mode));
    assert(files == reported_files + 1);
    assert(bytes >= reported_bytes);
    reported_files = files;
    reported_bytes = bytes;
    return true;
}

int main(void)
{
    char root[] = "/tmp/ouncecake-copy-XXXXXX";
    assert(mkdtemp(root));
    char source[256], source_dir[256], original[256], destination[256], copied[256], copied_dir[256];
    char large[256], part_path[256];
    snprintf(source, sizeof(source), "%s/source", root);
    snprintf(source_dir, sizeof(source_dir), "%s/sub", source);
    snprintf(original, sizeof(original), "%s/game.bin", source_dir);
    snprintf(destination, sizeof(destination), "%s/dump", root);
    snprintf(copied_dir, sizeof(copied_dir), "%s/sub", destination);
    snprintf(copied, sizeof(copied), "%s/game.bin", copied_dir);
    snprintf(large, sizeof(large), "%s/large.bin", source_dir);
    assert(mkdir(source, 0700) == 0);
    assert(mkdir(source_dir, 0700) == 0);
    FILE *file = fopen(original, "wb");
    assert(file);
    assert(fwrite("game\0data", 1, 9, file) == 9);
    assert(fclose(file) == 0);
    file = fopen(large, "wb");
    assert(file);
    assert(fwrite("ABCDEFGHIJKLMNOPQRST", 1, 20, file) == 20);
    assert(fclose(file) == 0);
    assert(copy_tree(source, destination, progress) == 0);
    assert(reported_files == 2 && reported_bytes == 29);
    file = fopen(copied, "rb");
    assert(file);
    char bytes[9];
    assert(fread(bytes, 1, sizeof(bytes), file) == sizeof(bytes));
    assert(memcmp(bytes, "game\0data", sizeof(bytes)) == 0);
    assert(fclose(file) == 0);
    char joined[20];
    for (unsigned part = 0; part < 3; ++part) {
        snprintf(part_path, sizeof(part_path), "%s/large.bin.part%06u", copied_dir, part);
        file = fopen(part_path, "rb");
        assert(file);
        size_t n = part == 2 ? 4 : 8;
        assert(fread(joined + part * 8, 1, n, file) == n);
        assert(fgetc(file) == EOF);
        assert(fclose(file) == 0);
    }
    assert(memcmp(joined, "ABCDEFGHIJKLMNOPQRST", sizeof(joined)) == 0);
    assert(copy_tree(source, destination, NULL) != 0);
    file = fopen(copied, "rb");
    assert(file);
    assert(fread(bytes, 1, sizeof(bytes), file) == sizeof(bytes));
    assert(memcmp(bytes, "game\0data", sizeof(bytes)) == 0);
    assert(fclose(file) == 0);
    assert(unlink(copied) == 0);
    for (unsigned part = 0; part < 3; ++part) {
        snprintf(part_path, sizeof(part_path), "%s/large.bin.part%06u", copied_dir, part);
        assert(unlink(part_path) == 0);
    }
    assert(rmdir(copied_dir) == 0);
    assert(rmdir(destination) == 0);
    assert(unlink(original) == 0);
    assert(unlink(large) == 0);
    assert(rmdir(source_dir) == 0);
    assert(rmdir(source) == 0);
    assert(rmdir(root) == 0);
    puts("copy_test: passed");
}
