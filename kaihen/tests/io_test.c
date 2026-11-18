#include "../source/copy.h"
#include "../source/log.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

static bool cancel(uint64_t bytes, unsigned files, const char *filename)
{
    (void)files;
    (void)filename;
    assert(bytes == 1024 * 1024);
    return false;
}

int main(void)
{
    char root[] = "/tmp/ouncecake-io-XXXXXX";
    assert(mkdtemp(root));
    char source[512], file[512], destination[512], copied[512], log_path[512];
    snprintf(source, sizeof(source), "%s/source", root);
    snprintf(file, sizeof(file), "%s/payload.bin", source);
    snprintf(destination, sizeof(destination), "%s/copied", root);
    snprintf(copied, sizeof(copied), "%s/payload.bin", destination);
    snprintf(log_path, sizeof(log_path), "%s/run.log", root);
    assert(mkdir(source, 0700) == 0);
    FILE *out = fopen(file, "wb");
    assert(out);
    unsigned char expected[4096], actual[4096];
    for (size_t i = 0; i < sizeof(expected); ++i)
        expected[i] = (unsigned char)(i * 37);
    const size_t size = 3 * 1024 * 1024 + 37;
    for (size_t at = 0; at < size; at += sizeof(expected)) {
        size_t n = size - at < sizeof(expected) ? size - at : sizeof(expected);
        assert(fwrite(expected, 1, n, out) == n);
    }
    assert(fclose(out) == 0);
    assert(dump_log_open(log_path) == 0);
    assert(copy_tree(source, destination, NULL) == 0);
    FILE *in = fopen(copied, "rb");
    assert(in);
    for (size_t at = 0; at < size; at += sizeof(actual)) {
        size_t n = size - at < sizeof(actual) ? size - at : sizeof(actual);
        assert(fread(actual, 1, n, in) == n);
        assert(memcmp(actual, expected, n) == 0);
    }
    assert(fgetc(in) == EOF);
    assert(fclose(in) == 0);
    assert(unlink(copied) == 0 && rmdir(destination) == 0);

    // A real short write followed by EFBIG must log its offset, not claim success.
    struct rlimit saved, limited;
    assert(getrlimit(RLIMIT_FSIZE, &saved) == 0);
    limited = saved;
    limited.rlim_cur = 4096;
    void (*old_signal)(int) = signal(SIGXFSZ, SIG_IGN);
    assert(old_signal != SIG_ERR);
    assert(setrlimit(RLIMIT_FSIZE, &limited) == 0);
    assert(copy_tree(source, destination, NULL) != 0);
    assert(setrlimit(RLIMIT_FSIZE, &saved) == 0);
    assert(signal(SIGXFSZ, old_signal) != SIG_ERR);
    struct stat st;
    assert(stat(copied, &st) == 0 && st.st_size == 4096);
    assert(unlink(copied) == 0 && rmdir(destination) == 0);

    assert(copy_tree(source, destination, cancel) != 0);
    assert(stat(copied, &st) == 0 && st.st_size == 1024 * 1024);
    assert(unlink(copied) == 0 && rmdir(destination) == 0);
    // The log is readable before close: diagnostics are flushed as they happen.
    in = fopen(log_path, "rb");
    assert(in);
    char diagnostic[8192];
    size_t n = fread(diagnostic, 1, sizeof(diagnostic) - 1, in);
    diagnostic[n] = 0;
    assert(fclose(in) == 0);
    assert(strstr(diagnostic, "write output"));
    assert(strstr(diagnostic, file) && strstr(diagnostic, copied));
    assert(strstr(diagnostic, "file_offset=4096"));
    assert(strstr(diagnostic, "cancelled"));
    char code[40];
    snprintf(code, sizeof(code), "errno=%d", EFBIG);
    assert(strstr(diagnostic, code));
    dump_log_close();
    assert(dump_log_open(log_path) == 0);
    assert(dump_log("next run\n") == 0);
    dump_log_close();
    assert(stat(log_path, &st) == 0 && st.st_size == (off_t)n + 9);

    char first[512], second[512], third[512], marker[512];
    assert(create_dump_directory(root, 1, first, sizeof(first)) == 0);
    snprintf(marker, sizeof(marker), "%s/keep.bin", first);
    out = fopen(marker, "wb");
    assert(out && fputs("keep", out) >= 0 && fclose(out) == 0);
    assert(create_dump_directory(root, 1, second, sizeof(second)) == 0);
    assert(create_dump_directory(root, 1, third, sizeof(third)) == 0);
    assert(strstr(second, "0000000000000001-001"));
    assert(strstr(third, "0000000000000001-002"));
    in = fopen(marker, "rb");
    assert(in && fread(actual, 1, 4, in) == 4 && memcmp(actual, "keep", 4) == 0);
    assert(fclose(in) == 0);
    char tiny[2];
    assert(create_dump_directory(root, 1, tiny, sizeof(tiny)) != 0);
    assert(errno == ENAMETOOLONG);
    assert(unlink(marker) == 0);
    assert(rmdir(first) == 0 && rmdir(second) == 0 && rmdir(third) == 0);
    assert(unlink(file) == 0 && rmdir(source) == 0);
    assert(unlink(log_path) == 0 && rmdir(root) == 0);
    puts("io_test: passed");
    return 0;
}
