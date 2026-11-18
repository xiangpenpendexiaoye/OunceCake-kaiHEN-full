#include "../source/ui.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    bool preview = argc > 1 && strcmp(argv[1], "--preview") == 0;
    FILE *capture = preview ? NULL : tmpfile();
    int saved_stdout = -1;
    if (!preview) {
        assert(capture);
        saved_stdout = dup(STDOUT_FILENO);
        assert(saved_stdout >= 0);
        assert(dup2(fileno(capture), STDOUT_FILENO) >= 0);
    }
    ui_card(0x0100123456789000ULL, 65536, 0, 1);
    ui_begin("01 / ROMFS - assets, sounds, and little worlds",
             "sdmc:/switch/OunceCake/dumps/0100123456789000", 1000000000ULL);
    // A tiny file can finish before the next redraw; it must still reach the log.
    assert(!ui_progress(0, 1, "game:/empty.bin", 1100000000ULL));
    assert(ui_progress(3 * 1048576, 2, "game:/textures/cake.dds", 2000000000ULL));
    assert(ui_progress(5 * 1048576, 3, "game:/sound/theme.bwav", 3000000000ULL));
    ui_begin("02 / EXEFS - the program behind the adventure",
             "sdmc:/switch/OunceCake/dumps/0100123456789000", 3100000000ULL);
    assert(!ui_progress(0, 0, "code:/main", 3200000000ULL));
    assert(ui_progress(2 * 1048576, 1, "code:/main", 4000000000ULL));
    char hostile[180];
    memset(hostile, 'x', sizeof(hostile) - 1);
    memcpy(hostile + 170, "\x1b[2J\nend", 8);
    hostile[178] = 0;
    assert(ui_progress(3 * 1048576, 2, hostile, 5000000000ULL));
    // Preserve error output when updating the final status and counters.
    puts("COPY ERROR stays visible");
    ui_finish(1);
    puts("[B] Back to homebrew menu");
    fflush(stdout);
    if (!preview) {
        assert(dup2(saved_stdout, STDOUT_FILENO) >= 0);
        close(saved_stdout);
        rewind(capture);
        char output[32768], plain[32768];
        size_t length = fread(output, 1, sizeof(output) - 1, capture);
        output[length] = 0;
        fclose(capture);
        size_t used = 0;
        unsigned column = 1, saved_column = 1;
        for (size_t i = 0; i < length; ++i) {
            if (output[i] == '\x1b' && output[i + 1] == '[') {
                const char *sequence = output + i + 2;
                i += 2;
                while (i < length && !(output[i] >= '@' && output[i] <= '~'))
                    ++i;
                if (output[i] == 'H') {
                    unsigned row;
                    column = 1;
                    (void)sscanf(sequence, "%u;%u", &row, &column);
                } else if (output[i] == 's') {
                    saved_column = column;
                } else if (output[i] == 'u') {
                    column = saved_column;
                }
            } else {
                if (output[i] == '\n' || output[i] == '\r')
                    column = 1;
                else
                    assert(column++ <= 80);
                plain[used++] = output[i];
            }
        }
        plain[used] = 0;
        const char *last = NULL, *next = plain;
        while ((next = strstr(next, "FILES COPIED")))
            last = next++;
        assert(last);
        unsigned files, hours, minutes, seconds;
        double mib, recent, average;
        assert(sscanf(strchr(last, '\n') + 1, "%u %lf %lf %lf %u:%u:%u",
                      &files, &mib, &recent, &average, &hours, &minutes, &seconds) == 7);
        assert(files == 5 && mib == 8.0 && recent == 1.0 && average == 2.0);
        assert(hours == 0 && minutes == 0 && seconds == 4);
        assert(strstr(plain, "game:/empty.bin"));
        assert(strstr(plain, "?[2J?end"));
        assert(strstr(plain, "COPY ERROR stays visible"));
        assert(strstr(plain, "copy stopped - details below"));
        assert(!strstr(plain, "all packed!"));
        puts("ui_test: passed");
    }
    return 0;
}
