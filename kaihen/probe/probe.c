#include "log.h"
#include "oz.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * Read-only mount probe for OunceCake.
 *
 * It walks every installed application and, for each base/update/DLC record,
 * tries exactly the same mounts the dumper uses (RomFS through the content
 * storage service, ExeFS through the loader-root handoff) and reads the first
 * bytes of code:/main.npdm when that succeeds. No TAR is created and no game
 * data is copied, so a run takes seconds instead of a full dump.
 *
 * The result goes to sdmc:/switch/OunceCake/probe.log and the console, making
 * it readable over FTP without re-dumping anything.
 */

#define PROBE_LOG "sdmc:/switch/OunceCake/probe.log"
#define PROBE_RECORDS 256

static PadState pad;

static void unmount_romfs(void) { oz_unmount_romfs(); }
static void unmount_exefs(void) { oz_unmount_exefs(); }

static void probe_npdm(void)
{
    FILE *file = fopen("code:/main.npdm", "rb");
    if (!file) {
        dump_log("      NPDM: cannot open code:/main.npdm\n");
        return;
    }
    unsigned char head[0x80];
    size_t read = fread(head, 1, sizeof(head), file);
    if (read < 0x80 || memcmp(head, "META", 4)) {
        dump_log("      NPDM: not a META header (%zu bytes read)\n", read);
        fclose(file);
        return;
    }
    u64 program = 0;
    memcpy(&program, head + 0x10, sizeof(program));

    /* NSP Box reads the application ID from ACI0, not from the META header's
     * program id field. Show both so the log can be compared with NSP Box's
     * read_title_id()/npdm_id() directly. */
    u32 aci_off = 0, aci_size = 0;
    memcpy(&aci_off, head + 0x70, sizeof(aci_off));
    memcpy(&aci_size, head + 0x74, sizeof(aci_size));
    u64 application = 0;
    unsigned char aci0[0x20] = {0};
    if (aci_off >= 0x80 && aci_size >= sizeof(aci0) &&
        fseek(file, (long)aci_off, SEEK_SET) == 0 &&
        fread(aci0, 1, sizeof(aci0), file) == sizeof(aci0) &&
        !memcmp(aci0, "ACI0", 4))
        memcpy(&application, aci0 + 0x10, sizeof(application));
    fclose(file);

    dump_log("      NPDM: META ok, program %016" PRIx64
             ", NSP Box title id %016" PRIx64 "%s\n",
             program, application, application ? "" : " (ACI0 missing)");
}

static int collect(u64 title, u8 meta_type, OzRecord *out, int max)
{
    int found = 0;
    for (int slot = 0; slot < oz_storage_count(); ++slot) {
        u8 storage = oz_storage_id(slot);
        OzRecord *records = NULL;
        int count = 0;
        Result rc = oz_list_records(storage, meta_type, &records, &count);
        if (R_FAILED(rc)) {
            Result canonical = rc & 0x3fffff;
            if (canonical != 0x20a05 && canonical != 0x21005 && canonical != 0xe05)
                oz_log_result("List content metadata", rc);
            free(records);
            continue;
        }
        for (int i = 0; i < count && found < max; ++i)
            if (oz_record_matches(title, &records[i]))
                out[found++] = records[i];
        free(records);
    }
    return found;
}

static void collect_titles(OzTitle *titles, int *count)
{
    *count = 0;
    for (int slot = 0; slot < oz_storage_count(); ++slot) {
        u8 storage = oz_storage_id(slot);
        OzRecord *records = NULL;
        int listed = 0;
        Result rc = oz_list_records(storage, NcmContentMetaType_Application, &records, &listed);
        if (R_FAILED(rc)) {
            Result canonical = rc & 0x3fffff;
            if (canonical != 0x20a05 && canonical != 0x21005 && canonical != 0xe05)
                oz_log_result("List installed applications", rc);
            free(records);
            continue;
        }
        for (int i = 0; i < listed; ++i) {
            int at = -1;
            for (int j = 0; j < *count; ++j)
                if (titles[j].id == records[i].id) {
                    at = j;
                    break;
                }
            if (at < 0) {
                if (*count >= OZ_MAX_TITLES)
                    continue;
                at = (*count)++;
                titles[at].id = records[i].id;
                titles[at].version = records[i].version;
                titles[at].storages = 0;
                titles[at].name[0] = 0;
                (void)oz_nacp_name(titles[at].id, titles[at].name, sizeof(titles[at].name));
            }
            if (records[i].version > titles[at].version)
                titles[at].version = records[i].version;
            titles[at].storages |= (u8)(1u << slot);
        }
        free(records);
    }
}

static int compare_titles(const void *left, const void *right)
{
    const OzTitle *a = left, *b = right;
    return a->id < b->id ? -1 : a->id > b->id;
}

