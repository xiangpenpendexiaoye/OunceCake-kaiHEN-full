#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <switch.h>

/*
 * NUP v1 writer: the container SeedSwap and NSP Box read. One file holds every
 * package of a dump (the game, its add-ons) with a TOC of dirs/files and a TLV
 * meta block per package.
 */

/* Package kinds, the field SeedSwap reads as `kind`. SeedSwap knows 0..2. */
enum {
    OzNupKindBase = 0,
    OzNupKindUpdate = 1,
    OzNupKindAddon = 2,
};

typedef struct {
    u64 title_id;
    u32 version;
    u8 kind;
    u8 flags;
    /* Application-level meta TLVs for this package (NACP, icon, name, display
     * version, localized titles/icons), already serialized. NULL for a package
     * without one. The NPDM, build id and provenance TLVs are added here. */
    const void *meta;
    size_t meta_size;
    /* Handed back to the mount callbacks: what to read the files from. */
    void *user;
} OzNupInput;

/* Mounts a package's filesystems and writes the device path of each into the
 * buffers ("code:/" and "game:/"), or leaves one empty when the package has no
 * ExeFS / RomFS. */
typedef Result (*OzNupMountFn)(void *user, char *exefs, size_t exefs_size,
                               char *romfs, size_t romfs_size);
typedef void (*OzNupUnmountFn)(void *user);
/* Same shape as archive_tree()'s: false stops the write (the player cancelled). */
typedef bool (*OzNupProgressFn)(uint64_t bytes, unsigned files, const char *filename);

Result oz_nup_write(const char *path, const OzNupInput *inputs, int count,
                    OzNupMountFn mount, OzNupUnmountFn unmount, void *user,
                    OzNupProgressFn progress, u64 *total_bytes);
