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

/* The scope screen and the protection probe have to agree on the group order;
 * OZ_GROUP_BASE..OZ_GROUP_DATA_PATCHES lines up with the rows. */
_Static_assert(OZ_GROUP_COUNT == SCOPE_ROWS, "scope rows must match the groups");

static PadState pad;
static Framebuffer framebuffer;
static FILE *manifest;
static char stage_text[112];
static unsigned layer_position, layer_total, layer_skipped;
static bool cancelled;
static OzRecord plan_records[PLAN_RECORDS];

/* What the last dump attempt of a title actually did, one mark per group. This
 * is the only evidence of extractability there is: whether a keyed content can
 * be read depends on the console's mood, not on the content's metadata. */
#define RESULTS_PATH "sdmc:/switch/OunceCake/results.txt"
#define RESULT_OK 'o'
#define RESULT_BLOCKED 'b'
#define RESULT_ABSENT '.'
#define RESULT_NONE '-'

typedef struct {
    u64 id;
    char mark[OZ_GROUP_COUNT];
} OzResult;

static OzResult results[OZ_MAX_TITLES];
static int result_count;

static OzResult *result_find(u64 id)
{
    for (int i = 0; i < result_count; ++i)
        if (results[i].id == id)
            return &results[i];
    return NULL;
}

/* "<title id hex> <one mark per group>", e.g. "0100abcdef000000 ob--". A whole
 * missing file just means nothing has been tried on this console yet. */
static void results_load(void)
{
    FILE *file = fopen(RESULTS_PATH, "r");
    if (!file)
        return;
    char line[64];
    while (result_count < OZ_MAX_TITLES && fgets(line, sizeof(line), file)) {
        unsigned long long id = 0;
        char mark[16] = { 0 };
        if (sscanf(line, "%llx %15s", &id, mark) != 2)
            continue;
        OzResult *result = &results[result_count++];
        memset(result, 0, sizeof(*result));
        result->id = id;
        for (int g = 0; g < OZ_GROUP_COUNT; ++g)
            result->mark[g] = mark[g] ? mark[g] : RESULT_NONE;
    }
    fclose(file);
}

static void results_save(void)
{
    FILE *file = fopen(RESULTS_PATH, "w");
    if (!file)
        return;
    fprintf(file, "# title id, then one mark per group: %c worked, %c refused, %c unknown\n",
            RESULT_OK, RESULT_BLOCKED, RESULT_NONE);
    for (int i = 0; i < result_count; ++i) {
        fprintf(file, "%016llx ", (unsigned long long)results[i].id);
        fwrite(results[i].mark, 1, OZ_GROUP_COUNT, file);
        fputc('\n', file);
    }
    fclose(file);
}

static void result_set(u64 id, int group, char mark)
{
    if (group < 0 || group >= OZ_GROUP_COUNT)
        return;
    OzResult *result = result_find(id);
    if (!result) {
        if (result_count >= OZ_MAX_TITLES)
            return;
        result = &results[result_count++];
        memset(result, 0, sizeof(*result));
        result->id = id;
        for (int g = 0; g < OZ_GROUP_COUNT; ++g)
            result->mark[g] = RESULT_NONE;
    }
    result->mark[group] = mark;
}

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

/* Both selection screens need a verdict before the record helpers they are
 * built on are defined further down. */
static void probe_protection(u64 title, OzProtection *out);
static const char *verdict_text(OzVerdict verdict, bool short_form);

