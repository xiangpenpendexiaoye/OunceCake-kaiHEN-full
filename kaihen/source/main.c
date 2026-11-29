#include "copy.h"
#include "log.h"
#include "oz.h"
#include "oz_text.h"
#include "ui.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * On-console dumper. The parent tool (engine/) discovers a title's base,
 * update, add-on and add-on-patch content and mounts each one through the
 * filesystem service; this build does the same, but keeps every layer in its
 * own directory instead of composing one layered filesystem.
 */

#define OUTPUT_ROOT "sdmc:/switch/OunceCake/dumps"
#define LOG_PATH "sdmc:/switch/OunceCake/dump.log"
#define SCOPE_ROWS 4
#define PLAN_RECORDS 192

static PadState pad;
static Framebuffer framebuffer;
static FILE *manifest;
static char stage_text[112];
static unsigned layer_position, layer_total, layer_skipped;
static bool cancelled;
static OzRecord plan_records[PLAN_RECORDS];

typedef struct {
    OzLayer layers[OZ_MAX_LAYERS];
    int count;
} OzPlan;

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
    bool keep_going = appletMainLoop() && !(padGetButtonsDown(&pad) & HidNpadButton_B) &&
                      touch != UiBack;
    if (!keep_going)
        cancelled = true;
    return keep_going;
}

static const char *storage_label(u8 storage)
{
    const char *name = oz_storage_name(storage);
    if (!oz_text_chinese())
        return name;
    if (!strcmp(name, "NAND"))
        return "机身内存";
    if (!strcmp(name, "SD"))
        return "SD 卡";
    if (!strcmp(name, "CARD"))
        return "游戏卡";
    return name;
}

static void storage_note(u8 storages, char *out, size_t size)
{
    out[0] = 0;
    for (int slot = 0; slot < oz_storage_count(); ++slot) {
        if (!(storages & (1u << slot)))
            continue;
        if (out[0])
            strncat(out, " + ", size - strlen(out) - 1);
        strncat(out, storage_label(oz_storage_id(slot)), size - strlen(out) - 1);
    }
    if (!out[0])
        snprintf(out, size, "%s", "UNKNOWN");
}

/* Both overlays share the same dismiss loop; the screen is set by the caller. */
static void show_overlay(void (*open)(void))
{
    open();
    present();
    for (;;) {
        if (!appletMainLoop())
            return;
        padUpdate(&pad);
        u64 buttons = padGetButtonsDown(&pad);
        UiAction touch = poll_touch();
        if ((buttons & (HidNpadButton_B | HidNpadButton_A | HidNpadButton_Plus)) ||
            touch == UiBack)
            return;
        svcSleepThread(16000000);
    }
}

static void show_about(void) { show_overlay(ui_about); }
static void show_help(void)  { show_overlay(ui_help); }

static bool select_title(const OzTitle *titles, int count, int *selected)
{
    char note[48];
    while (appletMainLoop()) {
        storage_note(titles[*selected].storages, note, sizeof(note));
        ui_title(titles[*selected].id, titles[*selected].version, titles[*selected].name,
                 note, *selected, count);
        present();
        for (;;) {
            if (!appletMainLoop())
                return false;
            padUpdate(&pad);
            u64 buttons = padGetButtonsDown(&pad);
            UiAction touch = poll_touch();
            if ((buttons & HidNpadButton_B) || touch == UiBack)
                return false;
            if ((buttons & HidNpadButton_Minus) || touch == UiAbout) {
                show_about();
                break;
            }
            if ((buttons & HidNpadButton_Y) || touch == UiHelp) {
                show_help();
                break;
            }
            if ((buttons & HidNpadButton_A) || touch == UiStart)
                return true;
            if ((buttons & (HidNpadButton_Up | HidNpadButton_Down |
                            HidNpadButton_Left | HidNpadButton_Right)) ||
                touch == UiPrevious || touch == UiNext) {
                bool previous = (buttons & (HidNpadButton_Up | HidNpadButton_Left)) ||
                                touch == UiPrevious;
                *selected = (*selected + (previous ? count - 1 : 1)) % count;
                break;
            }
            svcSleepThread(16000000);
        }
    }
    return false;
}

