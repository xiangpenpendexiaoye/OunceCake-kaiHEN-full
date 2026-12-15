#pragma once

/*
 * Shared state for OunceCake's on-console dumper.
 *
 * The parent tool (engine/content.cjs) discovers content through the content
 * manager and mounts it through the filesystem service. This port keeps the
 * same order and the same identifiers, but dumps every layer into its own
 * directory instead of composing one layered filesystem: a dump tool wants the
 * layers apart, and composing them needs memory patching that only makes sense
 * for a live RPC session.
 */

#include <switch.h>
#include <stdbool.h>

/* NcmStorageId values, in the parent tool's probe order (engine/content.cjs). */
enum {
    OZ_STORAGE_GAME_CARD = 2,
    OZ_STORAGE_NAND_USER = 4,
    OZ_STORAGE_SD_CARD = 5,
};

#define OZ_STORAGE_COUNT 3
#define OZ_MAX_TITLES 512
#define OZ_MAX_RECORDS 64
#define OZ_MAX_CONTENTS 32
#define OZ_MAX_LAYERS 128

typedef struct {
    u64 id;
    u32 version;
    u8 storage;
    u8 meta_type;
    NcmContentMetaKey key;
} OzRecord;

typedef struct {
    NcmContentId id;
    u8 content_type;
    u8 attributes;
    /* NcmContentInfo.id_offset: the "program index" fsp-srv's
     * OpenDataStorageWithProgramIndex (cmd 205) takes. 0 is the Switch 1
     * program of a Switch 2 Edition, 1 its Switch 2 program. */
    u8 index;
} OzContent;

/* Scope groups, in the order the interface lists them. */
#define OZ_GROUP_COUNT 4
enum {
    OZ_GROUP_BASE,
    OZ_GROUP_UPDATES,
    OZ_GROUP_DLC,
    OZ_GROUP_DATA_PATCHES,
};

/* How the console protects a content's bytes, decided from its rights id alone
 * so the interface can say it before anything is mounted. */
typedef enum {
    OzEncUnknown = 0, /* the content manager would not say */
    OzEncPlain,       /* no rights id: no ticket, the filesystem reads it as is */
    OzEncTitleKey,    /* rights id present: the title key has to come from ES */
    OzEncGameCard,    /* on the cartridge: its own key, still no ticket */
} OzEncryption;

/* Whether a group can actually be extracted. This is deliberately not "is it
 * encrypted": every eShop content is encrypted, so that verdict is the same for
 * every digital title and tells the player nothing. What differs is whether the
 * console will hand the bytes over, which only a read attempt can answer — the
 * startup scan does that attempt for every title, every run. */
typedef enum {
    OzVerdictUntested = 0, /* the scan stopped before reaching this group */
    OzVerdictExportable,   /* readable as is, or this run read it */
    OzVerdictBlocked,      /* this run's attempt on this group was refused */
} OzVerdict;

typedef struct {
    bool present[OZ_GROUP_COUNT];
    OzVerdict verdict[OZ_GROUP_COUNT];
    u8 storage[OZ_GROUP_COUNT];
} OzProtection;

typedef struct {
    char name[80];  /* manifest label and progress text */
    char path[64];  /* output directory, relative to the dump root */
    u32 version;    /* content metadata version, kept in the manifest */
    u8 storage;
    u8 group;       /* OZ_GROUP_*, so a result can be filed under its row */
    u8 content_type;
    u8 attributes;
    bool program;   /* a Program NCA carries ExeFS as well as RomFS */
    bool romfs_required; /* base needs a RomFS; a code-only update does not */
    bool romfs_missing;  /* set when the RomFS could not be dumped */
    u64 program_id; /* NPDM application id, 0 when it could not be read */
    OzContent content;
    /* A content whose rights id carries the original-content mark (bit 52 of
     * the second half) has no title key of its own: the console lends it the
     * key of the content it patches, and ES answers a direct request with
     * GAME_ORIGINAL_CONTENT_REQUIRED. Kept here so a refused mount can ask ES
     * for that content instead. Two kinds:
     *  - an add-on patch takes the add-on's key (01007ef00011f803 ->
     *    01007ef00011f003) and its merged view is opened through the lr add-on
     *    resolver (fs 202) — `addon_patch` marks that route;
     *  - an update's program takes the base application's program key, and is
     *    still opened by path (fs 206). */
    bool has_original;
    bool addon_patch;
    u8 original_storage;
    OzContent original;
    u64 original_id; /* the add-on's title id, the DataId fs 202 takes */
} OzLayer;

typedef struct {
    bool base, updates, dlc, data_patches;
} OzScope;

typedef struct {
    u64 id;
    u32 version;
    u8 storages;  /* bit mask over OZ_STORAGE_COUNT slots */
    char name[96]; /* NACP title in the console language, "" when unavailable */
} OzTitle;

/* oz_nacp.c */
Result oz_nacp_open(void);
void oz_nacp_close(void);
Result oz_nacp_name(u64 title_id, char *out, size_t size);
/* The console's control data for `title_id`: fills `nacp` (0x4000) and up to
 * `icon_cap` bytes of the title's JPEG icon (*icon_size, 0 when it has none).
 * ns answers 0x5010 for card titles, so the control NCA is read directly when
 * the application manager refuses. */
Result oz_control_read(u64 title_id, NacpStruct *nacp, void *icon, size_t icon_cap,
                       size_t *icon_size);

/* Every control file a title carries: the 0x4000 NACP plus each icon the
 * control NCA holds, under the language name from its file name. */
#define OZ_MAX_CONTROL_ICONS 24
typedef struct {
    char language[40];
    uint8_t *data;
    size_t size;
} OzControlIcon;

