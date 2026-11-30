#include "oz.h"
#include "log.h"

#include <kaihen.h>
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

Result oz_mount_romfs(const char *content_path, u8 attributes, u8 content_type)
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
    } in = { .attributes = attributes,
             .fs_type = content_type == NcmContentType_Data ? 6 : 1 };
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

void oz_unmount_romfs(void)
{
    if (romfs_mounted) {
        romfsUnmount("game");
        romfs_mounted = false;
    }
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
