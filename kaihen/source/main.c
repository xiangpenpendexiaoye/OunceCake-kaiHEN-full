#include "card.h"
#include "copy.h"
#include "ui.h"
#include "log.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define OUTPUT_ROOT "sdmc:/switch/OunceCake/dumps"
#define LOG_PATH "sdmc:/switch/OunceCake/dump.log"

static PadState pad;
static Framebuffer framebuffer;

static void present(void)
{
    u32 stride;
    uint32_t *pixels = framebufferBegin(&framebuffer, &stride);
    ui_render(pixels, stride / sizeof(*pixels));
    framebufferEnd(&framebuffer);
}

static UiAction poll_touch(void)
{
    HidTouchScreenState state;
    if (!hidGetTouchScreenStates(&state, 1))
        return UiNone;
    return ui_touch(state.count > 0, state.count > 0 ? (int)state.touches[0].x : 0,
                    state.count > 0 ? (int)state.touches[0].y : 0);
}

static bool report_progress(uint64_t bytes, unsigned files, const char *filename)
{
    if (ui_progress(bytes, files, filename, armTicksToNs(armGetSystemTick())))
        present();
    padUpdate(&pad);
    UiAction touch = poll_touch();
    return appletMainLoop() && !(padGetButtonsDown(&pad) & HidNpadButton_B) &&
           touch != UiBack;
}

static bool select_game(const NcmContentMetaKey *keys, int count, int *selected)
{
    while (appletMainLoop()) {
        ui_card(keys[*selected].id, keys[*selected].version, *selected, count);
        present();
        for (;;) {
            if (!appletMainLoop())
                return false;
            padUpdate(&pad);
            u64 buttons = padGetButtonsDown(&pad);
            UiAction touch = poll_touch();
            if ((buttons & HidNpadButton_B) || touch == UiBack)
                return false;
            if ((buttons & HidNpadButton_A) || touch == UiStart)
                return true;
            if ((buttons & (HidNpadButton_Up | HidNpadButton_Down)) ||
                touch == UiPrevious || touch == UiNext) {
                bool previous = (buttons & HidNpadButton_Up) || touch == UiPrevious;
                *selected = (*selected + (previous ? count - 1 : 1)) % count;
                break;
            }
            svcSleepThread(16000000);
        }
    }
    return false;
}

static int make_directory(const char *path)
{
    if (mkdir(path, 0777) == 0)
        return 0;
    if (errno == EEXIST) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
            return 0;
    }
    dump_log("Could not create directory '%s': %s (errno=%d)\n",
             path, strerror(errno), errno);
    return -1;
}

