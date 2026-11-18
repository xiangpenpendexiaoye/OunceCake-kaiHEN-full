#include "../source/ui.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define STRIDE (UI_WIDTH + 8)
#define GUARD 0x12345678u
#define INK 0xff423043u
#define MUTED 0xff6d5b6fu

static uint32_t storage[STRIDE * UI_HEIGHT + 2];
static uint16_t font[256 * 16];

static void render(void)
{
    storage[0] = storage[STRIDE * UI_HEIGHT + 1] = GUARD;
    for (int y = 0; y < UI_HEIGHT; ++y)
        for (int x = UI_WIDTH; x < STRIDE; ++x)
            storage[1 + y * STRIDE + x] = GUARD;
    ui_render(storage + 1, STRIDE);
    assert(storage[0] == GUARD && storage[STRIDE * UI_HEIGHT + 1] == GUARD);
    for (int y = 0; y < UI_HEIGHT; ++y)
        for (int x = UI_WIDTH; x < STRIDE; ++x)
            assert(storage[1 + y * STRIDE + x] == GUARD);
}

static void expect_text(int x, int y, int scale, const char *text, uint32_t color)
{
    for (size_t n = 0; text[n]; ++n)
        for (int row = 0; row < 16; ++row)
            for (int col = 0; col < 16; ++col)
                if (font[(unsigned char)text[n] * 16 + row] & (0x8000u >> col))
                    for (int dy = 0; dy < scale; ++dy)
                        for (int dx = 0; dx < scale; ++dx)
                            assert(storage[1 + (y + row * scale + dy) * STRIDE +
                                           x + ((int)n * 16 + col) * scale + dx] == color);
}

static void snapshot(const char *prefix, const char *screen)
{
    if (!prefix)
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s-%s.ppm", prefix, screen);
    FILE *out = fopen(path, "wb");
    assert(out);
    assert(fprintf(out, "P6\n%d %d\n255\n", UI_WIDTH, UI_HEIGHT) > 0);
    for (int y = 0; y < UI_HEIGHT; ++y)
        for (int x = 0; x < UI_WIDTH; ++x) {
            uint32_t pixel = storage[1 + y * STRIDE + x];
            unsigned char rgb[] = {pixel & 255, pixel >> 8 & 255, pixel >> 16 & 255};
            assert(fwrite(rgb, 1, 3, out) == 3);
        }
    assert(fclose(out) == 0);
}

static void tap(int x, int y, UiAction action)
{
    assert(ui_touch(true, x, y) == UiNone);
    assert(ui_touch(false, x, y) == action);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    FILE *in = fopen(argv[1], "rb");
    assert(in && fread(font, sizeof(font), 1, in) == 1);
    assert(fclose(in) == 0);
    ui_set_font(font);
    const char *preview = argc > 2 ? argv[2] : NULL;
    ui_card(0x0100123456789000ULL, 65536, 0, 1);
    render();
    snapshot(preview, "selection");
    tap(0, 0, UiNone);
    tap(900, 280, UiPrevious);
    tap(1100, 280, UiNext);
    tap(1000, 550, UiStart);
    tap(100, 650, UiBack);
    // Sliding off a button must not start a dump on release.
    assert(ui_touch(true, 1000, 550) == UiNone);
    assert(ui_touch(true, 800, 550) == UiNone);
    assert(ui_touch(false, 800, 550) == UiNone);
    // Holding across a controller-driven screen change must not activate Cancel.
    assert(ui_touch(true, 1000, 550) == UiNone);
    ui_begin("01 / ROMFS - assets, sounds, and little worlds",
             "sdmc:/switch/OunceCake/dumps/0100123456789000", 1000000000ULL);
    assert(ui_touch(false, 1100, 600) == UiNone);
    assert(!ui_progress(0, 1, "game:/empty.bin", 1100000000ULL));
    assert(ui_progress(3 * 1048576, 2, "game:/textures/cake.dds", 2000000000ULL));
    assert(ui_progress(5 * 1048576, 3, "game:/sound/theme.bwav", 3000000000ULL));
    ui_begin("02 / EXEFS - the program behind the adventure",
             "sdmc:/switch/OunceCake/dumps/0100123456789000", 3100000000ULL);
    assert(!ui_progress(0, 0, "code:/main", 3200000000ULL));
    assert(ui_progress(2 * 1048576, 1, "code:/main", 4000000000ULL));
    assert(ui_progress(3 * 1048576, 2, "code:/?[2J\nbad", 5000000000ULL));
    render();
    expect_text(68, 298, 2, "5", INK);
    expect_text(372, 298, 2, "8.0", INK);
    expect_text(676, 298, 2, "1.00", INK);
    expect_text(676, 348, 1, "avg 2.00 MiB/s", MUTED);
    expect_text(980, 298, 1, "00:00:04", INK);
    expect_text(160, 492, 1, "code:/?[2J?bad", MUTED);
    snapshot(preview, "copying");
    tap(1000, 550, UiNone);
    tap(1100, 600, UiBack);
    ui_message("COPY ERROR: write output\nerrno=28 (No space left on device)\n"
               "source=game:/textures/cake.dds\ndestination=sdmc:/dump/cake.dds\n"
               "file_offset=4096\nDump incomplete. Existing output is never overwritten.\n");
    ui_finish(1);
    render();
    expect_text(80, 180, 2, "Copy stopped", INK);
    expect_text(72, 366, 1, "COPY ERROR: write output", MUTED);
    snapshot(preview, "error");
    tap(1000, 550, UiNone);
    tap(1100, 650, UiBack);
    ui_finish(0);
    render();
    expect_text(80, 180, 2, "All packed!", INK);
    snapshot(preview, "complete");
    puts("ui_test: passed (rendering, counters, errors, touch hit targets, and touch transitions)");
    return 0;
}
