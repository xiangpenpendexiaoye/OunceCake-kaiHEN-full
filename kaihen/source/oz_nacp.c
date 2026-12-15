#include "oz.h"
#include "log.h"
#include "oz_text.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>
#include <zlib.h>

/*
 * Reads the control data (NACP) that every installed title carries, so the
 * title screen can show the application name next to the raw title id.
 *
 * NACP holds one NacpLanguageEntry per language. Since 21.0.0 the array may
 * be stored as raw DEFLATE instead of 16 plain entries (titles_data_format),
 * so the parser inflates it first; older consoles take the plain path.
 */

#define NACP_ENTRY_BYTES 0x300 /* name[0x200] + author[0x100] */
#define NACP_ENTRIES 32        /* the compressed form may hold 32 entries */

static bool initialized;
static NsApplicationControlData *control;
static NacpLanguageEntry *inflated;

/* NACP orders languages independently of the console's SetLanguage values. */
static int nacp_index(int language)
{
    switch (language) {
    case SetLanguage_JA: return 2;
    case SetLanguage_ENUS: return 0;
    case SetLanguage_ENGB: return 1;
    case SetLanguage_FR: return 3;
    case SetLanguage_DE: return 4;
    case SetLanguage_ES: return 6;
    case SetLanguage_ES419: return 5;
    case SetLanguage_IT: return 7;
    case SetLanguage_NL: return 8;
    case SetLanguage_FRCA: return 9;
    case SetLanguage_PT: return 10;
    case SetLanguage_PTBR: return 15;
    case SetLanguage_RU: return 11;
    case SetLanguage_KO: return 12;
    case SetLanguage_ZHTW:
    case SetLanguage_ZHHANT: return 13;
    case SetLanguage_ZHCN:
    case SetLanguage_ZHHANS: return 14;
    default: return 0;
    }
}