static void probe_record(const char *group, const OzRecord *record)
{
    OzContent contents[OZ_MAX_CONTENTS];
    int count = 0;
    dump_log("  [%s] v%" PRIu32 " on %s\n", group, record->version,
             oz_storage_name(record->storage));
    Result rc = oz_list_contents(record->storage, record, contents, OZ_MAX_CONTENTS, &count);
    if (R_FAILED(rc)) {
        oz_log_result("    List content info", rc);
        return;
    }
    for (int i = 0; i < count; ++i) {
        const OzContent *content = &contents[i];
        dump_log("    content %d: type=%u attrs=%02x\n", i, content->content_type,
                 content->attributes);

        char path[FS_MAX_PATH];
        rc = oz_content_path(record->storage, &content->id, path, sizeof(path));
        if (R_FAILED(rc)) {
            oz_log_result("      Resolve content path", rc);
            continue;
        }

        rc = oz_mount_romfs(path, content->attributes, content->content_type);
        if (R_FAILED(rc) && ((rc & 0x3fffff) == 0x7d802 || (rc & 0x3fffff) == 0x320002)) {
            if (R_SUCCEEDED(oz_es_prepare(record->storage, content)))
                rc = oz_mount_romfs(path, content->attributes, content->content_type);
        }
        dump_log("      RomFS: %s %08x%s%s\n", R_SUCCEEDED(rc) ? "OK" : "FAIL",
                 (unsigned)rc, R_SUCCEEDED(rc) ? "" : " (", R_SUCCEEDED(rc) ? "" : oz_result_name(rc));
        if (R_SUCCEEDED(rc))
            unmount_romfs();

        if (content->content_type != NcmContentType_Program)
            continue;

        u64 program_id = 0;
        rc = oz_program_id(path, content->attributes, &program_id);
        if (R_FAILED(rc)) {
            oz_log_result("      Identify program id", rc);
            continue;
        }
        dump_log("      program id %016" PRIx64 "\n", program_id);

        rc = oz_mount_exefs(record->storage, program_id, path, content->attributes);
        if (R_FAILED(rc) && ((rc & 0x3fffff) == 0x7d802 || (rc & 0x3fffff) == 0x320002)) {
            if (R_SUCCEEDED(oz_es_prepare(record->storage, content)))
                rc = oz_mount_exefs(record->storage, program_id, path, content->attributes);
        }
        dump_log("      ExeFS: %s %08x%s%s\n", R_SUCCEEDED(rc) ? "OK" : "FAIL",
                 (unsigned)rc, R_SUCCEEDED(rc) ? "" : " (", R_SUCCEEDED(rc) ? "" : oz_result_name(rc));
        if (R_SUCCEEDED(rc)) {
            probe_npdm();
            unmount_exefs();
        }
    }
}

static void probe_group(const char *group, u8 meta_type, u64 title)
{
    static OzRecord records[PROBE_RECORDS];
    int found = collect(title, meta_type, records, PROBE_RECORDS);
    if (!found) {
        dump_log("  [%s] none installed\n", group);
        return;
    }
    for (int i = 0; i < found; ++i)
        probe_record(group, &records[i]);
}

static int run_probe(void)
{
    static OzTitle titles[OZ_MAX_TITLES];
    int count = 0;

    Result rc = oz_ncm_open();
    if (R_FAILED(rc)) {
        dump_log("Could not open the content manager: %08x (%s)\n",
                 (unsigned)rc, oz_result_name(rc));
        return 1;
    }
    rc = oz_nacp_open();
    if (R_FAILED(rc))
        dump_log("Application names are unavailable: %08x (%s)\n",
                 (unsigned)rc, oz_result_name(rc));

    collect_titles(titles, &count);
    dump_log("Found %d installed application(s)\n", count);
    qsort(titles, (size_t)count, sizeof(*titles), compare_titles);

    for (int i = 0; i < count; ++i) {
        dump_log("\n=== %016" PRIx64 " %s ===\n", titles[i].id, titles[i].name);
        probe_group("base", NcmContentMetaType_Application, titles[i].id);
        probe_group("update", NcmContentMetaType_Patch, titles[i].id);
        probe_group("dlc", NcmContentMetaType_AddOnContent, titles[i].id);
    }

    oz_nacp_close();
    oz_ncm_close();
    dump_log("\nProbe finished. No game data was written.\n");
    return 0;
}

int main(void)
{
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    remove(PROBE_LOG);
    if (dump_log_open(PROBE_LOG)) {
        printf("Cannot open %s - is the SD card writable?\nPress B to exit.\n", PROBE_LOG);
    } else {
        printf("OunceCake mount probe\nScanning installed applications...\n");
        consoleUpdate(NULL);
        run_probe();
        dump_log_close();
        printf("\nDone. Result: %s\nPress B to exit.\n", PROBE_LOG);
    }

    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return 0;
}
