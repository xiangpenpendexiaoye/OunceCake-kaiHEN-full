#include "oz.h"
#include "log.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/*
 * Content discovery. The parent tool talks to the content manager with raw
 * IPC and passes the application id in its filter; the wrapper this fork
 * builds against passes a positional filter we cannot name from here, so the
 * list call keeps the exact shape main.c used for game cards (unbounded id
 * range) and the application filter is applied in C by title id family.
 */

static const u8 storage_ids[OZ_STORAGE_COUNT] = {
    OZ_STORAGE_NAND_USER, OZ_STORAGE_SD_CARD, OZ_STORAGE_GAME_CARD,
};

static const char *const storage_labels[OZ_STORAGE_COUNT] = { "NAND", "SD", "CARD" };

static NcmContentMetaDatabase databases[OZ_STORAGE_COUNT];
static NcmContentStorage content_storages[OZ_STORAGE_COUNT];
static Result database_status[OZ_STORAGE_COUNT];
static Result content_storage_status[OZ_STORAGE_COUNT];
static bool database_tried[OZ_STORAGE_COUNT];
static bool content_storage_tried[OZ_STORAGE_COUNT];
static bool initialized;

int oz_storage_slot(u8 storage)
{
    for (int i = 0; i < OZ_STORAGE_COUNT; ++i)
        if (storage_ids[i] == storage)
            return i;
    return -1;
}

const char *oz_storage_name(u8 storage)
{
    int slot = oz_storage_slot(storage);
    return slot < 0 ? "?" : storage_labels[slot];
}

u8 oz_storage_id(int slot)
{
    return slot >= 0 && slot < OZ_STORAGE_COUNT ? storage_ids[slot] : 0;
}

u8 oz_storage_count(void)
{
    return OZ_STORAGE_COUNT;
}

/*
 * A base application and its updates share one title id; add-on content and
 * its own patches live in the block right after it, the NACP's
 * AddOnContentBaseId: 01007EF00011E000 -> 01007EF00011F00N. ("The same
 * 0x1000-aligned block" was wrong: the add-on block is +0x1000, so comparing
 * only the application's own block found no add-on at all, the DLC row came up
 * empty and no dlc/<id>/ layer was ever planned.)
 *
 * Switch 2 Edition updates can carry a different high byte (01 -> 04), which
 * is what isInstalledUpdate/programMatchesApplication handle from a live
 * process; here the comparison ignores that byte and the low 12 bits, so the
 * families still line up.
 */
bool oz_record_matches(u64 title, const OzRecord *record)
{
    const u64 body = 0x0000FFFFFFFFF000ULL;
    const u64 block = title & body;
    if (record->meta_type == NcmContentMetaType_Application)
        return record->id == title;
    if (record->meta_type == NcmContentMetaType_Patch)
        return record->id == title || (record->id & body) == block;
    /* Add-on content and its data patches: the block right after the
     * application, its NACP's AddOnContentBaseId (01007EF00011E000 ->
     * 01007EF00011F00N). Asking for an add-on's own id works too, its block is
     * then the title's block. */
    const u64 owner = record->id & body;
    return owner == block || owner == block + 0x1000;
}

Result oz_ncm_open(void)
{
    if (initialized)
        return 0;
    Result rc = ncmInitialize();
    if (R_SUCCEEDED(rc))
        initialized = true;
    return rc;
}

void oz_ncm_close(void)
{
    for (int i = 0; i < OZ_STORAGE_COUNT; ++i) {
        if (database_tried[i] && R_SUCCEEDED(database_status[i]))
            ncmContentMetaDatabaseClose(&databases[i]);
        if (content_storage_tried[i] && R_SUCCEEDED(content_storage_status[i]))
            ncmContentStorageClose(&content_storages[i]);
        database_tried[i] = content_storage_tried[i] = false;
    }
    if (initialized) {
        ncmExit();
        initialized = false;
    }
}

static Result database(u8 storage)
{
    int slot = oz_storage_slot(storage);
    if (slot < 0)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (!database_tried[slot]) {
        database_tried[slot] = true;
        database_status[slot] = ncmOpenContentMetaDatabase(&databases[slot],
                                                           (NcmStorageId)storage);
    }
    return database_status[slot];
}

static Result content_storage(u8 storage)
{
    int slot = oz_storage_slot(storage);
    if (slot < 0)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (!content_storage_tried[slot]) {
        content_storage_tried[slot] = true;
        content_storage_status[slot] = ncmOpenContentStorage(&content_storages[slot],
                                                             (NcmStorageId)storage);
    }
    return content_storage_status[slot];
}