Result oz_nacp_open(void)
{
    if (initialized)
        return 0;

    Result rc = nsInitialize();
    if (R_FAILED(rc) && R_VALUE(rc) != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return rc;

    control = malloc(sizeof(*control));
    inflated = malloc(NACP_ENTRIES * sizeof(*inflated));
    if (!control || !inflated) {
        free(control);
        free(inflated);
        control = NULL;
        inflated = NULL;
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    initialized = true;
    return 0;
}

void oz_nacp_close(void)
{
    free(control);
    free(inflated);
    control = NULL;
    inflated = NULL;
    if (initialized)
        nsExit();
    initialized = false;
}

/* Returns the language array and its entry count, or 0 when unreadable. */
static int entries_of(const NacpStruct *nacp, const NacpLanguageEntry **out)
{
    if (nacp->titles_data_format == 0) {
        *out = nacp->lang_data.lang;
        return 16;
    }

    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    if (inflateInit2(&stream, -15) != Z_OK)
        return 0;

    stream.next_in = (Bytef *)nacp->lang_data.compressed_data.buffer;
    stream.avail_in = nacp->lang_data.compressed_data.buffer_size;
    stream.next_out = (Bytef *)inflated;
    stream.avail_out = NACP_ENTRIES * sizeof(*inflated);

    int status = inflate(&stream, Z_FINISH);
    uLong produced = stream.total_out;
    inflateEnd(&stream);
    if (status != Z_STREAM_END)
        return 0;

    int count = (int)(produced / NACP_ENTRY_BYTES);
    if (count > NACP_ENTRIES)
        count = NACP_ENTRIES;
    *out = inflated;
    return count;
}

/*
 * Prefers the console language, then English, then Japanese, and finally any
 * entry whose glyphs the bitmap font can draw. Names that would render as a
 * row of question marks are skipped.
 */
static const char *pick_name(const NacpLanguageEntry *entries, int count, int want)
{
    static const int fallback[] = { 0, 1, 2 };

    if (want >= 0 && want < count && entries[want].name[0] &&
        oz_text_covers(entries[want].name))
        return entries[want].name;

    for (unsigned i = 0; i < sizeof(fallback) / sizeof(*fallback); ++i)
        if (fallback[i] < count && entries[fallback[i]].name[0] &&
            oz_text_covers(entries[fallback[i]].name))
            return entries[fallback[i]].name;

    for (int i = 0; i < count; ++i)
        if (entries[i].name[0] && oz_text_covers(entries[i].name))
            return entries[i].name;
    return NULL;
}

/* The icons inside a control NCA, one file per language. Any of them is the JPEG
 * the console shows, so the first that exists is enough. */
static const char *const control_icons[] = {
    "game:/control/icon_AmericanEnglish.dat",
    "game:/control/icon_Japanese.dat",
    "game:/control/icon_Chinese.dat",
    "game:/control/icon_BritishEnglish.dat",
    "game:/control/icon_French.dat",
    "game:/control/icon_German.dat",
    "game:/control/icon_Korean.dat",
};

/* Reads one file out of the mounted control filesystem into buf. */
static bool read_mounted_file(const char *source, void *buf, size_t cap, size_t *got)
{
    *got = 0;
    FILE *in = fopen(source, "rb");
    if (!in)
        return false;
    size_t n = fread(buf, 1, cap, in);
    fclose(in);
    *got = n;
    return n > 0;
}

/*
 * Fallback for a title the application manager will not answer for: mount the
 * title's control NCA and read control.nacp plus an icon straight out of it.
 *
 * ns answers 0x5010 for card titles on this console ("control
 * title=01007EF00011E000 result=0x00005010"), which is why the title list had
 * nothing but ids to show. fs opens a control NCA as filesystem type 3, the
 * same number the parent tool passes for this job (engine/mounts.cjs maps
 * control -> 3).
 */
static Result control_from_nca(u64 title_id, NacpStruct *nacp, void *icon, size_t icon_cap,
                               size_t *icon_size)
{
    Result last = MAKERESULT(Module_Libnx, LibnxError_BadInput);

    for (int slot = 0; slot < (int)oz_storage_count(); ++slot) {
        u8 storage = oz_storage_id(slot);
        OzRecord *records = NULL;
        int count = 0;
        if (R_FAILED(oz_list_records(storage, NcmContentMetaType_Application, &records, &count)))
            continue;

        for (int i = 0; i < count; ++i) {
            if (!oz_record_matches(title_id, &records[i]))
                continue;

            OzContent content;
            if (R_FAILED(oz_control_content(storage, &records[i], 0, &content)))
                continue;

            char content_path[FS_MAX_PATH];
            if (R_FAILED(oz_content_path(storage, &content.id, content_path,
                                         sizeof(content_path))))
                continue;

            last = oz_mount_romfs_typed(content_path, content.attributes, 3);
            if (R_FAILED(last))
                continue;

            size_t got = 0;
            bool ok = read_mounted_file("game:/control.nacp", nacp, sizeof(*nacp), &got) &&
                      got == sizeof(*nacp);
            if (ok && icon && icon_cap)
                for (unsigned k = 0; k < sizeof(control_icons) / sizeof(*control_icons); ++k) {
                    size_t icon_got = 0;
                    if (read_mounted_file(control_icons[k], icon, icon_cap, &icon_got)) {
                        if (icon_size)
                            *icon_size = icon_got;
                        break;
                    }
                }
            oz_unmount_romfs();
            if (ok) {
                free(records);
                return 0;
            }
        }
        free(records);
    }
    return last;
}

Result oz_control_read(u64 title_id, NacpStruct *nacp, void *icon, size_t icon_cap,
                       size_t *icon_size)
{
    if (icon_size)
        *icon_size = 0;
    if (!initialized || !nacp)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    static const NsApplicationControlSource sources[] = {
        NsApplicationControlSource_Storage,
        NsApplicationControlSource_CacheOnly,
        NsApplicationControlSource_StorageOnly,
    };
    u64 actual = 0;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    for (unsigned i = 0; i < sizeof(sources) / sizeof(*sources); ++i) {
        actual = 0;
        rc = nsGetApplicationControlData(sources[i], title_id, control, sizeof(*control), &actual);
        if (R_SUCCEEDED(rc))
            break;
    }

    if (R_SUCCEEDED(rc) && actual >= sizeof(control->nacp)) {
        memcpy(nacp, &control->nacp, sizeof(*nacp));
        if (icon && icon_cap && actual > sizeof(control->nacp)) {
            size_t avail = (size_t)actual - sizeof(control->nacp);
            if (avail > sizeof(control->icon))
                avail = sizeof(control->icon);
            if (avail > icon_cap)
                avail = icon_cap;
            memcpy(icon, control->icon, avail);
            if (icon_size)
                *icon_size = avail;
        }
        return 0;
    }

    return control_from_nca(title_id, nacp, icon, icon_cap, icon_size);
}

Result oz_nacp_name(u64 title_id, char *out, size_t size)
{
    if (size)
        out[0] = 0;
    if (!initialized || !size)
        return 0;

    static NacpStruct nacp;
    Result rc = oz_control_read(title_id, &nacp, NULL, 0, NULL);
    if (R_FAILED(rc))
        return rc;

    const NacpLanguageEntry *entries = NULL;
    int count = entries_of(&nacp, &entries);
    if (!entries || count <= 0)
        return 0;

    const char *name = pick_name(entries, count, nacp_index(oz_text_language()));
    if (name)
        snprintf(out, size, "%s", name);
    return 0;
}

/* Copies one file out of a mounted filesystem into the export directory. The
 * buffer is static, not on the stack: a NACP is 16 KiB and an icon 128 KiB, and
 * only one file is copied at a time. */
static Result copy_mounted_file(const char *source, const char *destination, bool *copied)
{
    static char buffer[0x8000];
    *copied = false;

    FILE *in = fopen(source, "rb");
    if (!in)
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    FILE *out = fopen(destination, "wb");
    if (!out) {
        fclose(in);
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }

    bool ok = true;
    for (;;) {
        size_t got = fread(buffer, 1, sizeof(buffer), in);
        if (!got)
            break;
        if (fwrite(buffer, 1, got, out) != got) {
            ok = false;
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0)
        ok = false;
    *copied = ok;
    return ok ? 0 : MAKERESULT(Module_Libnx, LibnxError_IoError);
}

/*
 * Fallback for a title the application manager will not answer for: mount the
 * title's control NCA and copy control.nacp plus an icon straight out of it.
 *
 * fs opens a control NCA as filesystem type 3, the same number the parent tool
 * passes for this job (engine/mounts.cjs maps control -> 3).
 */
static Result save_from_control_nca(u64 title_id, const char *dir, char *from, size_t from_size)
{
    Result last = MAKERESULT(Module_Libnx, LibnxError_BadInput);

    for (int slot = 0; slot < (int)oz_storage_count(); ++slot) {
        u8 storage = oz_storage_id(slot);
        OzRecord *records = NULL;
        int count = 0;
        if (R_FAILED(oz_list_records(storage, NcmContentMetaType_Application, &records, &count)))
            continue;

        for (int i = 0; i < count; ++i) {
            if (!oz_record_matches(title_id, &records[i]))
                continue;

            OzContent content;
            if (R_FAILED(oz_control_content(storage, &records[i], 0, &content)))
                continue;

            char content_path[FS_MAX_PATH];
            if (R_FAILED(oz_content_path(storage, &content.id, content_path,
                                         sizeof(content_path))))
                continue;

            last = oz_mount_romfs_typed(content_path, content.attributes, 3);
            if (R_FAILED(last))
                continue;

            char destination[FS_MAX_PATH];
            bool copied = false;
            int written = snprintf(destination, sizeof(destination), "%s/%016llx.nacp", dir,
                                   (unsigned long long)title_id);
            last = written > 0 && (size_t)written < sizeof(destination)
                 ? copy_mounted_file("game:/control.nacp", destination, &copied)
                 : MAKERESULT(Module_Libnx, LibnxError_BadInput);

            if (R_SUCCEEDED(last) && copied) {
                written = snprintf(destination, sizeof(destination), "%s/%016llx.jpg", dir,
                                   (unsigned long long)title_id);
                if (written > 0 && (size_t)written < sizeof(destination))
                    for (unsigned k = 0; k < sizeof(control_icons) / sizeof(*control_icons); ++k) {
                        bool have_icon = false;
                        if (R_SUCCEEDED(copy_mounted_file(control_icons[k], destination,
                                                         &have_icon)) && have_icon)
                            break;
                    }
                oz_unmount_romfs();
                snprintf(from, from_size, "%s", oz_storage_name(storage));
                free(records);
                return 0;
            }

            oz_unmount_romfs();
        }
        free(records);
    }
    return last;
}

/*
 * Writes the console's own control data for title_id into dir: the whole
 * 0x4000 ApplicationControlProperty followed by the 0x20000 icon. The bytes are
 * copied verbatim, so a .nup built from an export can carry the title's real
 * NACP (save sizes, cache and temporary storage, language list, startup user
 * account) instead of one synthesised from defaults.
 *
 * The console may store the language array deflated (titles_data_format); that
 * form is copied as it is, because the console reads it back the same way.
 */
Result oz_nacp_save(u64 title_id, const char *dir)
{
    if (!initialized || !control || !dir)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    /* The application manager hands over the NACP and the icon in one buffer, so
     * ask it first. It refuses for an id it holds no control record for (a
     * cartridge-only title, or one installed outside its database); CacheOnly
     * and StorageOnly cover a title whose cache and storage disagree. */
    static const NsApplicationControlSource sources[] = {
        NsApplicationControlSource_Storage,
        NsApplicationControlSource_CacheOnly,
        NsApplicationControlSource_StorageOnly,
    };
    u64 actual = 0;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    for (unsigned i = 0; i < sizeof(sources) / sizeof(*sources); ++i) {
        actual = 0;
        rc = nsGetApplicationControlData(sources[i], title_id, control, sizeof(*control),
                                         &actual);
        if (R_SUCCEEDED(rc))
            break;
        oz_log_result("control data", rc);
    }

    size_t nacp_bytes = sizeof(control->nacp);
    if (R_SUCCEEDED(rc) && actual >= nacp_bytes) {
        char path[FS_MAX_PATH];
        int written = snprintf(path, sizeof(path), "%s/%016llx.nacp", dir,
                               (unsigned long long)title_id);
        if (written <= 0 || (size_t)written >= sizeof(path))
            return MAKERESULT(Module_Libnx, LibnxError_BadInput);

        FILE *out = fopen(path, "wb");
        if (!out)
            return MAKERESULT(Module_Libnx, LibnxError_IoError);
        bool ok = fwrite(&control->nacp, 1, nacp_bytes, out) == nacp_bytes;
        if (fclose(out) != 0)
            ok = false;
        if (!ok)
            return MAKERESULT(Module_Libnx, LibnxError_IoError);

        /* The icon is optional: a title may declare none, and actual then stops
         * right after the NACP. */
        if (actual < nacp_bytes + sizeof(control->icon))
            return 0;

        written = snprintf(path, sizeof(path), "%s/%016llx.jpg", dir,
                           (unsigned long long)title_id);
        if (written <= 0 || (size_t)written >= sizeof(path))
            return MAKERESULT(Module_Libnx, LibnxError_BadInput);
        out = fopen(path, "wb");
        if (!out)
            return MAKERESULT(Module_Libnx, LibnxError_IoError);
        ok = fwrite(control->icon, 1, sizeof(control->icon), out) == sizeof(control->icon);
        if (fclose(out) != 0)
            ok = false;
        return ok ? 0 : MAKERESULT(Module_Libnx, LibnxError_IoError);
    }

    /* Nothing from the application manager: read the control NCA itself. */
    char from[16] = "";
    rc = save_from_control_nca(title_id, dir, from, sizeof(from));
    if (R_SUCCEEDED(rc))
        dump_log("control data read from %s for %016llx\n", from,
                 (unsigned long long)title_id);
    return rc;
}

/* ------------------------------------------------------------------------- *
 * Control data for a NUP meta block (NUP SPEC section 5)
 * ------------------------------------------------------------------------- */

static bool is_icon_name(const char *name)
{
    size_t length = strlen(name);
    return length > 9 && !strncmp(name, "icon_", 5) && !strcmp(name + length - 4, ".dat");
}

static void collect_control_icons(const char *directory, OzControl *out)
{
    DIR *dir = opendir(directory);
    if (!dir)
        return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && out->icon_count < OZ_MAX_CONTROL_ICONS) {
        if (!is_icon_name(entry->d_name))
            continue;
        char path[FS_MAX_PATH];
        /* directory may already end in '/': "game:/" + "icon_x" must not
           become "game://icon_x", which the filesystem does not resolve. */
        size_t length = strlen(directory);
        int written = snprintf(path, sizeof(path), "%s%s%s", directory,
                               length && directory[length - 1] == '/' ? "" : "/",
                               entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path))
            continue;
        struct stat info;
        if (stat(path, &info) != 0 || info.st_size <= 0 || info.st_size > 8 * 1024 * 1024)
            continue;
        FILE *file = fopen(path, "rb");
        if (!file)
            continue;
        uint8_t *data = malloc((size_t)info.st_size);
        size_t got = data ? fread(data, 1, (size_t)info.st_size, file) : 0;
        fclose(file);
        if (!data || got != (size_t)info.st_size) {
            free(data);
            continue;
        }
        OzControlIcon *icon = &out->icons[out->icon_count++];
        memset(icon, 0, sizeof(*icon));
        icon->data = data;
        icon->size = got;
        size_t language = strlen(entry->d_name) - 9;
        if (language >= sizeof(icon->language))
            language = sizeof(icon->language) - 1;
        memcpy(icon->language, entry->d_name + 5, language);
        icon->language[language] = 0;
    }
    closedir(dir);
    dump_log("control icons in %s: %d\n", directory, out->icon_count);
}

/*
 * Reads a record's control NCA: control.nacp (when `want_nacp`), and every icon
 * the NCA holds (when none has been collected yet). `id_offset` picks which
 * program's Control to read when the record holds one per program (a Switch 2
 * Edition does).
 *
 * The update record's control carries the NACP but not always the icon files,
 * while the base record's control is the one with the icon_*.dat set, so the
 * caller walks both.
 */
static bool control_from_record(u8 storage, const OzRecord *record, u8 id_offset,
                                OzControl *out, bool want_nacp)
{
    OzContent content;
    if (R_FAILED(oz_control_content(storage, record, id_offset, &content)))
        return false;
    char content_path[FS_MAX_PATH];
    if (R_FAILED(oz_content_path(storage, &content.id, content_path, sizeof(content_path))))
        return false;
    if (R_FAILED(oz_mount_romfs_typed(content_path, content.attributes, 3)))
        return false;

    bool ok = true;
    if (want_nacp) {
        size_t got = 0;
        ok = read_mounted_file("game:/control.nacp", &out->nacp, sizeof(out->nacp), &got) &&
             got == sizeof(out->nacp);
    }
    if (ok && out->icon_count == 0) {
        /* The control NCA keeps its icons under control/; both that directory
         * and the root are looked at so no icon is left behind. */
        collect_control_icons("game:/control", out);
        collect_control_icons("game:/", out);
    }
    oz_unmount_romfs();
    return ok;
}

Result oz_control_load_program(u64 title_id, u8 id_offset, OzControl *out)
{
    if (!initialized || !out)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    memset(out, 0, sizeof(*out));

    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (id_offset == 0) {
        /* Only the application's own control is something ns knows about; a
         * Switch 2 program's control (id offset 1) has to come from its NCA. */
        static const NsApplicationControlSource sources[] = {
            NsApplicationControlSource_Storage,
            NsApplicationControlSource_CacheOnly,
            NsApplicationControlSource_StorageOnly,
        };
        u64 actual = 0;
        for (unsigned i = 0; i < sizeof(sources) / sizeof(*sources); ++i) {
            actual = 0;
            rc = nsGetApplicationControlData(sources[i], title_id, control, sizeof(*control),
                                             &actual);
            if (R_SUCCEEDED(rc))
                break;
        }
        if (R_SUCCEEDED(rc) && actual >= sizeof(control->nacp)) {
            memcpy(&out->nacp, &control->nacp, sizeof(out->nacp));
            size_t available = (size_t)actual - sizeof(control->nacp);
            if (available > sizeof(control->icon))
                available = sizeof(control->icon);
            if (available) {
                out->icons[0].data = malloc(available);
                if (out->icons[0].data) {
                    memcpy(out->icons[0].data, control->icon, available);
                    out->icons[0].size = available;
                    snprintf(out->icons[0].language, sizeof(out->icons[0].language),
                             "AmericanEnglish");
                    out->icon_count = 1;
                }
            }
            return 0;
        }
    }

    /* The application manager has no record for this title (it answers 0x5010
     * for card titles): read the control NCA. The newest record that has one
     * speaks for the title, so an update's NACP wins over the base's; the
     * icons may only be in the other record's control, so that is tried as
     * well. */
    bool have_nacp = false;
    for (int pass = 0; pass < 2 && (!have_nacp || out->icon_count == 0); ++pass) {
        u8 meta_type = pass ? NcmContentMetaType_Application : NcmContentMetaType_Patch;
        for (int slot = 0; slot < (int)oz_storage_count(); ++slot) {
            u8 storage = oz_storage_id(slot);
            OzRecord *records = NULL;
            int count = 0;
            if (R_FAILED(oz_list_records(storage, meta_type, &records, &count)))
                continue;
            int best = -1;
            for (int i = 0; i < count; ++i)
                if (oz_record_matches(title_id, &records[i]) &&
                    (best < 0 || records[i].version > records[best].version))
                    best = i;
            bool want_nacp = !have_nacp;
            if (best >= 0 &&
                control_from_record(storage, &records[best], id_offset, out, want_nacp) &&
                want_nacp)
                have_nacp = true;
            free(records);
            if (have_nacp && out->icon_count > 0)
                return 0;
        }
    }
    return have_nacp ? 0 : MAKERESULT(Module_Libnx, LibnxError_BadInput);
}

Result oz_control_load(u64 title_id, OzControl *out)
{
    return oz_control_load_program(title_id, 0, out);
}

void oz_control_free(OzControl *control)
{
    if (!control)
        return;
    for (int i = 0; i < control->icon_count; ++i)
        free(control->icons[i].data);
    memset(control, 0, sizeof(*control));
}

typedef struct {
    uint8_t *data;
    size_t size;
    size_t capacity;
    bool failed;
} MetaBuffer;

static void meta_append(MetaBuffer *buffer, const void *data, size_t size)
{
    if (buffer->failed || !size)
        return;
    if (buffer->size + size > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity : 4096;
        while (capacity < buffer->size + size)
            capacity *= 2;
        uint8_t *grown = realloc(buffer->data, capacity);
        if (!grown) {
            buffer->failed = true;
            return;
        }
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->size, data, size);
    buffer->size += size;
}

static void meta_tlv(MetaBuffer *buffer, uint16_t type, const void *data, uint32_t size)
{
    const uint8_t header[8] = {
        (uint8_t)type, (uint8_t)(type >> 8), 0, 0,
        (uint8_t)size, (uint8_t)(size >> 8), (uint8_t)(size >> 16), (uint8_t)(size >> 24),
    };
    meta_append(buffer, header, sizeof(header));
    meta_append(buffer, data, size);
}

/* NACP language index -> BCP-47 tag (NUP SPEC appendix B). */
static const char *const nacp_language_tags[16] = {
    "en-us", "en-gb", "ja", "fr", "de", "es-419", "es", "it",
    "nl", "fr-ca", "pt", "ru", "ko", "zh-hant", "zh-hans", "pt-br",
};

/* icon_<Language>.dat name -> BCP-47 tag. */
static const struct {
    const char *name;
    const char *tag;
} icon_language_tags[] = {
    { "AmericanEnglish", "en-us" },   { "BritishEnglish", "en-gb" },
    { "Japanese", "ja" },             { "French", "fr" },
    { "German", "de" },               { "LatinAmericanSpanish", "es-419" },
    { "Spanish", "es" },              { "Italian", "it" },
    { "Dutch", "nl" },                { "CanadianFrench", "fr-ca" },
    { "Portuguese", "pt" },           { "Russian", "ru" },
    { "Korean", "ko" },               { "TraditionalChinese", "zh-hant" },
    { "SimplifiedChinese", "zh-hans" }, { "BrazilianPortuguese", "pt-br" },
    { "Thai", "th" },
};

/*
 * The application-level TLVs of one package: the real NACP, the default icon,
 * the display version, the title name and publisher, and the localized name /
 * icon lists. A NUP without these shows a blank entry in the console's HOME
 * menu, so every one of them is built from the console's own control data.
 */
Result oz_nup_app_meta(u64 title_id, u8 id_offset, void **out_meta, size_t *out_size)
{
    if (out_meta)
        *out_meta = NULL;
    if (out_size)
        *out_size = 0;
    if (!out_meta || !out_size)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    OzControl control;
    Result rc = oz_control_load_program(title_id, id_offset, &control);
    if (R_FAILED(rc)) {
        dump_log("nup-meta %016llx: no control data (%08x)\n",
                 (unsigned long long)title_id, (unsigned)rc);
        return rc;
    }

    const NacpLanguageEntry *entries = NULL;
    (void)entries_of(&control.nacp, &entries);
    const NacpLanguageEntry *primary = NULL;
    for (int i = 0; entries && i < 16; ++i)
        if (entries[i].name[0]) {
            primary = &entries[i];
            break;
        }

    MetaBuffer buffer = { 0 };
    meta_tlv(&buffer, 0x0002, &control.nacp, sizeof(control.nacp));

    const OzControlIcon *default_icon = NULL;
    for (int i = 0; i < control.icon_count; ++i)
        if (!strcmp(control.icons[i].language, "AmericanEnglish"))
            default_icon = &control.icons[i];
    if (!default_icon && control.icon_count)
        default_icon = &control.icons[0];
    if (default_icon)
        meta_tlv(&buffer, 0x0003, default_icon->data, (uint32_t)default_icon->size);

    size_t version_length =
        strnlen(control.nacp.display_version, sizeof(control.nacp.display_version));
    if (version_length)
        meta_tlv(&buffer, 0x0004, control.nacp.display_version, (uint32_t)version_length);
    if (primary)
        meta_tlv(&buffer, 0x0005, primary->name,
                 (uint32_t)strnlen(primary->name, sizeof(primary->name)));
    if (primary && primary->author[0])
        meta_tlv(&buffer, 0x0006, primary->author,
                 (uint32_t)strnlen(primary->author, sizeof(primary->author)));

    /* Localized titles: lang_len, tag, data_len (u32 LE), data. */
    MetaBuffer localized = { 0 };
    int languages = 0;
    for (int i = 0; entries && i < 16; ++i) {
        size_t length = strnlen(entries[i].name, sizeof(entries[i].name));
        if (!length)
            continue;
        const char *tag = nacp_language_tags[i];
        uint8_t tag_length = (uint8_t)strlen(tag);
        uint8_t size[4] = { (uint8_t)length, (uint8_t)(length >> 8),
                            (uint8_t)(length >> 16), (uint8_t)(length >> 24) };
        meta_append(&localized, &tag_length, 1);
        meta_append(&localized, tag, tag_length);
        meta_append(&localized, size, 4);
        meta_append(&localized, entries[i].name, length);
        ++languages;
    }
    if (languages && !localized.failed)
        meta_tlv(&buffer, 0x0009, localized.data, (uint32_t)localized.size);
    free(localized.data);

    /* Localized icons: the same record layout, with the image bytes. */
    MetaBuffer localized_icons = { 0 };
    int icon_languages = 0;
    for (int i = 0; i < control.icon_count; ++i) {
        const OzControlIcon *icon = &control.icons[i];
        const char *tag = NULL;
        for (unsigned k = 0; k < sizeof(icon_language_tags) / sizeof(*icon_language_tags); ++k)
            if (!strcmp(icon_language_tags[k].name, icon->language)) {
                tag = icon_language_tags[k].tag;
                break;
            }
        char private_tag[64];
        if (!tag) {
            int at = snprintf(private_tag, sizeof(private_tag), "x-");
            for (const char *c = icon->language;
                 *c && at < (int)sizeof(private_tag) - 1; ++c)
                private_tag[at++] = (*c >= 'A' && *c <= 'Z') ? (char)(*c - 'A' + 'a') : *c;
            private_tag[at] = 0;
            tag = private_tag;
        }
        uint8_t tag_length = (uint8_t)strlen(tag);
        uint32_t length = (uint32_t)icon->size;
        uint8_t size[4] = { (uint8_t)length, (uint8_t)(length >> 8),
                            (uint8_t)(length >> 16), (uint8_t)(length >> 24) };
        meta_append(&localized_icons, &tag_length, 1);
        meta_append(&localized_icons, tag, tag_length);
        meta_append(&localized_icons, size, 4);
        meta_append(&localized_icons, icon->data, length);
        ++icon_languages;
    }
    if (icon_languages && !localized_icons.failed)
        meta_tlv(&buffer, 0x000A, localized_icons.data, (uint32_t)localized_icons.size);
    free(localized_icons.data);

    dump_log("nup-meta %016llx program=%u nacp=1 icons=%d names=%d size=%zu\n",
             (unsigned long long)title_id, (unsigned)id_offset, icon_languages, languages,
             buffer.size);
    oz_control_free(&control);

    if (buffer.failed || !buffer.size) {
        free(buffer.data);
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    *out_meta = buffer.data;
    *out_size = buffer.size;
    return 0;
}
