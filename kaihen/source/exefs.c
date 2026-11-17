#include "card.h"
#include <kaihen.h>
#include <stdio.h>

static Service loader;
static bool code_mounted;

Result card_mount_exefs(u64 program_id, const char *content_path, FsContentAttributes attributes)
{
    if (code_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    if (!content_path)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    Service ro, hen;
    Result rc = kaihenGetRoSession(&ro);
    if (R_FAILED(rc)) {
        fprintf(stderr, "No kaiHEN RO session: %08x\n", rc);
        return rc;
    }
    rc = kaihenOpenHomebrewSession(&ro, &hen);
    if (R_FAILED(rc)) {
        fprintf(stderr, "Could not open HEN session: %08x\n", rc);
        return rc;
    }
    HenStatus status;
    rc = henGetStatus(&hen, &status);
    if (R_FAILED(rc)) {
        fprintf(stderr, "Could not query HEN version: %08x\n", rc);
        serviceClose(&hen);
        return rc;
    }
    // Loader-root command 23 first appeared in protocol 7.
    if (status.protocol_version < 7) {
        printf("kaiHEN protocol %u is too old; ExeFS needs 20261117b or newer.\n",
               status.protocol_version);
        serviceClose(&hen);
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    Handle root = INVALID_HANDLE;
    rc = henGetLoaderRoot(&hen, &root);
    serviceClose(&hen);
    if (R_FAILED(rc)) {
        fprintf(stderr, "Could not obtain loader root: %08x\n", rc);
        return rc;
    }
    serviceCreate(&loader, root);
    rc = serviceConvertToDomain(&loader);
    if (R_FAILED(rc)) {
        fprintf(stderr, "Could not convert loader root: %08x\n", rc);
        serviceClose(&loader);
        return rc;
    }

    const struct {
        u8 attributes;
        u8 storage_id;
        u64 program_id;
    } request = {attributes, NcmStorageId_GameCard, program_id};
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
        fprintf(stderr, "Cartridge CodeFS rejected: %08x\n", rc);
        serviceClose(&loader);
        return rc;
    }
    if (fsdevMountDevice("code", code_fs) == -1) {
        serviceClose(&loader);
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }
    code_mounted = true;
    return 0;
}

void card_unmount_exefs(void)
{
    if (code_mounted) {
        fsdevUnmountDevice("code");
        serviceClose(&loader);
        code_mounted = false;
    }
}
