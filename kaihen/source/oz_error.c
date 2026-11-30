#include "oz.h"
#include "log.h"

#include <inttypes.h>

/*
 * Result names lifted from the parent tool (engine/protocol.cjs). Only the
 * canonical description is compared, so a module-specific number still maps
 * to the right explanation.
 */
static const struct {
    Result canonical;
    const char *name;
} names[] = {
    { 0x000e05, "ContentMetaNotFound" },
    { 0x01e005, "InvalidContentMetaKey" },
    { 0x339a02, "ProgramInfoNotFound" },
    { 0x07d202, "PartitionNotFound" },
    { 0x07d802, "NcaExternalKeyNotFound (title key or license missing)" },
    { 0x1fb402, "RomNcaHeaderSignature1VerificationFailed" },
    { 0x235e02, "InvalidNcaId" },
    { 0x244802, "PartitionSignatureVerificationFailed" },
    { 0x320002, "PermissionDenied" },
    { 0x021005, "SdCardContentMetaDatabaseNotActive" },
    { 0x020a05, "GameCardContentMetaDatabaseNotActive" },
    { 0x001491, "EsTitleKeyNotPrepared" },
    { 0x000691, "EsTitleKeyNotPrepared" },
    /* ES rejecting the request itself rather than deferring it. Atmosphère
     * surfaces this same value as error 2001-0123, a generic failure. */
    { 0x00f601, "EsRequestRejected (generic)" },
};

const char *oz_result_name(Result rc)
{
    Result canonical = rc & 0x3fffff;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (names[i].canonical == canonical)
            return names[i].name;
    return "UnknownResult";
}

void oz_log_result(const char *what, Result rc)
{
    dump_log("%s: %08" PRIx32 " (%s)\n", what, (uint32_t)rc, oz_result_name(rc));
}
