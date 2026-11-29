#include "oz.h"
#include "log.h"

#include <string.h>

/*
 * Title-key preparation, ported from the parent tool's
 * prepareInstalledLicense (engine/program.cjs).
 *
 * Nothing is decrypted here: the content manager tells us the rights id of an
 * installed content, and the ES service is asked to prepare that title key for
 * the filesystem, exactly like the console does when it launches a game. If ES
 * refuses (0x1491/0x691), the parent tool falls back to an "export rights
 * context" that needs an application identity and account enumeration; that
 * path is not ported, because homebrew is not an application.
 */

typedef struct {
    u8 rights[16];
    u8 generation;
    u8 padding[3];
} RightsInfo;

/* NcmContentStorage command 20, as the parent tool sends it. */
static Result read_rights(u8 storage, const OzContent *content, RightsInfo *out)
{
    Service *service = NULL;
    Result rc = oz_content_storage_service(storage, &service);
    if (R_FAILED(rc))
        return rc;

    memset(out, 0, sizeof(*out));
    struct {
        NcmContentId id;
        u8 attributes;
        u8 padding[3];
    } in;
    memset(&in, 0, sizeof(in));
    in.id = content->id;
    in.attributes = content->attributes;

    return serviceDispatchInOut(service, 20, in, *out);
}

static bool empty(const u8 *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (bytes[i])
            return false;
    return true;
}

Result oz_es_prepare(u8 storage, const OzContent *content)
{
    RightsInfo rights;
    Result rc = read_rights(storage, content, &rights);
    if (R_FAILED(rc)) {
        oz_log_result("Read installed content rights identity", rc);
        return rc;
    }

    if (empty(rights.rights, sizeof(rights.rights))) {
        dump_log("No rights id for this content; the console mounts it without a ticket.\n");
        return 0;
    }

    Service es;
    rc = smInitialize();
    if (R_FAILED(rc) && rc != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return rc;

    rc = smGetService(&es, "es");
    if (R_FAILED(rc)) {
        oz_log_result("Open ES service", rc);
        return rc;
    }

    u8 generation[4] = {rights.generation, 0, 0, 0};
    rc = serviceDispatch(&es, 503,
        .buffer_attrs = {
            SfBufferAttr_HipcAutoSelect | SfBufferAttr_In,
            SfBufferAttr_HipcAutoSelect | SfBufferAttr_In,
        },
        .buffers = {
            { rights.rights, sizeof(rights.rights) },
            { generation, sizeof(generation) },
        });

    serviceClose(&es);

    if (R_FAILED(rc))
        oz_log_result("ES prepare installed title license", rc);
    else
        dump_log("Prepared the installed title key for this content.\n");
    return rc;
}
