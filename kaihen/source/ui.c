#include "ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define PINK "\x1b[95m"
#define MINT "\x1b[96m"
#define CREAM "\x1b[97m"
#define MUTED "\x1b[37m"
#define RESET "\x1b[0m"
// Leave room for the label and margins in libounce's 80-column console.
#define NAME_WIDTH 63
#define RECENT_FILES 4

static struct {
    bool active;
    const char *stage;
    uint64_t started, now, drawn, bytes, previous_bytes;
    uint64_t sampled, sampled_bytes;
    double recent_rate;
    unsigned files, previous_files, recent_count;
    char current[NAME_WIDTH + 1];
    char recent[RECENT_FILES][NAME_WIDTH + 1];
} view;

static void display_name(char out[NAME_WIDTH + 1], const char *name)
{
    size_t length = strlen(name);
    size_t start = length > NAME_WIDTH ? length - (NAME_WIDTH - 3) : 0;
    size_t used = 0;
    if (start) {
        memcpy(out, "...", 3);
        used = 3;
    }
    for (size_t i = start; i < length; ++i) {
        unsigned char c = (unsigned char)name[i];
        out[used++] = c >= 32 && c <= 126 ? (char)c : '?';
    }
    out[used] = 0;
}

void ui_header(const char *status)
{
    printf("\x1b[2J\x1b[H\n"
           PINK "   O u n c e C a k e                              .  *  .\n"
           CREAM "   a little slice of your game card              .-~~~~~-.\n"
           PINK "                                                 | o o o |\n"
           MINT "   GAME CARD  --->  SD CARD                       |=======|\n"
           CREAM "                                                '-------'\n\n"
           PINK "   %s\n" RESET, status);
}

void ui_card(uint64_t id, uint32_t version, int selected, int count)
{
    ui_header("pick a little adventure");
    printf("\n" MINT "   +-- INSERTED GAME CARD ------------------------------------------------+\n\n"
           CREAM "       Game %d of %d\n"
           "       Title ID   %016" PRIx64 "\n"
           "       Version    %" PRIu32 "\n\n"
           MINT "   +----------------------------------------------------------------------+\n\n"
           CREAM "   What goes in your box?\n"
           MUTED "     RomFS: game assets       ExeFS: program files\n"
           "     Base cartridge only; no updates, DLC, tickets, or keys.\n\n"
           MINT "   Cartridge: read-only       Destination: SD card only\n\n"
           PINK "   [Up / Down] Choose      [A] Start copying      [B] Back\n" RESET,
           selected + 1, count, id, version);
}

static void draw_progress(bool finished)
{
    uint64_t seconds = (view.now - view.started) / 1000000000ULL;
    uint64_t bytes = view.previous_bytes + view.bytes;
    double mib = bytes / (1024.0 * 1024.0);
    double elapsed = (view.now - view.started) / 1000000000.0;
    printf("\x1b[10;1H\x1b[2K" MINT "   %s\n\n", view.stage);
    printf(MUTED "   %-12s %-14s %-12s %-12s %s\n",
           "FILES COPIED", "MiB COPIED", "NOW MiB/s", "AVG MiB/s", "ELAPSED");
    printf("\x1b[2K" CREAM "   %-12u %-14.1f %-12.2f %-12.2f %02" PRIu64 ":%02" PRIu64 ":%02" PRIu64 "\n\n"
           PINK "   [", view.previous_files + view.files, mib, view.recent_rate,
           elapsed > 0 ? mib / elapsed : 0.0,
           seconds / 3600, seconds / 60 % 60, seconds % 60);
    unsigned position = (unsigned)((view.now - view.started) / 250000000ULL % 112);
    if (position > 56)
        position = 112 - position;
    for (unsigned i = 0; i < 60; ++i)
        putchar(finished ? '-' : i >= position && i < position + 4 ? '=' : '.');
    printf("]\n\x1b[2K" MUTED "   %s\n\n\x1b[2K" CREAM "   Last seen: %s\n\n"
           MINT "   Freshly copied\n", finished ? "Copying has stopped." :
           "Activity only - total size is unknown, so no pretend percentage.", view.current);
    unsigned visible = view.recent_count < RECENT_FILES ? view.recent_count : RECENT_FILES;
    for (unsigned i = 0; i < RECENT_FILES; ++i) {
        printf("\x1b[2K" MUTED "     %s%s\n", i < visible ? "+ " : "",
               i < visible ? view.recent[(view.recent_count - 1 - i) % RECENT_FILES] : "");
    }
    printf("\x1b[32;1H" RESET);
    view.drawn = view.now;
}

void ui_begin(const char *stage, const char *destination, uint64_t now_ns)
{
    if (!view.active) {
        view.started = now_ns;
        view.sampled = now_ns;
    }
    view.previous_bytes += view.bytes;
    view.previous_files += view.files;
    view.bytes = 0;
    view.files = 0;
    view.now = now_ns;
    view.stage = stage;
    view.active = true;
    view.current[0] = 0;
    ui_header("packing your little adventure...");
    printf("\x1b[27;1H" MINT "   SD destination\n" MUTED "   %s\n"
           "   Read-only cartridge / SD output / 2 GiB parts for files over 4 GiB\n"
           PINK "   [B] Cancel - partial files stay on SD; no resume\n" RESET, destination);
    draw_progress(false);
}

bool ui_progress(uint64_t bytes, unsigned files, const char *filename, uint64_t now_ns)
{
    bool completed = files > view.files;
    bool redraw = now_ns - view.drawn >= 500000000ULL;
    if (completed || redraw)
        display_name(view.current, filename);
    if (completed) {
        strcpy(view.recent[view.recent_count % RECENT_FILES], view.current);
        view.recent_count++;
    }
    view.bytes = bytes;
    view.files = files;
    view.now = now_ns;
    if (!redraw)
        return false;
    if (now_ns - view.sampled >= 1000000000ULL) {
        uint64_t total = view.previous_bytes + bytes;
        view.recent_rate = ((total - view.sampled_bytes) / (1024.0 * 1024.0)) /
                           ((now_ns - view.sampled) / 1000000000.0);
        view.sampled = now_ns;
        view.sampled_bytes = total;
    }
    draw_progress(false);
    return true;
}

void ui_finish(int status)
{
    printf("\x1b[s");
    if (view.active)
        draw_progress(true);
    printf("\x1b[8;1H\x1b[2K%s   %s" RESET "\x1b[u",
           status ? PINK : MINT, status ? "copy stopped - details below" :
           view.active ? "all packed! a sweet little success." : "see you next slice!");
}