Result oz_list_records(u8 storage, u8 meta_type, OzRecord **out, int *count)
{
    *out = NULL;
    *count = 0;

    Result rc = database(storage);
    if (R_FAILED(rc))
        return rc;

    int slot = oz_storage_slot(storage);
    NcmContentMetaKey probe;
    s32 total = 0, written = 0;
    rc = ncmContentMetaDatabaseList(&databases[slot], &total, &written, &probe, 1,
                                    (NcmContentMetaType)meta_type, 0, 0, UINT64_MAX,
                                    NcmContentInstallType_Full);
    if (R_FAILED(rc))
        return rc;
    if (total <= 0)
        return 0;

    s32 capacity = total;
    NcmContentMetaKey *keys = calloc((size_t)capacity, sizeof(*keys));
    if (!keys)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);

    s32 remaining = 0;
    rc = ncmContentMetaDatabaseList(&databases[slot], &remaining, &written, keys, capacity,
                                    (NcmContentMetaType)meta_type, 0, 0, UINT64_MAX,
                                    NcmContentInstallType_Full);
    if (R_FAILED(rc)) {
        free(keys);
        return rc;
    }

    /* The second call reports what it wrote; older wrappers only report the
     * remaining count, so fall back to the first total when it is zero. */
    s32 listed = written;
    if (listed <= 0)
        listed = remaining > 0 ? remaining : capacity;
    if (listed > capacity) {
        dump_log("%s content list shrank from %d to %d entries\n",
                 oz_storage_name(storage), capacity, listed);
        listed = capacity;
    }
    if (listed <= 0) {
        free(keys);
        return 0;
    }

    OzRecord *records = calloc((size_t)listed, sizeof(*records));
    if (!records) {
        free(keys);
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }

    for (s32 i = 0; i < listed; ++i) {
        records[i].id = keys[i].id;
        records[i].version = keys[i].version;
        records[i].storage = storage;
        records[i].meta_type = meta_type;
        records[i].key = keys[i];
    }

    free(keys);
    *out = records;
    *count = listed;
    return 0;
}

Result oz_list_contents(u8 storage, const OzRecord *record, OzContent *out, int max, int *count)
{
    *count = 0;

    Result rc = database(storage);
    if (R_FAILED(rc))
        return rc;

    int slot = oz_storage_slot(storage);
    for (s32 at = 0;;) {
        NcmContentInfo info[16];
        s32 listed = 0;
        rc = ncmContentMetaDatabaseListContentInfo(&databases[slot], &listed, info, 16,
                                                   &record->key, at);
        if (R_FAILED(rc))
            return rc;
        if (listed < 0 || listed > 16)
            return MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen);

        for (s32 i = 0; i < listed; ++i) {
            /* Meta, Control, Manual and DeltaFragment are not filesystems. */
            if (info[i].content_type != NcmContentType_Program &&
                info[i].content_type != NcmContentType_Data)
                continue;
            if (*count >= max) {
                dump_log("Content list for %016" PRIx64 " is longer than %d entries\n",
                         record->id, max);
                return 0;
            }
            out[*count].id = info[i].content_id;
            out[*count].content_type = info[i].content_type;
            out[*count].attributes = (u8)(info[i].attr & 0xf);
            out[*count].index = info[i].id_offset;
            (*count)++;
        }

        if (listed < 16)
            break;
        at += listed;
    }
    return 0;
}

/*
 * The Control content of a record: the NCA that holds control.nacp and the
 * per-language icons. oz_list_contents drops it, because a dumper walks
 * filesystems and this one is only ever read file by file, so the control-data
 * export looks it up here.
 *
 * A Switch 2 Edition record holds one Control per program, told apart by the
 * content's id offset (0 = the Switch 1 program, 1 = the Switch 2 one). The
 * offset asked for wins; a record that has no such Control falls back to the
 * first one it does have.
 */