static bool select_scope(const OzTitle *title, OzScope *scope)
{
    bool enabled[SCOPE_ROWS] = { true, true, true, true };
    char note[48];
    snprintf(note, sizeof(note), "%016" PRIx64 "%s", title->id,
             t(" - A toggles a row", ""));

    while (appletMainLoop()) {
        ui_scope(note, enabled, SCOPE_ROWS);
        present();
        for (;;) {
            if (!appletMainLoop())
                return false;
            padUpdate(&pad);
            u64 buttons = padGetButtonsDown(&pad);
            UiAction touch = poll_touch();
            if ((buttons & HidNpadButton_B) || touch == UiBack)
                return false;
            if ((buttons & HidNpadButton_Plus) || touch == UiStart) {
                scope->base = enabled[0];
                scope->updates = enabled[1];
                scope->dlc = enabled[2];
                scope->data_patches = enabled[3];
                return true;
            }
            if ((buttons & HidNpadButton_A) || touch == UiToggle) {
                int row = ui_scope_selected();
                if (row >= 0 && row < SCOPE_ROWS)
                    enabled[row] = !enabled[row];
                break;
            }
            if ((buttons & (HidNpadButton_Up | HidNpadButton_Down)) ||
                touch == UiPrevious || touch == UiNext) {
                int row = ui_scope_selected();
                bool previous = (buttons & HidNpadButton_Up) || touch == UiPrevious;
                ui_scope_select((row + (previous ? SCOPE_ROWS - 1 : 1)) % SCOPE_ROWS);
                break;
            }
            svcSleepThread(16000000);
        }
    }
    return false;
}