static int run_dump(void)
{
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        dump_log("Could not open content manager: %08x\n", rc);
        return 1;
    }
    NcmContentMetaDatabase db = {0};
    NcmContentStorage storage = {0};
    NcmContentMetaKey *keys = NULL;
    bool db_open = false, storage_open = false, romfs_open = false, exefs_open = false;
    int status = 1;

    rc = ncmOpenContentMetaDatabase(&db, NcmStorageId_GameCard);
    if (R_FAILED(rc)) {
        dump_log("No readable game card metadata: %08x\n", rc);
        goto done;
    }
    db_open = true;
    NcmContentMetaKey first;
    s32 total = 0, written = 0;
    rc = ncmContentMetaDatabaseList(&db, &total, &written, &first, 1,
            NcmContentMetaType_Application, 0, 0, UINT64_MAX, NcmContentInstallType_Full);
    if (R_FAILED(rc) || total < 1 || total > 1024) {
        dump_log("No supported applications on this card: %08x (%d entries)\n", rc, total);
        goto done;
    }
    keys = calloc((size_t)total, sizeof(*keys));
    if (!keys) {
        dump_log("Could not allocate game list\n");
        goto done;
    }
    rc = ncmContentMetaDatabaseList(&db, &total, &written, keys, total,
            NcmContentMetaType_Application, 0, 0, UINT64_MAX, NcmContentInstallType_Full);
    if (R_FAILED(rc) || written != total) {
        dump_log("Card changed while listing games: %08x\n", rc);
        goto done;
    }
    int selected = 0;
    if (!select_game(keys, total, &selected)) {
        status = 0;
        goto done;
    }
    ui_header("opening your game card...");
    present();
    if (!fsdevGetDeviceFileSystem("sdmc") && R_FAILED(fsdevMountSdmc())) {
        dump_log("Could not mount SD card; cannot create run log\n");
        goto done;
    }
    if (make_directory("sdmc:/switch/OunceCake") || dump_log_open(LOG_PATH))
        goto done;
    if (dump_log("\n=== OunceCake card dump: title=%016" PRIx64 " version=%u ===\n"
                 "Read-only cartridge; SD output; uncompressed TAR; 2 GiB parts; 1 MiB I/O.\n",
                 keys[selected].id, keys[selected].version) != 0)
        goto done;

    rc = ncmOpenContentStorage(&storage, NcmStorageId_GameCard);
    if (R_FAILED(rc)) {
        dump_log("Could not read inserted card content: %08x\n", rc);
        goto done;
    }
    storage_open = true;
    NcmContentInfo program = {0};
    int programs = 0;
    for (s32 at = 0; ;) {
        if (at >= 256) {
            dump_log("Card contains too many content records\n");
            goto done;
        }
        NcmContentInfo info[16];
        s32 count = 0;
        rc = ncmContentMetaDatabaseListContentInfo(&db, &count, info, 16, &keys[selected], at);
        if (R_FAILED(rc) || count < 0 || count > 16) {
            dump_log("Could not list game content: %08x\n", rc);
            goto done;
        }
        for (s32 i = 0; i < count; ++i) {
            if (info[i].content_type == NcmContentType_Program) {
                program = info[i];
                programs++;
            }
        }
        if (count < 16)
            break;
        at += count;
    }
    // shortcut: multi-program cards need per-program selection; stop rather than dump only part of a game.
    if (programs != 1) {
        dump_log("Expected one program on this card, found %d\n", programs);
        goto done;
    }
    char content_path[FS_MAX_PATH] = {0};
    rc = ncmContentStorageGetPath(&storage, content_path, sizeof(content_path), &program.content_id);
    if (R_FAILED(rc) || !memchr(content_path, 0, sizeof(content_path))) {
        dump_log("Could not resolve cartridge program: %08x\n", rc);
        goto done;
    }
    FsContentAttributes attributes = program.attr & 0xf;
    u64 program_id = 0;
    rc = fsGetProgramId(&program_id, content_path, attributes);
    if (R_FAILED(rc)) {
        dump_log("Could not identify cartridge program: %08x\n", rc);
        goto done;
    }
    rc = card_mount_romfs(content_path, attributes);
    if (R_FAILED(rc)) {
        dump_log("Could not mount cartridge RomFS: %08x\n", rc);
        goto done;
    }
    romfs_open = true;
    rc = card_mount_exefs(program_id, content_path, attributes);
    if (R_FAILED(rc)) {
        dump_log("Could not mount cartridge ExeFS: %08x\n", rc);
        goto done;
    }
    exefs_open = true;

    if (make_directory(OUTPUT_ROOT))
        goto done;
    char title_dir[sizeof(OUTPUT_ROOT) + 1 + 16 + 1 + 10];
    if (create_dump_directory(OUTPUT_ROOT, keys[selected].id, title_dir, sizeof(title_dir))) {
        dump_log("Could not create fresh dump directory: %s (errno=%d)\n",
                 strerror(errno), errno);
        goto done;
    }
    char destination[sizeof(title_dir) + 12];
    snprintf(destination, sizeof(destination), "%s/romfs.tar", title_dir);
    if (dump_log("Packing RomFS -> %s.part000000 (2 GiB TAR parts)\n", destination) != 0)
        goto done;
    ui_begin("01 / ROMFS - packing assets into TAR parts", title_dir,
             armTicksToNs(armGetSystemTick()));
    present();
    if (archive_tree("game:/", destination, report_progress))
        goto done;
    snprintf(destination, sizeof(destination), "%s/exefs.tar", title_dir);
    if (dump_log("Packing ExeFS -> %s.part000000 (2 GiB TAR parts)\n", destination) != 0)
        goto done;
    ui_begin("02 / EXEFS - packing program files into TAR parts", title_dir,
             armTicksToNs(armGetSystemTick()));
    present();
    if (archive_tree("code:/", destination, report_progress))
        goto done;
    dump_log("Dump complete: %s\n", title_dir);
    status = 0;

done:
    if (exefs_open)
        card_unmount_exefs();
    if (romfs_open)
        romfsUnmount("game");
    if (storage_open)
        ncmContentStorageClose(&storage);
    if (db_open)
        ncmContentMetaDatabaseClose(&db);
    free(keys);
    ncmExit();
    if (status)
        dump_log("Dump incomplete. Existing output is never overwritten.\n");
    dump_log_close();
    return status;
}

int main(void)
{
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    Result rc = nwindowSetDimensions(nwindowGetDefault(), UI_WIDTH, UI_HEIGHT);
    if (R_SUCCEEDED(rc))
        rc = framebufferCreate(&framebuffer, nwindowGetDefault(), UI_WIDTH, UI_HEIGHT,
                               PIXEL_FORMAT_RGBA_8888, 2);
    if (R_SUCCEEDED(rc)) {
        rc = framebufferMakeLinear(&framebuffer);
        if (R_FAILED(rc))
            framebufferClose(&framebuffer);
    }
    if (R_FAILED(rc)) {
        consoleInit(NULL);
        printf("Could not start graphical UI: %08x\nPress B to exit.\n", rc);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_B)
                break;
            consoleUpdate(NULL);
        }
        consoleExit(NULL);
        return 1;
    }
    ui_set_font(consoleGetDefault()->font.gfx);
    dump_log_set_display(ui_message);
    ui_header("Looking for your game card...");
    rc = hidSetTouchScreenOutputRanges(UI_WIDTH, UI_HEIGHT);
    hidInitializeTouchScreen();
    if (R_FAILED(rc))
        dump_log("Touchscreen setup: %08x. Controller buttons remain available.\n", rc);
    present();
    int status = run_dump();
    ui_finish(status);
    present();
    while (appletMainLoop()) {
        padUpdate(&pad);
        if ((padGetButtonsDown(&pad) & HidNpadButton_B) || poll_touch() == UiBack)
            break;
        svcSleepThread(16000000);
    }
    dump_log_set_display(NULL);
    framebufferClose(&framebuffer);
    return status;
}