Result oz_control_content(u8 storage, const OzRecord *record, u8 id_offset, OzContent *out)
{
    if (!record || !out)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    Result rc = database(storage);
    if (R_FAILED(rc))
        return rc;

    int slot = oz_storage_slot(storage);
    OzContent first;
    bool have_first = false;
    memset(&first, 0, sizeof(first));

    for (s32 at = 0;;) {
        NcmContentInfo info[16];
        s32 listed = 0;
        rc = ncmContentMetaDatabaseListContentInfo(&databases[slot], &listed, info, 16,
                                                   &record->key, at);
        if (R_FAILED(rc))
            return rc;
        if (listed < 0 || listed > 16)
            return MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen);

        for (s32 i = 0; i < listed; ++i) {
            if (info[i].content_type != NcmContentType_Control)
                continue;
            OzContent content;
            memset(&content, 0, sizeof(content));
            content.id = info[i].content_id;
            content.content_type = info[i].content_type;
            content.attributes = (u8)(info[i].attr & 0xf);
            content.index = info[i].id_offset;
            if (info[i].id_offset == id_offset) {
                *out = content;
                return 0;
            }
            if (!have_first) {
                first = content;
                have_first = true;
            }
        }

        if (listed < 16)
            break;
        at += listed;
    }
    if (have_first) {
        *out = first;
        return 0;
    }
    return MAKERESULT(Module_Libnx, LibnxError_BadInput);
}

Result oz_content_storage_service(u8 storage, Service **out)
{
    *out = NULL;
    Result rc = content_storage(storage);
    if (R_FAILED(rc))
        return rc;
    *out = &content_storages[oz_storage_slot(storage)].s;
    return 0;
}

Result oz_content_path(u8 storage, const NcmContentId *id, char *path, size_t size)
{
    Result rc = content_storage(storage);
    if (R_FAILED(rc))
        return rc;
    int slot = oz_storage_slot(storage);
    memset(path, 0, size);
    return ncmContentStorageGetPath(&content_storages[slot], path, size, id);
}

Result oz_program_id(const char *content_path, u8 attributes, u64 *out)
{
    *out = 0;
    return fsGetProgramId(out, content_path, (FsContentAttributes)attributes);
}

/*
 * The program id of a content, asked of the content storage first: it keeps
 * the id on record, so no filesystem session for the content is opened (fsGetProgramId
 * does that, and a run that opened every content before its first RomFS mount
 * was observed to stall in that mount). fsGetProgramId stays the fallback.
 */
Result oz_content_program_id(u8 storage, const OzContent *content, u64 *out)
{
    if (!content || !out)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    *out = 0;

    Result rc = content_storage(storage);
    if (R_SUCCEEDED(rc)) {
        int slot = oz_storage_slot(storage);
        u64 id = 0;
        rc = ncmContentStorageGetProgramId(&content_storages[slot], &id, &content->id,
                                           (FsContentAttributes)content->attributes);
        if (R_SUCCEEDED(rc) && id) {
            *out = id;
            return 0;
        }
    }

    char path[FS_MAX_PATH];
    rc = oz_content_path(storage, &content->id, path, sizeof(path));
    if (R_FAILED(rc))
        return rc;
    return oz_program_id(path, content->attributes, out);
}

/* NCM content storage command 20: the rights id a content was installed under,
 * plus the key generation ES would need. Nothing is decrypted; this is a
 * metadata read, which is why the interface can show it before a dump starts. */
Result oz_content_rights(u8 storage, const OzContent *content, u8 rights[16], u8 *generation)
{
    Service *service = NULL;
    Result rc = oz_content_storage_service(storage, &service);
    if (R_FAILED(rc))
        return rc;

    struct {
        NcmContentId id;
        u8 attributes;
        u8 padding[3];
    } in;
    struct {
        u8 rights[16];
        u8 generation;
        u8 padding[3];
    } out;
    memset(&in, 0, sizeof(in));
    memset(&out, 0, sizeof(out));
    in.id = content->id;
    in.attributes = content->attributes;

    rc = serviceDispatchInOut(service, 20, in, out);
    if (R_FAILED(rc))
        return rc;

    memcpy(rights, out.rights, sizeof(out.rights));
    *generation = out.generation;
    return 0;
}

Result oz_content_encryption(u8 storage, const OzContent *content, OzEncryption *out)
{
    *out = OzEncUnknown;

    /* Cartridge content is never installed, so the content manager has no
     * rights record to read: the card carries its own key and needs no
     * ticket, which is the one path that has always worked. */
    if (storage == OZ_STORAGE_GAME_CARD) {
        *out = OzEncGameCard;
        return 0;
    }

    u8 rights[16];
    u8 generation = 0;
    Result rc = oz_content_rights(storage, content, rights, &generation);
    if (R_FAILED(rc))
        return rc;

    bool empty = true;
    for (int i = 0; i < (int)sizeof(rights) && empty; ++i)
        empty = rights[i] == 0;

    *out = empty ? OzEncPlain : OzEncTitleKey;
    return 0;
}