typedef struct {
    NacpStruct nacp;
    OzControlIcon icons[OZ_MAX_CONTROL_ICONS];
    int icon_count;
} OzControl;

Result oz_control_load(u64 title_id, OzControl *out);
/* The control of one program of a title. A Switch 2 Edition ships a Control
 * NCA per program and tells them apart by their id offset: 0 is the Switch 1
 * program (also the only one a plain title has), 1 the Switch 2 program whose
 * NACP is the "Nintendo Switch 2 Edition" one. */
Result oz_control_load_program(u64 title_id, u8 id_offset, OzControl *out);
void oz_control_free(OzControl *control);
/* The package meta TLVs of `title_id` (NACP, icon, display version, title
 * name, publisher, localized titles/icons), for a NUP package. `id_offset`
 * picks the program whose control describes the package. */
Result oz_nup_app_meta(u64 title_id, u8 id_offset, void **out_meta, size_t *out_size);
/* Writes the console's own control data for `title_id` into `dir`, as
 * "<dir>/<title id>.nacp" (0x4000 ApplicationControlProperty) plus
 * "<dir>/<title id>.jpg" (0x20000 icon) when the title carries one. A .nup
 * built from an export can carry this instead of a synthesised NACP. */
Result oz_nacp_save(u64 title_id, const char *dir);

/* oz_ncm.c */
Result oz_ncm_open(void);
void oz_ncm_close(void);
int oz_storage_slot(u8 storage);
u8 oz_storage_id(int slot);
u8 oz_storage_count(void);
const char *oz_storage_name(u8 storage);
bool oz_record_matches(u64 title, const OzRecord *record);
Result oz_list_records(u8 storage, u8 meta_type, OzRecord **out, int *count);
Result oz_list_contents(u8 storage, const OzRecord *record, OzContent *out, int max, int *count);
/* The record's Control content: the NCA that carries control.nacp and the
 * icons. oz_list_contents skips it on purpose (it is not a filesystem the
 * dumper walks), so the control-data export asks for it directly. A record
 * can hold one Control per program (a Switch 2 Edition does): `id_offset`
 * picks the one of that program, and a record without such a control falls
 * back to the first one it has. */
Result oz_control_content(u8 storage, const OzRecord *record, u8 id_offset, OzContent *out);
Result oz_content_storage_service(u8 storage, Service **out);
Result oz_content_path(u8 storage, const NcmContentId *id, char *path, size_t size);
Result oz_program_id(const char *content_path, u8 attributes, u64 *out);
/* The program id of a content: content storage already records it, which
 * costs no filesystem session on the content itself (opening a program with
 * fsGetProgramId leaves a code mount behind, and a run that did that for
 * every content before its first RomFS mount was seen to stall there).
 * fsGetProgramId stays the fallback. */
Result oz_content_program_id(u8 storage, const OzContent *content, u64 *out);
/* The rights id a content was installed under and its key generation (NCM
 * content storage cmd 20). Shared with oz_es.c: these are the bytes ES is asked
 * to prepare, and an all-zero rights id is what tells us no ticket is needed. */
Result oz_content_rights(u8 storage, const OzContent *content, u8 rights[16], u8 *generation);
Result oz_content_encryption(u8 storage, const OzContent *content, OzEncryption *out);

/* oz_es.c */
/* True when another mount attempt could still succeed: ES either prepared the
 * key or reported the one "not prepared yet" class of error. Anything else is
 * terminal for that layer, because the retry would send the identical request
 * to a service that already refused it. */
bool oz_es_prepare(u8 storage, const OzContent *content);
/* True when the content's rights id carries the "original-content mount" mark
 * (bit 52 of its second half). Such a content has no title key of its own; the
 * console takes the key from the content it patches, so oz_es_prepare() cannot
 * help and the caller has to ask for that content's license instead. */
bool oz_es_original_required(u8 storage, const OzContent *content);

/* oz_mount.c */
Result oz_mount_romfs(const char *content_path, u8 attributes, u8 content_type);
/* Same, with the filesystem type supplied directly: fs takes 1 for a program
 * NCA, 6 for a data NCA and 3 for a control NCA (engine/mounts.cjs). */
Result oz_mount_romfs_typed(const char *content_path, u8 attributes, u32 fs_type);
Result oz_mount_exefs(u8 storage, u64 program_id, const char *content_path, u8 attributes);
/* A data patch (an add-on's own patch) cannot be opened with
 * OpenDataStorageByPath: it has no title key of its own. The console opens it
 * the way a game does, by registering the patch path next to the add-on it
 * patches with the lr add-on content resolver and then asking the filesystem
 * for the patched data storage (fs 202). engine/dlc.cjs does the same, and the
 * paths the console had registered for that data id are put back afterwards. */
Result oz_mount_patched_romfs(u64 data_id, u64 application_id, u64 owner,
                              const char *patch_path, u8 patch_attributes,
                              const char *addon_path, u8 addon_attributes);
/* The console's own RomFS for a program index: what the running game sees, with
 * the installed update merged over the base. OpenDataStorageByPath answers
 * 0x1559 (IoError) for a patch program whose data only exists in that merge
 * (BOTW's Switch 1 program in the 01007EF00011E800 update is one), while
 * fsp-srv's OpenDataStorageWithProgramIndex (cmd 205) returns it, which is
 * also how the console's own filesystem reaches a title's merged RomFS. */
Result oz_mount_program_romfs(u8 program_index);
void oz_unmount_romfs(void);
void oz_unmount_exefs(void);

/* oz_error.c */
const char *oz_result_name(Result rc);
void oz_log_result(const char *what, Result rc);
