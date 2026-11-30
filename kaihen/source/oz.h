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
Result oz_content_storage_service(u8 storage, Service **out);
Result oz_content_path(u8 storage, const NcmContentId *id, char *path, size_t size);
Result oz_program_id(const char *content_path, u8 attributes, u64 *out);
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

/* oz_mount.c */
Result oz_mount_romfs(const char *content_path, u8 attributes, u8 content_type);
Result oz_mount_exefs(u8 storage, u64 program_id, const char *content_path, u8 attributes);
void oz_unmount_romfs(void);
void oz_unmount_exefs(void);

/* oz_error.c */
const char *oz_result_name(Result rc);
void oz_log_result(const char *what, Result rc);
