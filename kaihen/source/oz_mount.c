#include "oz.h"
#include "log.h"

#include <kaihen.h>
#include <inttypes.h>
#include <string.h>

/*
 * Mounting, generalised from the cartridge-only paths this fork started with.
 *
 * RomFS: the filesystem service opens a storage for an NCA path. Program NCAs
 * carry both ExeFS and RomFS and use type 1; Data NCAs (add-on content) use
 * type 6, which is what the parent tool passes for
 * OpenDataStorageByPath (engine/mounts.cjs).
 *
 * ExeFS: only the loader can open a code filesystem, so kaiHEN's fsp-ldr root
 * hands us one for any storage, not just the game card.
 */

static Service loader;
static bool loader_open;
static bool romfs_mounted;
static bool exefs_mounted;

static void close_self_filesystem(void);

Result oz_mount_romfs_typed(const char *content_path, u8 attributes, u32 fs_type)
{
    if (!content_path || attributes > 0xf)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (romfs_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);

    size_t length = strnlen(content_path, FS_MAX_PATH);
    if (!length || length == FS_MAX_PATH)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    char path[FS_MAX_PATH] = {0};
    memcpy(path, content_path, length);
    const struct {
        u8 attributes;
        u8 padding[3];
        u32 fs_type;
    } in = { .attributes = attributes, .fs_type = fs_type };
    FsStorage storage = {0};
    Result rc = serviceDispatchIn(fsGetServiceSession(), 206, in,
        .buffer_attrs = { SfBufferAttr_HipcPointer | SfBufferAttr_In },
        .buffers = { { path, sizeof(path) } },
        .out_num_objects = 1,
        .out_objects = &storage.s,
    );
    if (R_FAILED(rc)) {
        dump_log("Open RomFS storage failed for %s: %08x\n", path, (unsigned)rc);
        return rc;
    }

    rc = romfsMountFromStorage(storage, 0, "game");
    if (R_FAILED(rc)) {
        /* Distinguishes "the storage could not be opened" from "the storage
         * opened but holds no readable RomFS" — the second one is expected for
         * a code-only patch program, which simply has no RomFS section.
         *
         * libnx owns the handle from the moment romfsMountFromStorage is called:
         * romfsMountCommon closes it on every failure past romfs_alloc, and
         * romfsUnmount closes it after a success. Closing it here as well was a
         * double close on each failed layer — harmless once, but the startup
         * scan fails a whole console's worth of titles in a row. Only the
         * out-of-memory path still leaves the handle with us. */
        dump_log("Read RomFS header failed for %s: %08x\n", path, (unsigned)rc);
        if (R_MODULE(rc) == Module_Libnx && R_DESCRIPTION(rc) == LibnxError_OutOfMemory)
            serviceClose(&storage.s);
        return rc;
    }
    romfs_mounted = true;
    return 0;
}

/* The dumper walks program and data content, so it can name the type instead of
 * the filesystem number; anything else (a control NCA) passes the number. */
Result oz_mount_romfs(const char *content_path, u8 attributes, u8 content_type)
{
    return oz_mount_romfs_typed(content_path, attributes,
                                content_type == NcmContentType_Data ? 6 : 1);
}

void oz_unmount_romfs(void)
{
    if (romfs_mounted) {
        romfsUnmount("game");
        romfs_mounted = false;
    }
    close_self_filesystem();
}

/*
 * The console's own program storage: what the running game sees, with the
 * installed update merged over the base.
 *
 * A patch program NCA (the Switch 1 program inside BOTW's 01007EF00011E800
 * update, for one) carries no RomFS that OpenDataStorageByPath can read — fs
 * answers 0x1559 (LibnxError_IoError) when the storage's RomFS header is read.
 * The console only hands that content's merged RomFS to the application as
 * fsp-srv's "program index" storage (cmd 205), which is the route KaiDump
 * takes (open the original fsp-srv session, SetCurrentProcess with the pid from
 * the kernel, then 205). That is why KaiDump's BOTW dump holds the 41,062-file
 * merged RomFS while the by-path dump only ever had the 39,678-file base.
 *
 * The session is kept open until the RomFS is unmounted: SetCurrentProcess is
 * per session, and the storage object fsp-srv returns is a subservice of it.
 */