static int ensure_directory(const char *path)
{
    if (!path || strlen(path) >= FS_MAX_PATH) {
        errno = ENAMETOOLONG;
        return -1;
    }
    char buffer[FS_MAX_PATH];
    strcpy(buffer, path);
    for (char *at = buffer + 1; *at; ++at) {
        if (*at != '/')
            continue;
        *at = 0;
        if (mkdir(buffer, 0777) != 0 && errno != EEXIST) {
            dump_log("Could not create directory '%s': %s\n", buffer, strerror(errno));
            return -1;
        }
        *at = '/';
    }
    if (mkdir(buffer, 0777) != 0 && errno != EEXIST) {
        dump_log("Could not create directory '%s': %s\n", buffer, strerror(errno));
        return -1;
    }
    return 0;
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
            /* An empty card slot or an inactive database is normal. */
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

/* Builds "group" or "group/<slot>". Written with memcpy rather than snprintf:
 * the layer lives in the same static plan the group name is derived from, and
 * GCC's -Wrestrict cannot see that they never overlap once inlined. */
static void layer_path(char *out, size_t size, const char *group, unsigned slot)
{
    size_t length = strlen(group);
    if (length >= size)
        length = size - 1;
    memcpy(out, group, length);
    if (slot)
        snprintf(out + length, size - length, "/%u", slot);
    else
        out[length] = 0;
}

/* NSP Box needs a RomFS in the base; an update can be code-only, and the NUP
 * packer merges the base RomFS when it builds an NSP. */
static bool is_base_group(const char *group)
{
    return !strncmp(group, "base", 4) && (group[4] == 0 || group[4] == '/');
}

static int add_layers(OzPlan *plan, const OzRecord *record, const char *group)
{
    OzContent contents[OZ_MAX_CONTENTS];
    int count = 0;
    Result rc = oz_list_contents(record->storage, record, contents, OZ_MAX_CONTENTS, &count);
    if (R_FAILED(rc)) {
        oz_log_result("List content info", rc);
        return -1;
    }
    if (count <= 0) {
        dump_log("Nothing to dump in %s: no Program or Data content\n", group);
        return -1;
    }

    /* Only one content can sit at the layer root, because NSP Box reads
     * exefs/ and romfs/ there and nowhere else. Which one belongs there cannot
     * be settled at this point: asking fsGetProgramId for every content first
     * opens each of them, and on a game card the filesystem service keeps the
     * code mount, which then stalls the first RomFS mount of the very content
     * that was probed (observed as a run that dies right after planning).
     * The PC-side converter reads the NPDM ids from the dumped ExeFS instead
     * and promotes the content that matches the title, so the order written
     * here only has to be stable, not already correct. */
    if (count > 1)
        dump_log("%s has %d contents: content 0 goes to '%s', the rest to numbered "
                 "subdirectories. tools/dump_to_nspbox.py promotes the content whose "
                 "NPDM program id matches the title.\n",
                 group, count, group);

    for (int i = 0; i < count; ++i) {
        if (plan->count >= OZ_MAX_LAYERS) {
            dump_log("Too many contents to dump; stopping the plan here\n");
            return -1;
        }
        OzLayer *layer = &plan->layers[plan->count++];
        memset(layer, 0, sizeof(*layer));
        layer_path(layer->path, sizeof(layer->path), group, (unsigned)i);
        layer_path(layer->name, sizeof(layer->name), group, (unsigned)i);
        layer->version = record->version;
        layer->storage = record->storage;
        layer->content_type = contents[i].content_type;
        layer->attributes = contents[i].attributes;
        layer->program = contents[i].content_type == NcmContentType_Program;
        layer->romfs_required = is_base_group(group);
        layer->content = contents[i];
        dump_log("%s content %d: %s\n", group, i,
                 contents[i].content_type == NcmContentType_Program
                     ? "program (exefs, maybe romfs)"
                     : "data (romfs)");
    }
    return 0;
}

static bool path_has_group(const char *path, const char *group)
{
    size_t len = strlen(group);
    return !strncmp(path, group, len) && (path[len] == '\0' || path[len] == '/');
}

static void sort_versions(OzRecord *records, int count)
{
    for (int i = 1; i < count; ++i)
        for (int j = i; j > 0 && records[j - 1].version < records[j].version; --j) {
            OzRecord swap = records[j - 1];
            records[j - 1] = records[j];
            records[j] = swap;
        }
}

static int build_plan(u64 title, const OzScope *scope, OzPlan *plan)
{
    plan->count = 0;
    char group[48];

    if (scope->base) {
        int found = collect(title, NcmContentMetaType_Application, plan_records, PLAN_RECORDS);
        if (!found)
            dump_log("No installed base content for %016" PRIx64 " (skipping)\n", title);
        else {
            int best = 0;
            for (int i = 1; i < found; ++i)
                if (plan_records[i].version > plan_records[best].version)
                    best = i;
            /* NSP Box finds the base at base/{exefs,romfs}, not under a
               version directory. The version stays in the manifest. */
            snprintf(group, sizeof(group), "base");
            dump_log("Base %016" PRIx64 " v%u on %s\n", plan_records[best].id,
                     plan_records[best].version, oz_storage_name(plan_records[best].storage));
            add_layers(plan, &plan_records[best], group);
        }
    }

    if (scope->updates) {
        int found = collect(title, NcmContentMetaType_Patch, plan_records, PLAN_RECORDS);
        sort_versions(plan_records, found);
        u32 last = 0;
        bool first = true;
        for (int i = 0; i < found; ++i) {
            /* The same version can be installed twice on different storages. */
            if (!first && plan_records[i].version == last)
                continue;
            first = false;
            last = plan_records[i].version;
            snprintf(group, sizeof(group), "updates/%" PRIu32, plan_records[i].version);
            dump_log("Update v%u on %s\n", plan_records[i].version,
                     oz_storage_name(plan_records[i].storage));
            add_layers(plan, &plan_records[i], group);
        }
    }

    if (scope->dlc) {
        int found = collect(title, NcmContentMetaType_AddOnContent, plan_records, PLAN_RECORDS);
        for (int i = 0; i < found; ++i) {
            bool handled = false;
            for (int j = 0; j < i && !handled; ++j)
                handled = plan_records[j].id == plan_records[i].id;
            if (handled)
                continue;
            int best = i;
            for (int j = i + 1; j < found; ++j)
                if (plan_records[j].id == plan_records[i].id &&
                    plan_records[j].version > plan_records[best].version)
                    best = j;
            snprintf(group, sizeof(group), "dlc/%016" PRIx64 "/%" PRIu32,
                     plan_records[best].id, plan_records[best].version);
            dump_log("Add-on content %016" PRIx64 " v%u on %s\n", plan_records[best].id,
                     plan_records[best].version,
                     oz_storage_name(plan_records[best].storage));
            add_layers(plan, &plan_records[best], group);
        }
    }

    if (scope->data_patches) {
        int found = collect(title, NcmContentMetaType_DataPatch, plan_records, PLAN_RECORDS);
        for (int i = 0; i < found; ++i) {
            bool handled = false;
            for (int j = 0; j < i && !handled; ++j)
                handled = plan_records[j].id == plan_records[i].id;
            if (handled)
                continue;
            int best = i;
            for (int j = i + 1; j < found; ++j)
                if (plan_records[j].id == plan_records[i].id &&
                    plan_records[j].version > plan_records[best].version)
                    best = j;
            /* An add-on patch is another Data snapshot for the same add-on.
               NSP Box reads dlc/<id>/<version>/, not dlc/<id>/updates/.
               If this version already exists for the add-on (patches and
               add-ons use independent counters), use the next free number
               for the directory; the real version stays in the manifest. */
            u32 version = plan_records[best].version;
            for (;;) {
                snprintf(group, sizeof(group), "dlc/%016" PRIx64 "/%" PRIu32,
                         plan_records[best].id, version);
                bool clash = false;
                for (int k = 0; k < plan->count && !clash; ++k)
                    clash = path_has_group(plan->layers[k].path, group);
                if (!clash || version == UINT32_MAX)
                    break;
                ++version;
            }
            if (version != plan_records[best].version)
                dump_log("Add-on patch %016" PRIx64 " v%u shares a version with "
                         "another layer; writing to v%u instead\n",
                         plan_records[best].id, plan_records[best].version, version);
            dump_log("Add-on patch %016" PRIx64 " v%u on %s -> %s\n", plan_records[best].id,
                     plan_records[best].version, oz_storage_name(plan_records[best].storage),
                     group);
            add_layers(plan, &plan_records[best], group);
        }
    }

    return plan->count > 0 ? 0 : -1;
}

/* The RomFS mount goes through the filesystem service the same way the ExeFS
 * one goes through the loader; it fails intermittently on a fresh title key and
 * after a long content-manager session. Each retry drops the storage handle
 * first, which is what made the previous attempt fail in the first place. */
#define ROMFS_MOUNT_ATTEMPTS 5

static Result mount_romfs(const OzLayer *layer, const char *content_path)
{
    Result rc = 0;
    for (int attempt = 1; attempt <= ROMFS_MOUNT_ATTEMPTS; ++attempt) {
        /* Logged before the call: if the FS command inside never returns, the
         * log stops here and that is the whole diagnosis. */
        dump_log("RomFS attempt %d/%d for %s\n", attempt, ROMFS_MOUNT_ATTEMPTS,
                 layer->path);
        rc = oz_mount_romfs(content_path, layer->attributes, layer->content_type);
        if (R_SUCCEEDED(rc))
            return 0;

        u32 canonical = rc & 0x3fffff;
        bool es_prepared = false;
        /* The console never had to hand out this title key before; ask ES once. */
        if ((canonical == 0x7d802 || canonical == 0x320002) &&
            R_SUCCEEDED(oz_es_prepare(layer->storage, &layer->content)))
            es_prepared = true;

        if (attempt < ROMFS_MOUNT_ATTEMPTS) {
            dump_log("RomFS attempt %d/%d failed: %08x (%s)%s; retrying with a fresh storage\n",
                     attempt, ROMFS_MOUNT_ATTEMPTS, (unsigned)rc, oz_result_name(rc),
                     es_prepared ? " after ES prepare" : "");
            oz_unmount_romfs();
            svcSleepThread(200000000ULL);
        }
    }
    return rc;
}

/* The loader-root handoff is intermittent on some consoles: the same content
 * may be rejected once and accepted on the next attempt. Each retry therefore
 * asks kaiHEN for a fresh root instead of reusing the rejected session. */
#define EXEFS_MOUNT_ATTEMPTS 5

static Result mount_code(const OzLayer *layer, const char *content_path, u64 program_id)
{
    Result rc = 0;
    for (int attempt = 1; attempt <= EXEFS_MOUNT_ATTEMPTS; ++attempt) {
        rc = oz_mount_exefs(layer->storage, program_id, content_path, layer->attributes);
        if (R_SUCCEEDED(rc))
            return 0;

        u32 canonical = rc & 0x3fffff;
        bool es_prepared = false;
        /* A missing title key is the one failure ES can actually fix. */
        if ((canonical == 0x7d802 || canonical == 0x320002) &&
            R_SUCCEEDED(oz_es_prepare(layer->storage, &layer->content)))
            es_prepared = true;

        if (attempt < EXEFS_MOUNT_ATTEMPTS) {
            dump_log("ExeFS attempt %d/%d failed: %08x (%s)%s; retrying with a fresh loader root\n",
                     attempt, EXEFS_MOUNT_ATTEMPTS, (unsigned)rc, oz_result_name(rc),
                     es_prepared ? " after ES prepare" : "");
            /* Drop the loader session so open_loader() asks kaiHEN for a new
             * root, which is what makes the retry meaningfully different. */
            oz_unmount_exefs();
            svcSleepThread(200000000ULL);
        }
    }
    return rc;
}

/* Returns 0 for a complete layer, 1 for an ExeFS-only one (a code-only update,
 * which the NUP packer accepts because nup_to_nsp merges the base RomFS), and
 * -1 when nothing usable was written. */
static int dump_layer(OzLayer *layer, const char *root)
{
    char directory[FS_MAX_PATH];
    if (snprintf(directory, sizeof(directory), "%s/%s", root, layer->path) >= (int)sizeof(directory)) {
        dump_log("Output path is too long for '%s'\n", layer->path);
        return -1;
    }
    if (ensure_directory(directory)) {
        dump_log("Could not create '%s'\n", directory);
        return -1;
    }

    char content_path[FS_MAX_PATH];
    Result rc = oz_content_path(layer->storage, &layer->content.id,
                                content_path, sizeof(content_path));
    if (R_FAILED(rc)) {
        oz_log_result("Resolve installed content path", rc);
        return -1;
    }

    char destination[FS_MAX_PATH];
    uint64_t now = armTicksToNs(armGetSystemTick());
    bool exefs_done = false;

    /* ExeFS first. It is the half NSP Box needs to identify the layer, and it
     * is also the half that survives when the RomFS of the same content cannot
     * be read: a patch program can be code-only, and romfsMountFromStorage has
     * no way to report that other than IoError. Mounting the RomFS first, as
     * this used to, threw away a perfectly good ExeFS whenever that happened. */
    if (layer->program) {
        u64 program_id = 0;
        rc = oz_program_id(content_path, layer->attributes, &program_id);
        if (R_FAILED(rc)) {
            oz_log_result("Identify program id", rc);
            dump_log("%s: program id is unavailable, ExeFS is skipped\n", layer->path);
        } else {
            layer->program_id = program_id;
            snprintf(stage_text, sizeof(stage_text), "%02u/%02u %.88s exefs",
                     layer_position, layer_total, layer->name);
            now = armTicksToNs(armGetSystemTick());
            rc = mount_code(layer, content_path, program_id);
            if (R_FAILED(rc)) {
                oz_log_result("Mount ExeFS", rc);
                dump_log("%s: ExeFS could not be mounted\n", layer->path);
            } else {
                snprintf(destination, sizeof(destination), "%s/exefs.tar", directory);
                dump_log("Packing ExeFS -> %s.part000000\n", destination);
                ui_begin(stage_text, directory, now);
                present();
                if (archive_tree("code:/", destination, report_progress)) {
                    oz_unmount_exefs();
                    return -1;
                }
                oz_unmount_exefs();
                exefs_done = true;
            }
        }
    }

    snprintf(stage_text, sizeof(stage_text), "%02u/%02u %.88s romfs",
             layer_position, layer_total, layer->name);
    now = armTicksToNs(armGetSystemTick());
    rc = mount_romfs(layer, content_path);
    if (R_FAILED(rc)) {
        oz_log_result("Mount RomFS", rc);
        layer->romfs_missing = true;
        dump_log("%s: no readable RomFS after %d attempts; %s\n", layer->path,
                 ROMFS_MOUNT_ATTEMPTS,
                 layer->romfs_required
                     ? "the base needs one, so this layer is skipped"
                     : "the ExeFS alone is still usable, NSP Box merges the base RomFS");
    } else {
        snprintf(destination, sizeof(destination), "%s/romfs.tar", directory);
        dump_log("Packing RomFS -> %s.part000000\n", destination);
        ui_begin(stage_text, directory, now);
        present();
        if (archive_tree("game:/", destination, report_progress)) {
            oz_unmount_romfs();
            return -1;
        }
        oz_unmount_romfs();
    }

    if (layer->program && !exefs_done)
        return -1;
    if (!layer->program && layer->romfs_missing)
        return -1;
    if (layer->romfs_required && layer->romfs_missing)
        return -1;
    return layer->romfs_missing ? 1 : 0;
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
                /* Control data is optional: a card-only title may not have
                   it, and the screen falls back to the bare title id. */
                (void)oz_nacp_name(titles[at].id, titles[at].name,
                                   sizeof(titles[at].name));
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

static int run_dump(void)
{
    static OzTitle titles[OZ_MAX_TITLES];
    static OzPlan plan;
    int status = 1;
    bool log_open = false;

    Result rc = oz_ncm_open();
    if (R_FAILED(rc)) {
        dump_log("Could not open the content manager: %08x\n", rc);
        return 1;
    }
    rc = oz_nacp_open();
    if (R_FAILED(rc))
        dump_log("Application names are unavailable: %08x\n", rc);

    int count = 0;
    collect_titles(titles, &count);
    if (!count) {
        dump_log("No installed applications were found on this console.\n");
        goto done;
    }
    dump_log("Found %d installed application(s).\n", count);
    qsort(titles, (size_t)count, sizeof(*titles), compare_titles);

    int selected = 0;
    if (!select_title(titles, count, &selected)) {
        status = 0;
        goto done;
    }
    const OzTitle *title = &titles[selected];

    OzScope scope = { true, true, true, true };
    if (!select_scope(title, &scope)) {
        status = 0;
        goto done;
    }
    if (!scope.base && !scope.updates && !scope.dlc && !scope.data_patches) {
        dump_log("Nothing was selected, so no dump was started.\n");
        status = 0;
        goto done;
    }

    if (!fsdevGetDeviceFileSystem("sdmc") && R_FAILED(fsdevMountSdmc())) {
        dump_log("Could not mount the SD card.\n");
        goto done;
    }
    if (ensure_directory("sdmc:/switch/OunceCake") || dump_log_open(LOG_PATH))
        goto done;
    log_open = true;

    dump_log("\n=== OunceCake layer dump: title=%016" PRIx64 " ===\n"
             "scope: base=%d updates=%d dlc=%d dlc-updates=%d\n"
             "Read-only mounts; SD output; uncompressed TAR; 2 GiB parts; 1 MiB I/O.\n",
             title->id, scope.base, scope.updates, scope.dlc, scope.data_patches);

    ui_header(t("planning what to dump...", "正在规划导出内容..."));
    present();
    if (build_plan(title->id, &scope, &plan)) {
        dump_log("Nothing could be planned for this title. Open it once, then retry.\n");
        goto done;
    }
    layer_total = (unsigned)plan.count;
    layer_position = 0;
    layer_skipped = 0;

    if (ensure_directory(OUTPUT_ROOT))
        goto done;
    char title_dir[sizeof(OUTPUT_ROOT) + 1 + 16 + 1 + 10];
    if (create_dump_directory(OUTPUT_ROOT, title->id, title_dir, sizeof(title_dir))) {
        dump_log("Could not create a fresh dump directory: %s\n", strerror(errno));
        goto done;
    }

    char manifest_path[FS_MAX_PATH];
    snprintf(manifest_path, sizeof(manifest_path), "%s/manifest.txt", title_dir);
    manifest = fopen(manifest_path, "w");
    if (manifest) {
        fprintf(manifest, "# OunceCake layer dump\napplication %016" PRIx64 "\n"
                           "scope base=%d updates=%d dlc=%d dlc-updates=%d\n"
                           "# NSP Box layout; each layer line ends with its content version,\n"
                           "# followed by the NPDM program id when the content is a program\n",
                title->id, scope.base, scope.updates, scope.dlc, scope.data_patches);
        fflush(manifest);
    } else {
        dump_log("Could not write %s; the log still has every step.\n", manifest_path);
    }

    unsigned dumped = 0;
    for (int i = 0; i < plan.count; ++i) {
        OzLayer *layer = &plan.layers[i];
        layer_position = (unsigned)i + 1;
        int layer_status = dump_layer(layer, title_dir);
        if (layer_status >= 0) {
            ++dumped;
            dump_log("Layer done: %s%s\n", layer->path,
                     layer_status ? " (ExeFS only)" : "");
            if (manifest && layer->program_id)
                fprintf(manifest, "%s %s v%u npdm %016" PRIx64 "\n",
                        layer_status ? "part" : "ok  ", layer->name,
                        layer->version, layer->program_id);
            else if (manifest)
                fprintf(manifest, "%s %s v%u\n", layer_status ? "part" : "ok  ",
                        layer->name, layer->version);
        } else {
            ++layer_skipped;
            dump_log("Layer skipped: %s\n", layer->path);
            if (manifest)
                fprintf(manifest, "skip %s v%u\n", layer->name, layer->version);
        }
        if (manifest)
            fflush(manifest);
        if (cancelled) {
            dump_log("Cancelled by the player; the remaining layers were left out.\n");
            break;
        }
    }

    dump_log("Finished: %u of %u layer(s) dumped, %u skipped. Output: %s\n",
             dumped, layer_total, layer_skipped, title_dir);
    status = layer_skipped ? 1 : 0;

done:
    if (manifest) {
        fclose(manifest);
        manifest = NULL;
    }
    if (log_open) {
        dump_log_close();
        log_open = false;
    }
    oz_nacp_close();
    oz_ncm_close();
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
    oz_text_init();
    dump_log_set_display(ui_message);
    ui_header(t("Looking for installed applications...", "正在查找已安装的应用..."));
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
