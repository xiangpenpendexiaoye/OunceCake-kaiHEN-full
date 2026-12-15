/*
 * control_dump - write a Switch title's own control data to the SD card.
 *
 * For every application record the console reports (and for the title ids given
 * on the command line / built in), this asks ns for the console's control data
 * and stores the bytes verbatim:
 *
 *     sdmc:/switch/ouncecake-control/<title id>.nacp   0x4000 ApplicationControlProperty
 *     sdmc:/switch/ouncecake-control/<title id>.jpg    0x20000 icon, when present
 *
 * That is the real NACP - save / journal / temporary / cache storage, language
 * list, startup user account - which is what a .nup needs so a packer does not
 * synthesise defaults. Use only titles you own.
 *
 * Build: devkitA64 + libnx (see Makefile). Run it from the homebrew menu; the
 * console shows the file names it writes and waits for + to exit.
 */
#include <stdio.h>
#include <string.h>
#include <switch.h>

#define OUT_DIR "sdmc:/switch/ouncecake-control"
#define MAX_RECORDS 256

/* A cartridge-only title has no application record on storage, so ask for the
 * ids we care about as well. Extend or override from argv. */
static const u64 extra_ids[] = {
    0x01007EF00011E000ull, /* The Legend of Zelda: Breath of the Wild (base) */
    0x04007EF00011E001ull, /* The Legend of Zelda: Breath of the Wild - Nintendo Switch 2 Edition */
};

static u64 written[MAX_RECORDS];
static int written_count;
static PadState pad;

static bool already_done(u64 id)
{
    for (int i = 0; i < written_count; ++i)
        if (written[i] == id)
            return true;
    return false;
}

static void remember(u64 id)
{
    if (written_count < MAX_RECORDS)
        written[written_count++] = id;
}

static void write_file(const char *path, const void *data, size_t size)
{
    FILE *out = fopen(path, "wb");
    if (!out) {
        printf("  %s: cannot open\n", path);
        return;
    }
    size_t done = fwrite(data, 1, size, out);
    if (fclose(out) != 0 || done != size)
        printf("  %s: short write (%zu of %zu)\n", path, done, size);
    else
        printf("  %s  %zu bytes\n", path, size);
}

static void dump_one(NsApplicationControlData *buffer, u64 title_id)
{
    if (already_done(title_id))
        return;
    remember(title_id);

    u64 actual = 0;
    Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                           title_id, buffer,
                                           sizeof(*buffer), &actual);
    if (R_FAILED(rc)) {
        printf("%016llx  control data unavailable (%08x)\n",
               (unsigned long long)title_id, rc);
        return;
    }

    char path[256];
    printf("%016llx  %llu bytes\n", (unsigned long long)title_id,
           (unsigned long long)actual);

    snprintf(path, sizeof(path), OUT_DIR "/%016llx.nacp", (unsigned long long)title_id);
    write_file(path, &buffer->nacp, sizeof(buffer->nacp));

    if (actual >= sizeof(buffer->nacp) + sizeof(buffer->icon)) {
        snprintf(path, sizeof(path), OUT_DIR "/%016llx.jpg", (unsigned long long)title_id);
        write_file(path, buffer->icon, sizeof(buffer->icon));
    }
}

int main(int argc, char **argv)
{
    consoleInit(NULL);
    printf("control_dump - the console's own control data, verbatim\n\n");

    Result rc = fsdevMountSdmc();
    if (R_FAILED(rc))
        printf("sdmc: could not be mounted (%08x)\n", rc);
    else
        printf("output: %s\n", OUT_DIR);

    rc = nsInitialize();
    if (R_FAILED(rc)) {
        printf("ns: could not be opened (%08x)\n", rc);
    } else {
        static NsApplicationControlData buffer;
        static NsApplicationRecord records[MAX_RECORDS];

        size_t total = 0;
        rc = nsListApplicationRecord(records, MAX_RECORDS, 0, &total);
        if (R_FAILED(rc))
            printf("ns: the application list could not be read (%08x)\n", rc);
        else
            printf("%zu application record(s)\n", total);

        if (R_SUCCEEDED(rc))
            for (size_t i = 0; i < total && i < MAX_RECORDS; ++i)
                dump_one(&buffer, records[i].application_id);

        for (unsigned i = 0; i < sizeof(extra_ids) / sizeof(*extra_ids); ++i)
            dump_one(&buffer, extra_ids[i]);

        for (int i = 1; i < argc; ++i) {
            u64 id = 0;
            if (sscanf(argv[i], "%llx", (unsigned long long *)&id) == 1 && id)
                dump_one(&buffer, id);
        }

        nsExit();
    }

    printf("\nDone. Press + to exit.\n");
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return 0;
}