static Service self_fs;
static bool self_fs_active;

static void close_self_filesystem(void)
{
    if (!self_fs_active)
        return;
    serviceClose(&self_fs);
    self_fs_active = false;
}

static Result open_self_filesystem(void)
{
    if (self_fs_active)
        return 0;

    Handle session = INVALID_HANDLE;
    Result rc = smGetServiceOriginal(&session, smEncodeName("fsp-srv"));
    if (R_FAILED(rc)) {
        dump_log("No original fsp-srv session: %08x\n", (unsigned)rc);
        return rc;
    }
    serviceCreate(&self_fs, session);

    /* SetCurrentProcess: the pid rides in the kernel's request descriptor, so
     * fsp-srv learns that this homebrew runs inside the title's own program. */
    u64 placeholder = 0;
    rc = serviceDispatchIn(&self_fs, 1, placeholder, .in_send_pid = true);
    if (R_FAILED(rc)) {
        dump_log("fsp-srv SetCurrentProcess failed: %08x\n", (unsigned)rc);
        serviceClose(&self_fs);
        return rc;
    }

    self_fs_active = true;
    return 0;
}

Result oz_mount_program_romfs(u8 program_index)
{
    if (romfs_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);

    Result rc = open_self_filesystem();
    if (R_FAILED(rc))
        return rc;

    FsStorage storage = {0};
    rc = serviceDispatchIn(&self_fs, 205, program_index,
                           .out_num_objects = 1,
                           .out_objects = &storage.s);
    if (R_FAILED(rc)) {
        dump_log("Program index %u storage failed: %08x\n", program_index, (unsigned)rc);
        close_self_filesystem();
        return rc;
    }

    rc = romfsMountFromStorage(storage, 0, "game");
    if (R_FAILED(rc)) {
        dump_log("Read the program index %u RomFS failed: %08x\n", program_index, (unsigned)rc);
        if (R_MODULE(rc) == Module_Libnx && R_DESCRIPTION(rc) == LibnxError_OutOfMemory)
            serviceClose(&storage.s);
        close_self_filesystem();
        return rc;
    }

    romfs_mounted = true;
    return 0;
}

static Result open_loader(void)
{
    if (loader_open)
        return 0;

    Service ro, hen;
    Result rc = kaihenGetRoSession(&ro);
    if (R_FAILED(rc)) {
        dump_log("No kaiHEN RO session: %08x\n", rc);
        return rc;
    }
    rc = kaihenOpenHomebrewSession(&ro, &hen);
    if (R_FAILED(rc)) {
        dump_log("Could not open HEN session: %08x\n", rc);
        return rc;
    }
    HenStatus status;
    rc = henGetStatus(&hen, &status);
    if (R_FAILED(rc)) {
        dump_log("Could not query HEN version: %08x\n", rc);
        serviceClose(&hen);
        return rc;
    }
    /* Loader-root command 23 first appeared in protocol 7. */
    if (status.protocol_version < 7) {
        dump_log("kaiHEN protocol %u is too old; ExeFS needs 20261117b or newer.\n",
                 status.protocol_version);
        serviceClose(&hen);
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    Handle root = INVALID_HANDLE;
    rc = henGetLoaderRoot(&hen, &root);
    serviceClose(&hen);
    if (R_FAILED(rc)) {
        dump_log("Could not obtain loader root: %08x\n", rc);
        return rc;
    }
    serviceCreate(&loader, root);
    rc = serviceConvertToDomain(&loader);
    if (R_FAILED(rc)) {
        dump_log("Could not convert loader root: %08x\n", rc);
        serviceClose(&loader);
        return rc;
    }
    loader_open = true;
    return 0;
}

Result oz_mount_exefs(u8 storage, u64 program_id, const char *content_path, u8 attributes)
{
    if (exefs_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);

    Result rc = open_loader();
    if (R_FAILED(rc))
        return rc;

    const struct {
        u8 attributes;
        u8 storage_id;
        u64 program_id;
    } request = { attributes, storage, program_id };
    FsCodeInfo code_info;
    FsFileSystem code_fs;
    serviceAssumeDomain(&loader);
    rc = serviceDispatchIn(&loader, 0, request,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { &code_info, sizeof(code_info) } },
        .out_num_objects = 1,
        .out_objects = &code_fs.s,
    );
    if (R_FAILED(rc)) {
        dump_log("CodeFS rejected for %s on %s: %08x\n",
                 content_path ? content_path : "?", oz_storage_name(storage), rc);
        return rc;
    }
    if (fsdevMountDevice("code", code_fs) == -1) {
        fsFsClose(&code_fs);
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }
    exefs_mounted = true;
    return 0;
}

