#include "oz.h"
#include "oz_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

Result oz_nacp_name(u64 title_id, char *out, size_t size)
{
    if (size)
        out[0] = 0;
    if (!initialized || !size)
        return 0;

    u64 actual = 0;
    Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                            title_id, control, sizeof(*control), &actual);
    if (R_FAILED(rc))
        return rc;

    const NacpLanguageEntry *entries = NULL;
    int count = entries_of(&control->nacp, &entries);
    if (!entries || count <= 0)
        return 0;

    const char *name = pick_name(entries, count, nacp_index(oz_text_language()));
    if (name)
        snprintf(out, size, "%s", name);
    return 0;
}
