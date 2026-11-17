#include "card.h"

#include <string.h>

Result card_mount_romfs(const char *content_path, FsContentAttributes attributes)
{
    if (!content_path || (unsigned)attributes > 0xf)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    size_t length = strnlen(content_path, FS_MAX_PATH);
    if (!length || length == FS_MAX_PATH)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    char path[FS_MAX_PATH] = {0};
    memcpy(path, content_path, length);
    const struct {
        u8 attributes;
        u8 padding[3];
        u32 fs_type;
    } in = { .attributes = attributes, .fs_type = 1 };
    FsStorage storage = {0};
    Result rc = serviceDispatchIn(fsGetServiceSession(), 206, in,
        .buffer_attrs = { SfBufferAttr_HipcPointer | SfBufferAttr_In },
        .buffers = { { path, sizeof(path) } },
        .out_num_objects = 1,
        .out_objects = &storage.s,
    );
    if (R_FAILED(rc))
        return rc;

    return romfsMountFromStorage(storage, 0, "game");
}