void oz_unmount_exefs(void)
{
    if (exefs_mounted) {
        fsdevUnmountDevice("code");
        exefs_mounted = false;
    }
    if (loader_open) {
        serviceClose(&loader);
        loader_open = false;
    }
}

/*
 * A data patch (an add-on's own patch: 01007ef00011f803 for 01007ef00011f003)
 * cannot be read with OpenDataStorageByPath (fs 206). It has no title key of
 * its own — its rights id carries the original-content mark — and the console
 * only opens it the way the game does: the lr add-on content resolver is told
 * the patch path next to the path of the add-on it patches, and fs cmd 202
 * (OpenDataStorageByDataId) then returns the storage of the merged tree.
 * engine/dlc.cjs does exactly this (register with the DLC resolver, fs 202,
 * restore on the way out).
 *
 * IAddOnContentLocationResolver (lr cmd 3), per switchbrew:
 *   4 UnregisterApplicationAddOnContent(ApplicationId)
 *   5 GetRegisteredAddOnContentPaths(DataId) -> two 0x300 output buffers
 *   7 RegisterAddOnContentPaths(DataId, ApplicationId, two 0x300 path buffers,
 *                               [S2] two 0x10 attribute structs)
 */

static Service dlc_resolver;
static bool dlc_resolver_open;

