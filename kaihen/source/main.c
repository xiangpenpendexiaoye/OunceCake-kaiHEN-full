#include "card.h"
#include "copy.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define OUTPUT_ROOT "sdmc:/switch/OunceCake/dumps"

static PadState pad;

static bool report_progress(uint64_t bytes, unsigned files)
{
    static uint64_t last_megabytes;
    static unsigned last_files;
    uint64_t megabytes = bytes / (32 * 1024 * 1024);
    if (megabytes != last_megabytes || files / 100 != last_files / 100) {
        printf("%u files, %" PRIu64 " MiB copied\n", files, bytes / (1024 * 1024));
        consoleUpdate(NULL);
        last_megabytes = megabytes;
        last_files = files;
    }
    padUpdate(&pad);
    return appletMainLoop() && !(padGetButtonsDown(&pad) & HidNpadButton_B);
}

static bool select_game(const NcmContentMetaKey *keys, int count, int *selected)
{
    while (appletMainLoop()) {
        consoleClear();
        printf("OunceCake for kaiHEN - inserted game card\n\n"
               "Game %d/%d: %016" PRIx64 " (version %u)\n\n"
               "Up/Down: select   A: dump base game   B: exit\n"
               "Only your inserted cartridge is read.\n",
               *selected + 1, count, keys[*selected].id, keys[*selected].version);
        consoleUpdate(NULL);
        for (;;) {
            if (!appletMainLoop())
                return false;
            padUpdate(&pad);
            u64 buttons = padGetButtonsDown(&pad);
            if (buttons & HidNpadButton_B)
                return false;
            if (buttons & HidNpadButton_A)
                return true;
            if (buttons & (HidNpadButton_Up | HidNpadButton_Down)) {
                *selected = (*selected + (buttons & HidNpadButton_Up ? count - 1 : 1)) % count;
                break;
            }
            consoleUpdate(NULL);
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
    perror(path);
    return -1;
}

static int run_dump(void)
{
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        printf("Could not open content manager: %08x\n", rc);
        return 1;
    }
    NcmContentMetaDatabase db = {0};
    NcmContentStorage storage = {0};
    NcmContentMetaKey *keys = NULL;
    bool db_open = false, storage_open = false, romfs_open = false, exefs_open = false;
    int status = 1;

    rc = ncmOpenContentMetaDatabase(&db, NcmStorageId_GameCard);
    if (R_FAILED(rc)) {
        printf("No readable game card metadata: %08x\n", rc);
        goto done;
    }
    db_open = true;
    NcmContentMetaKey first;
    s32 total = 0, written = 0;
    rc = ncmContentMetaDatabaseList(&db, &total, &written, &first, 1,
            NcmContentMetaType_Application, 0, 0, UINT64_MAX, NcmContentInstallType_Full);
    if (R_FAILED(rc) || total < 1 || total > 1024) {
        printf("No supported applications on this card: %08x (%d entries)\n", rc, total);
        goto done;
    }
    keys = calloc((size_t)total, sizeof(*keys));
    if (!keys) {
        puts("Could not allocate game list");
        goto done;
    }
    rc = ncmContentMetaDatabaseList(&db, &total, &written, keys, total,
            NcmContentMetaType_Application, 0, 0, UINT64_MAX, NcmContentInstallType_Full);
    if (R_FAILED(rc) || written != total) {
        printf("Card changed while listing games: %08x\n", rc);
        goto done;
    }
    int selected = 0;
    if (!select_game(keys, total, &selected)) {
        status = 0;
        goto done;
    }

    rc = ncmOpenContentStorage(&storage, NcmStorageId_GameCard);
    if (R_FAILED(rc)) {
        printf("Could not read inserted card content: %08x\n", rc);
        goto done;
    }
    storage_open = true;
    NcmContentInfo program = {0};
    int programs = 0;
    for (s32 at = 0; ;) {
        if (at >= 256) {
            puts("Card contains too many content records");
            goto done;
        }
        NcmContentInfo info[16];
        s32 count = 0;
        rc = ncmContentMetaDatabaseListContentInfo(&db, &count, info, 16, &keys[selected], at);
        if (R_FAILED(rc) || count < 0 || count > 16) {
            printf("Could not list game content: %08x\n", rc);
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
        printf("Expected one program on this card, found %d\n", programs);
        goto done;
    }
    char content_path[FS_MAX_PATH] = {0};
    rc = ncmContentStorageGetPath(&storage, content_path, sizeof(content_path), &program.content_id);
    if (R_FAILED(rc) || !memchr(content_path, 0, sizeof(content_path))) {
        printf("Could not resolve cartridge program: %08x\n", rc);
        goto done;
    }
    FsContentAttributes attributes = program.attr & 0xf;
    u64 program_id = 0;
    rc = fsGetProgramId(&program_id, content_path, attributes);
    if (R_FAILED(rc)) {
        printf("Could not identify cartridge program: %08x\n", rc);
        goto done;
    }
    rc = card_mount_romfs(content_path, attributes);
    if (R_FAILED(rc)) {
        printf("Could not mount cartridge RomFS: %08x\n", rc);
        goto done;
    }
    romfs_open = true;
    rc = card_mount_exefs(program_id, content_path, attributes);
    if (R_FAILED(rc)) {
        printf("Could not mount cartridge ExeFS: %08x\n", rc);
        goto done;
    }
    exefs_open = true;

    if (!fsdevGetDeviceFileSystem("sdmc") && R_FAILED(fsdevMountSdmc())) {
        puts("Could not mount SD card");
        goto done;
    }
    if (make_directory("sdmc:/switch/OunceCake") || make_directory(OUTPUT_ROOT))
        goto done;
    char title_dir[sizeof(OUTPUT_ROOT) + 1 + 16];
    snprintf(title_dir, sizeof(title_dir), OUTPUT_ROOT "/%016" PRIx64, keys[selected].id);
    if (mkdir(title_dir, 0777) != 0) {
        printf("Refusing to overwrite existing dump: %s\n", title_dir);
        goto done;
    }
    char destination[sizeof(title_dir) + 8];
    snprintf(destination, sizeof(destination), "%s/romfs", title_dir);
    puts("Dumping cartridge RomFS... B cancels");
    consoleUpdate(NULL);
    if (copy_tree("game:/", destination, report_progress))
        goto done;
    snprintf(destination, sizeof(destination), "%s/exefs", title_dir);
    puts("Dumping cartridge ExeFS... B cancels");
    consoleUpdate(NULL);
    if (copy_tree("code:/", destination, report_progress))
        goto done;
    printf("Dump complete: %s\n", title_dir);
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
        puts("Dump incomplete. Existing output is never overwritten.");
    return status;
}

int main(void)
{
    consoleInit(NULL);
    consoleDebugInit(debugDevice_CONSOLE);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    int status = run_dump();
    puts("Press B to exit.");
    consoleUpdate(NULL);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return status;
}
