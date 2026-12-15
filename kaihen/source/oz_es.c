#include "oz.h"
#include "log.h"

#include <string.h>

/*
 * Title-key preparation, ported from the parent tool's
 * prepareInstalledLicense (engine/program.cjs).
 *
 * Nothing is decrypted here: the content manager tells us the rights id of an
 * installed content, and the ES service is asked to prepare that title key for
 * the filesystem, exactly like the console does when it launches a game.
 *
 * Two steps of the parent are deliberately not reproduced:
 *
 *  - Its "Verify licensed content title" (engine/program.cjs:61) is not an ES
 *    call; it is the filesystem's path-based program-id read, which this port
 *    already performs through oz_program_id().
 *  - Its export-rights fallback (ES 2001/1/2/3/17) and the trailing "Activate
 *    prepared title keys" (ES 102, engine/program.cjs:205) both hang off the
 *    export context, which needs an application identity and account
 *    enumeration. A homebrew process has neither, so when ES refuses the plain
 *    request there is no second path to try.
 *
 * Consequently the caller is told whether a retry is worth anything. Repeating
 * this call after a refusal only burns one FS session per attempt and cannot
 * change the answer — the log of a digital base used to show exactly that:
 * five identical 0000f601 refusals per layer.
 */

/* ES answers 0x1491 / 0x691 when the title key it was asked about simply has
 * not been prepared yet. That is the only refusal a later attempt can resolve;
 * every other result is a decision, not a delay. */
static bool retryable(Result rc)
{
    u32 canonical = rc & 0x3fffff;
    return canonical == 0x1491 || canonical == 0x691;
}

bool oz_es_prepare(u8 storage, const OzContent *content)
{
    u8 rights[16];
    u8 generation = 0;
    Result rc = oz_content_rights(storage, content, rights, &generation);
    if (R_FAILED(rc)) {
        oz_log_result("Read installed content rights identity", rc);
        return false;
    }

    bool empty = true;
    for (int i = 0; i < (int)sizeof(rights) && empty; ++i)
        empty = rights[i] == 0;
    if (empty) {
        dump_log("No rights id for this content; the console mounts it without a ticket.\n");
        return false;
    }

    /* Bit 52 of the second half of the rights id marks content that has to be
     * read through an original-content (game card) mount. Standalone ES
     * preparation does not apply to it, which is why the parent tool gives up
     * on such a content with GAME_ORIGINAL_CONTENT_REQUIRED rather than asking
     * ES (engine/program.cjs:107). */
    u64 tail = 0;
    memcpy(&tail, rights + 8, sizeof(tail));
    if (tail & (1ull << 52)) {
        dump_log("Content %02x%02x%02x%02x requires an original-content mount; "
                 "ES preparation does not apply to it\n",
                 (unsigned)rights[0], (unsigned)rights[1],
                 (unsigned)rights[2], (unsigned)rights[3]);
        return false;
    }

    Service es;
    rc = smInitialize();
    if (R_FAILED(rc) && rc != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return false;

    rc = smGetService(&es, "es");
    if (R_FAILED(rc)) {
        oz_log_result("Open ES service", rc);
        return false;
    }

    /* MapAlias, not AutoSelect: the parent sends plain MapTransfer descriptors
     * (mode 0) and the service parses what its interface declares. AutoSelect
     * makes libnx pick Pointer for a 16-byte buffer, a descriptor type the
     * handler never asked for — one plausible source of a bare 0xF601. */
    u8 key_generation[4] = {generation, 0, 0, 0};
    rc = serviceDispatch(&es, 503,
        .buffer_attrs = {
            SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
            SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
        },
        .buffers = {
            { rights, sizeof(rights) },
            { key_generation, sizeof(key_generation) },
        });

    serviceClose(&es);

    if (R_SUCCEEDED(rc)) {
        dump_log("Prepared the installed title key for this content.\n");
        return true;
    }

    oz_log_result("ES prepare installed title license", rc);

    if (!retryable(rc)) {
        dump_log("ES refused the request itself, not the timing of it; the title "
                 "key cannot be obtained from homebrew for this content\n");
        return false;
    }

    dump_log("ES has not prepared this key yet; a later attempt may succeed.\n");
    return true;
}

/* The same rights read without the ES round trip: a data patch's rights id
 * carries the original-content mark, and asking ES for that rights id is a
 * refusal by design (the parent throws GAME_ORIGINAL_CONTENT_REQUIRED). The
 * caller then asks for the license of the content the patch belongs to. */
bool oz_es_original_required(u8 storage, const OzContent *content)
{
    u8 rights[16];
    u8 generation = 0;
    Result rc = oz_content_rights(storage, content, rights, &generation);
    if (R_FAILED(rc)) {
        oz_log_result("Read installed content rights identity", rc);
        return false;
    }

    u64 tail = 0;
    memcpy(&tail, rights + 8, sizeof(tail));
    return (tail & (1ull << 52)) != 0;
}