static Result open_dlc_resolver(void)
{
    if (dlc_resolver_open)
        return 0;

    Result rc = smInitialize();
    if (R_FAILED(rc) && rc != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return rc;

    Service lr;
    rc = smGetService(&lr, "lr");
    if (R_FAILED(rc)) {
        dump_log("Open the lr service failed: %08x\n", (unsigned)rc);
        return rc;
    }

    Handle handles[8] = {0};
    SfOutHandleAttrs attrs = {0};
    attrs.attr0 = SfOutHandleAttr_HipcMove;
    rc = serviceDispatch(&lr, 3, /* OpenAddOnContentLocationResolver */
                         .out_handle_attrs = attrs,
                         .out_handles = handles);
    serviceClose(&lr);
    if (R_FAILED(rc)) {
        dump_log("Open the add-on content resolver failed: %08x\n", (unsigned)rc);
        return rc;
    }

    serviceCreate(&dlc_resolver, handles[0]);
    dlc_resolver_open = true;
    return 0;
}

static Result register_dlc_paths(u64 data_id, u64 application_id, const char *patch_path,
                                 u8 patch_attributes, const char *addon_path,
                                 u8 addon_attributes)
{
    char patch[0x300] = {0};
    char addon[0x300] = {0};
    if (patch_path)
        strncpy(patch, patch_path, sizeof(patch) - 1);
    if (addon_path)
        strncpy(addon, addon_path, sizeof(addon) - 1);

    struct {
        u64 data_id;
        u64 application_id;
        u8 patch[0x10];
        u8 addon[0x10];
    } in = {0};
    in.data_id = data_id;
    in.application_id = application_id;
    in.patch[0] = patch_attributes;
    in.addon[0] = addon_attributes;

    Result rc = serviceDispatchIn(&dlc_resolver, 7, in,
                           .buffer_attrs = {
                               SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                               SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                           },
                           .buffers = {
                               { patch, sizeof(patch) },
                               { addon, sizeof(addon) },
                           });
    if (R_FAILED(rc))
        dump_log("Register the add-on patch paths failed: %08x\n", (unsigned)rc);
    return rc;
}

static void unregister_dlc_paths(u64 application_id)
{
    struct {
        u64 application_id;
    } in = { application_id };
    Result rc = serviceDispatchIn(&dlc_resolver, 4, in); /* UnregisterApplicationAddOnContent */
    if (R_FAILED(rc))
        dump_log("Unregister the add-on patch paths failed: %08x\n", (unsigned)rc);
}

/* The console's own registration for this data id, read so the dump can put it
 * back afterwards. Returns false when nothing was registered (lr answers 0xe08
 * then); the parent tool saves and restores the pair the same way. */
static bool get_dlc_paths(u64 data_id, char *first, char *second, u8 attrs[0x20])
{
    struct {
        u64 data_id;
    } in = { data_id };
    struct {
        u8 attrs[0x20];
    } out = {{0}};
    char a[0x300] = {0};
    char b[0x300] = {0};

    Result rc = serviceDispatchInOut(&dlc_resolver, 5, in, out,
                                     .buffer_attrs = {
                                         SfBufferAttr_HipcMapAlias | SfBufferAttr_Out,
                                         SfBufferAttr_HipcMapAlias | SfBufferAttr_Out,
                                     },
                                     .buffers = {
                                         { a, sizeof(a) },
                                         { b, sizeof(b) },
                                     });
    if (R_FAILED(rc))
        return false;

    memcpy(first, a, 0x300);
    memcpy(second, b, 0x300);
    memcpy(attrs, out.attrs, 0x20);
    return true;
}

Result oz_mount_patched_romfs(u64 data_id, u64 application_id, u64 owner,
                              const char *patch_path, u8 patch_attributes,
                              const char *addon_path, u8 addon_attributes)
{
    if (romfs_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);

    Result rc = open_dlc_resolver();
    if (R_FAILED(rc))
        return rc;

    char prev[0x300];
    char prev_addon[0x300];
    u8 prev_attrs[0x20];
    memset(prev, 0, sizeof(prev));
    memset(prev_addon, 0, sizeof(prev_addon));
    memset(prev_attrs, 0, sizeof(prev_attrs));
    bool had_previous = get_dlc_paths(data_id, prev, prev_addon, prev_attrs);
    dump_log("%016" PRIx64 ": %s\n", data_id,
             had_previous
                 ? "the console has paths registered for it; they are put back after the dump"
                 : "no add-on paths were registered for it before this run");

    rc = register_dlc_paths(data_id, owner, patch_path, patch_attributes, addon_path,
                            addon_attributes);
    if (R_FAILED(rc))
        return rc;

    /* fs 202 OpenDataStorageByDataId: the parent sends 16 bytes with the data
     * id in the second half (engine/dlc.cjs, "Open patched DLC storage"). */
    struct {
        u64 pad;
        u64 data_id;
    } in = { 0, data_id };
    FsStorage storage = {0};
    rc = serviceDispatchIn(fsGetServiceSession(), 202, in,
                           .out_num_objects = 1,
                           .out_objects = &storage.s);
    if (R_FAILED(rc)) {
        dump_log("Open the patched data storage failed for %016" PRIx64 ": %08x\n",
                 data_id, (unsigned)rc);
    } else {
        rc = romfsMountFromStorage(storage, 0, "game");
        if (R_FAILED(rc)) {
            dump_log("Read the patched RomFS failed for %016" PRIx64 ": %08x\n",
                     data_id, (unsigned)rc);
            if (R_MODULE(rc) == Module_Libnx && R_DESCRIPTION(rc) == LibnxError_OutOfMemory)
                serviceClose(&storage.s);
        } else {
            romfs_mounted = true;
        }
    }

    unregister_dlc_paths(owner);
    if (had_previous) {
        /* Put the console's own pair back exactly as the Get call returned it:
         * the two path buffers, and the attributes in the 0x10 structs the
         * register call takes. The application id is the title being dumped,
         * which is what the parent uses when it restores. */
        register_dlc_paths(data_id, application_id, prev, prev_attrs[0], prev_addon,
                           prev_attrs[0x10]);
    }
    return rc;
}