static bool select_title(const OzTitle *titles, int count, int *selected,
                         OzProtection *out)
{
    char note[48], verdict_line[64];
    OzProtection protection;
    u64 probed = 0;
    bool have_probe = false;

    while (appletMainLoop()) {
        u64 id = titles[*selected].id;

        /* One probe per title, not per redraw: collect() walks every content
         * metadata database, which is affordable once and not per frame. */
        if (!have_probe || probed != id) {
            probe_protection(id, &protection);
            probed = id;
            have_probe = true;
        }

        /* The base speaks for the title. A cartridge's base has no record in the
         * content manager at all, but the card itself is readable by definition. */
        OzVerdict verdict = OzVerdictUntested;
        bool cartridge = (titles[*selected].storages &
                          (1u << oz_storage_slot(OZ_STORAGE_GAME_CARD))) != 0;
        if (!protection.present[OZ_GROUP_BASE] && cartridge) {
            verdict = OzVerdictExportable;
        } else {
            for (int group = 0; group < OZ_GROUP_COUNT; ++group)
                if (protection.present[group]) {
                    verdict = protection.verdict[group];
                    break;
                }
        }

        storage_note(titles[*selected].storages, note, sizeof(note));
        snprintf(verdict_line, sizeof(verdict_line), "%s", verdict_text(verdict, false));
        ui_title(id, titles[*selected].version, titles[*selected].name,
                 note, *selected, count);
        ui_facts(verdict_line, verdict == OzVerdictBlocked);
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
            if ((buttons & HidNpadButton_A) || touch == UiStart) {
                *out = protection;
                return true;
            }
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

static bool select_scope(const OzTitle *title, const OzProtection *protection,
                         OzScope *scope)
{
    bool enabled[SCOPE_ROWS] = { true, true, true, true };
    const char *marks[SCOPE_ROWS];
    int tone[SCOPE_ROWS];
    char note[48];

    for (int row = 0; row < SCOPE_ROWS; ++row) {
        marks[row] = protection->present[row]
                         ? verdict_text(protection->verdict[row], true)
                         : t("-", "无");
        tone[row] = !protection->present[row] ? UI_TONE_MUTED
                    : protection->verdict[row] == OzVerdictExportable ? UI_TONE_OK
                    : protection->verdict[row] == OzVerdictBlocked  ? UI_TONE_WARN
                                                                    : UI_TONE_MUTED;
    }

    snprintf(note, sizeof(note), "%016" PRIx64 "%s", title->id,
             t(" - A toggles a row", ""));

    while (appletMainLoop()) {
        ui_scope(note, enabled, SCOPE_ROWS, marks, tone);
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

/* Reads one content for real: mount, do not pack, unmount. This is the only
 * honest test of extractability, because the console hands the key over (or
 * does not) at mount time, and nothing in the metadata says which way it went. */
static bool content_readable(u8 storage, const OzContent *content)
{
    char path[FS_MAX_PATH];
    if (R_FAILED(oz_content_path(storage, &content->id, path, sizeof(path))))
        return false;

    if (content->content_type != NcmContentType_Program) {
        if (R_FAILED(oz_mount_romfs(path, content->attributes, content->content_type)))
            return false;
        oz_unmount_romfs();
        return true;
    }

    u64 program_id = 0;
    if (R_FAILED(oz_program_id(path, content->attributes, &program_id)))
        return false;
    if (R_FAILED(oz_mount_exefs(storage, program_id, path, content->attributes)))
        return false;
    oz_unmount_exefs();
    return true;
}

/* One content is enough: everything under one meta record shares a rights id,
 * so it shares a key too. Data is tried first because a code-only update has no
 * RomFS of its own, and the RomFS mount is the cheaper of the two anyway. */
static bool group_readable(u8 storage, const OzContent *contents, int count)
{
    for (int i = 0; i < count; ++i)
        if (contents[i].content_type != NcmContentType_Program &&
            content_readable(storage, &contents[i]))
            return true;

    /* A key that ES has simply not prepared yet is not a refusal, and a dump
     * would still succeed on it. One ES request plus one retry separates the
     * two: a dump retries five times because it is about to read gigabytes, the
     * scan only needs a verdict. */
    bool worth_retrying = false;
    for (int i = 0; i < count && !worth_retrying; ++i)
        if (contents[i].content_type != NcmContentType_Program)
            worth_retrying = oz_es_prepare(storage, &contents[i]);
    if (worth_retrying)
        for (int i = 0; i < count; ++i)
            if (contents[i].content_type != NcmContentType_Program &&
                content_readable(storage, &contents[i]))
                return true;

    for (int i = 0; i < count; ++i)
        if (contents[i].content_type == NcmContentType_Program &&
            content_readable(storage, &contents[i]))
            return true;
    return false;
}

/* Decides, per group, whether the bytes can actually be read. `try_mounts` is
 * set by the startup scan, which can afford one mount per title; the title
 * screen leaves it off and reads the record instead, so moving the cursor stays
 * instant. The record selection is build_plan's either way. */
static void probe_title(u64 title, OzProtection *out, bool try_mounts)
{
    static const u8 meta_types[OZ_GROUP_COUNT] = {
        NcmContentMetaType_Application,
        NcmContentMetaType_Patch,
        NcmContentMetaType_AddOnContent,
        NcmContentMetaType_DataPatch,
    };

    memset(out, 0, sizeof(*out));

    for (int group = 0; group < OZ_GROUP_COUNT; ++group) {
        int found = collect(title, meta_types[group], plan_records, PLAN_RECORDS);
        if (found <= 0)
            continue;

        int best = 0;
        for (int i = 1; i < found; ++i)
            if (plan_records[i].version > plan_records[best].version)
                best = i;

        OzContent contents[OZ_MAX_CONTENTS];
        int count = 0;
        if (R_FAILED(oz_list_contents(plan_records[best].storage, &plan_records[best],
                                      contents, OZ_MAX_CONTENTS, &count)) ||
            count <= 0)
            continue;

        out->present[group] = true;
        out->storage[group] = plan_records[best].storage;

        /* Every content of the group has to be readable as it is; one keyed
         * content makes the whole group wait for ES. Checking only the first
         * one reported a mixed group as plain. */
        bool direct = true;
        for (int c = 0; c < count && direct; ++c) {
            OzEncryption encryption = OzEncUnknown;
            if (R_FAILED(oz_content_encryption(plan_records[best].storage, &contents[c],
                                              &encryption)))
                encryption = OzEncUnknown;
            direct = encryption == OzEncPlain || encryption == OzEncGameCard;
        }

        if (direct) {
            out->verdict[group] = OzVerdictExportable;
            continue;
        }

        /* The scan settles the question by trying; the screen, which must not
         * mount anything, can only repeat what that attempt found. */
        if (try_mounts) {
            out->verdict[group] = group_readable(plan_records[best].storage, contents,
                                                 count)
                                      ? OzVerdictExportable
                                      : OzVerdictBlocked;
            continue;
        }

        /* Nothing about a keyed content says whether the console will hand the
         * key over, so this start's scan is the only evidence there is; the
         * record it left behind is what the screen reads. */
        const OzResult *result = result_find(title);
        char mark = result ? result->mark[group] : RESULT_NONE;
        out->verdict[group] = mark == RESULT_OK    ? OzVerdictExportable
                              : mark == RESULT_BLOCKED ? OzVerdictBlocked
                                                       : OzVerdictUntested;
    }
}

/* The title screen's read-only view: metadata plus whatever the record says. */
static void probe_protection(u64 title, OzProtection *out)
{
    probe_title(title, out, false);
}

/* Settles every title before the list is drawn, so the screen can say "yes" or
 * "no" without the player trying a dump first. The answer is a property of the
 * console at this moment, not of the title: a key that an earlier dump left
 * prepared, a storage that was swapped, a sysmodule update that changed what is
 * refused — so the whole list is measured again on every start instead of being
 * trusted from the previous run. B stops the rest; what was measured is kept. */
static void scan_titles(const OzTitle *titles, int count)
{
    if (count <= 0)
        return;

    char stage[112];
    int done = 0;
    for (int i = 0; i < count; ++i) {
        if (!appletMainLoop()) {
            dump_log("The console asked to stop; the scan ended at %d of %d.\n", done, count);
            break;
        }

        ++done;
        snprintf(stage, sizeof(stage),
                 t("checking what can be read: %d/%d  %.58s",
                   "正在检查能否导出：%d/%d  %.58s"),
                 done, count, titles[i].name);
        ui_header(stage);
        present();

        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B) {
            dump_log("Scan stopped at %d of %d; the rest keeps its last answer.\n", done, count);
            break;
        }

        /* Cleared first: if this title is interrupted midway, it reads as
         * untested rather than as last run's answer. */
        for (int group = 0; group < OZ_GROUP_COUNT; ++group)
            result_set(titles[i].id, group, RESULT_NONE);

        OzProtection protection;
        probe_title(titles[i].id, &protection, true);
        for (int group = 0; group < OZ_GROUP_COUNT; ++group) {
            if (!protection.present[group]) {
                result_set(titles[i].id, group, RESULT_ABSENT);
                continue;
            }
            result_set(titles[i].id, group,
                       protection.verdict[group] == OzVerdictBlocked ? RESULT_BLOCKED
                                                                     : RESULT_OK);
        }

        /* A cartridge's base is not in the content manager, so the probe above
         * finds no base for it. The card is readable by definition. */
        if (!protection.present[OZ_GROUP_BASE] &&
            (titles[i].storages & (1u << oz_storage_slot(OZ_STORAGE_GAME_CARD))))
            result_set(titles[i].id, OZ_GROUP_BASE, RESULT_OK);

        /* Written per title, so a power cut mid-scan does not lose the work. */
        results_save();
    }
}

/* The interface's single verdict line. Encryption is deliberately not shown:
 * every Shop content is encrypted, so saying so is the same sentence on every
 * digital title and reads like a warning when it is just the format. The only
 * thing that varies, and the only thing the player acts on, is whether the
 * bytes actually came out. */
static const char *verdict_text(OzVerdict verdict, bool short_form)
{
    switch (verdict) {
    case OzVerdictExportable:
        return short_form ? t("yes", "可导出")
                          : t("Extract: available", "导出：可导出");
    case OzVerdictBlocked:
        return short_form ? t("refused", "被拒")
                          : t("Extract: refused", "导出：被拒");
    case OzVerdictUntested:
    default:
        return short_form ? t("unchecked", "未检测")
                          : t("Extract: not checked yet", "导出：尚未检测");
    }
}

/* Builds "group" or "group/<slot>". Written with memcpy rather than snprintf:
 * the layer lives in the same static plan the group name is derived from, and
 * GCC's -Wrestrict cannot see that they never overlap once inlined. */static void layer_path(char *out, size_t size, const char *group, unsigned slot)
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

static int add_layers(OzPlan *plan, const OzRecord *record, const char *group,
                      u8 group_index)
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
        layer->group = group_index;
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
            add_layers(plan, &plan_records[best], group, OZ_GROUP_BASE);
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
            add_layers(plan, &plan_records[i], group, OZ_GROUP_UPDATES);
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
            add_layers(plan, &plan_records[best], group, OZ_GROUP_DLC);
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
            add_layers(plan, &plan_records[best], group, OZ_GROUP_DATA_PATCHES);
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
        /* The console never had to hand out this title key before; ask ES once.
         * When ES declines, the next attempt would repeat this exact request
         * and fail identically, so the layer is given up on here instead of
         * four more times. */
        if (canonical == 0x7d802 || canonical == 0x320002) {
            if (!oz_es_prepare(layer->storage, &layer->content))
                return rc;
            es_prepared = true;
        }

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
        /* A missing title key is the one failure ES can actually fix. A refusal
         * from ES is final, though: the same loader root would be handed a
         * content it just declined to license. */
        if (canonical == 0x7d802 || canonical == 0x320002) {
            if (!oz_es_prepare(layer->storage, &layer->content))
                return rc;
            es_prepared = true;
        }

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
    OzProtection protection;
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

    /* The title screen reports what the previous attempt on this title did, so
     * the card has to be up before it is drawn. A missing card is not fatal
     * yet: the screen just has nothing to report. */
    bool sd_ready = fsdevGetDeviceFileSystem("sdmc") != NULL;
    if (!sd_ready && R_SUCCEEDED(fsdevMountSdmc()))
        sd_ready = true;
    if (sd_ready && !ensure_directory("sdmc:/switch/OunceCake"))
        results_load();

    /* One mount per title that has never been decided, before the list is shown. */
    scan_titles(titles, count);

    int selected = 0;
    if (!select_title(titles, count, &selected, &protection)) {
        status = 0;
        goto done;
    }
    const OzTitle *title = &titles[selected];

    OzScope scope = { true, true, true, true };
    if (!select_scope(title, &protection, &scope)) {
        status = 0;
        goto done;
    }
    if (!scope.base && !scope.updates && !scope.dlc && !scope.data_patches) {
        dump_log("Nothing was selected, so no dump was started.\n");
        status = 0;
        goto done;
    }

    if (!sd_ready) {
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
    bool group_seen[OZ_GROUP_COUNT] = { false };
    bool group_failed[OZ_GROUP_COUNT] = { false };
    for (int i = 0; i < plan.count; ++i) {
        OzLayer *layer = &plan.layers[i];
        layer_position = (unsigned)i + 1;
        if (layer->group < OZ_GROUP_COUNT)
            group_seen[layer->group] = true;
        int layer_status = dump_layer(layer, title_dir);
        if (layer_status < 0 && layer->group < OZ_GROUP_COUNT)
            group_failed[layer->group] = true;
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

    /* Remember what each group did, so the next visit to the title screen can
     * answer "can this come out" with evidence instead of a guess. A cancelled
     * run records nothing: the groups it never reached did not fail. */
    if (!cancelled) {
        for (int g = 0; g < OZ_GROUP_COUNT; ++g)
            if (group_seen[g])
                result_set(title->id, g, group_failed[g] ? RESULT_BLOCKED : RESULT_OK);
        results_save();
    }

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
