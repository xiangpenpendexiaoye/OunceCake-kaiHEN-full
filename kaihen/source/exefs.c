#include "card.h"

static bool code_mounted;

Result card_mount_exefs(u64 program_id, const char *content_path, FsContentAttributes attributes)
{
    if (code_mounted)
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    if (!content_path)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (smGetServiceOverride(smEncodeName("fsp-ldr")) == INVALID_HANDLE)
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);

    Result rc = fsldrInitialize();
    if (R_FAILED(rc))
        return rc;

    FsCodeInfo code_info;
    FsFileSystem code_fs;
    rc = fsldrOpenCodeFileSystem(&code_info, program_id, NcmStorageId_GameCard,
                                 content_path, attributes, &code_fs);
    if (R_FAILED(rc)) {
        fsldrExit();
        return rc;
    }

    if (fsdevMountDevice("code", code_fs) == -1) {
        fsldrExit();
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }

    code_mounted = true;
    return 0;
}

void card_unmount_exefs(void)
{
    if (code_mounted) {
        fsdevUnmountDevice("code");
        fsldrExit();
        code_mounted = false;
    }
}
