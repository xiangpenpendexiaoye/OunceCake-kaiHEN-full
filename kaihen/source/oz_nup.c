#include "oz_nup.h"
#include "log.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch/crypto/sha256.h>

/*
 * NUP v1 writer, adapted from KaiDump's nup.c (keep the direct-to-file path
 * only; the TAR and extracted modes have their own code paths in copy.c).
 *
 * Layout (all little endian):
 *
 *   0x000  header 0x80   "NUP\1", header_size 0x80, header_version 1,
 *                        toc_offset, toc_size, sha256(TOC), blob_offset,
 *                        file_size, package_count, flags, uuid[16]
 *   toc_offset           TOC header 0x30 + package records 0x40 each +
 *                        dir records 0x18 each + file records 0x50 each +
 *                        children u32[] + name pool
 *   blob_offset          file extents, 16-byte aligned
 *                        package meta blocks right after the last extent
 *
 * The uuid is sha256(pack('<QIB', title_id, version, kind) per package)[:16],
 * so the console treats a different package list as a different install.
 */

#define NUP_HEADER_SIZE 0x80
#define NUP_NO_DIR 0xFFFFFFFFu
#define NUP_ALIGN 16

typedef struct {
    bool directory;
    uint32_t index;
    char *name;
} PlanChild;

typedef struct {
    char *name;
    PlanChild *children;
    size_t child_count;
    size_t child_capacity;
    uint32_t first_child;
    uint32_t name_offset;
} PlanDir;

typedef struct {
    char *name;
    char *path;
    uint64_t size;
    uint64_t extent_offset;
    uint64_t extent_size;
    uint8_t hash[32];
    uint32_t name_offset;
} PlanFile;

typedef struct {
    uint64_t title_id;
    uint32_t root_dir;
    uint32_t exefs_dir;
    uint32_t romfs_dir;
    uint32_t version;
    uint32_t first_file;
    uint32_t file_count;
    uint8_t kind;
    uint8_t flags;
    uint8_t *meta;
    size_t meta_size;
    uint64_t meta_offset;
} PlanPackage;

typedef struct {
    const OzNupInput *inputs;
    PlanPackage *packages;
    size_t package_count;
    PlanDir *dirs;
    size_t dir_count;
    size_t dir_capacity;
    PlanFile *files;
    size_t file_count;
    size_t file_capacity;
    uint64_t toc_size;
    uint64_t blob_offset;
    uint64_t file_size;
} Plan;

typedef struct __attribute__((packed)) {
    uint8_t magic[4];
    uint16_t header_size;
    uint16_t header_version;
    uint64_t toc_offset;
    uint64_t toc_size;
    uint8_t toc_hash[32];
    uint64_t blob_offset;
    uint64_t file_size;
    uint32_t package_count;
    uint32_t flags;
    uint8_t uuid[16];
    uint8_t reserved[32];
} NupHeader;

typedef struct __attribute__((packed)) {
    uint8_t magic[4];
    uint32_t package_count;
    uint64_t dir_count;
    uint64_t file_count;
    uint64_t string_pool_offset;
    uint64_t string_pool_size;
    uint64_t reserved;
} NupTocHeader;

typedef struct __attribute__((packed)) {
    uint64_t title_id;
    uint32_t root_dir;
    uint32_t exefs_dir;
    uint32_t romfs_dir;
    uint32_t version;
    uint8_t kind;
    uint8_t flags;
    uint16_t reserved;
    uint32_t reserved2;
    uint64_t meta_offset;
    uint32_t meta_size;
    uint8_t reserved3[20];
} NupPackageRecord;

typedef struct __attribute__((packed)) {
    uint32_t name_offset;
    uint32_t name_length;
    uint32_t first_child;
    uint32_t child_count;
    uint64_t reserved;
} NupDirRecord;

typedef struct __attribute__((packed)) {
    uint32_t name_offset;
    uint32_t name_length;
    uint64_t size;
    uint64_t extent_offset;
    uint64_t extent_size;
    uint8_t hash[32];
    uint8_t codec;
    uint8_t codec_flags;
    uint16_t reserved2;
    uint8_t reserved3[12];
} NupFileRecord;

_Static_assert(sizeof(NupHeader) == 0x80, "NUP header size");
_Static_assert(sizeof(NupTocHeader) == 0x30, "NUP TOC header size");
_Static_assert(sizeof(NupPackageRecord) == 0x40, "NUP package size");
_Static_assert(sizeof(NupDirRecord) == 0x18, "NUP directory size");
_Static_assert(sizeof(NupFileRecord) == 0x50, "NUP file size");

static Result io_error(void)
{
    return MAKERESULT(Module_Libnx, LibnxError_IoError);
}

static uint64_t align_up(uint64_t value, uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static char *join_path(const char *parent, const char *name)
{
    size_t parent_length = strlen(parent);
    size_t name_length = strlen(name);
    bool slash = parent_length && parent[parent_length - 1] != '/';
    char *path = malloc(parent_length + slash + name_length + 1);
    if (!path)
        return NULL;
    memcpy(path, parent, parent_length);
    if (slash)
        path[parent_length++] = '/';
    memcpy(path + parent_length, name, name_length + 1);
    return path;
}

static bool grow_array(void **array, size_t *capacity, size_t wanted, size_t element_size)
{
    if (*capacity >= wanted)
        return true;
    size_t next = *capacity ? *capacity * 2 : 32;
    while (next < wanted)
        next *= 2;
    void *grown = realloc(*array, next * element_size);
    if (!grown)
        return false;
    *array = grown;
    *capacity = next;
    return true;
}

static Result add_directory(Plan *plan, const char *name, uint32_t *out_index)
{
    if (!grow_array((void **)&plan->dirs, &plan->dir_capacity, plan->dir_count + 1,
                    sizeof(*plan->dirs)))
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    uint32_t index = (uint32_t)plan->dir_count++;
    plan->dirs[index] = (PlanDir){ .name = strdup(name) };
    if (!plan->dirs[index].name)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    *out_index = index;
    return 0;
}

static bool add_child(PlanDir *dir, bool directory, uint32_t index, const char *name)
{
    if (!grow_array((void **)&dir->children, &dir->child_capacity, dir->child_count + 1,
                    sizeof(*dir->children)))
        return false;
    PlanChild *child = &dir->children[dir->child_count++];
    child->directory = directory;
    child->index = index;
    child->name = strdup(name);
    return child->name != NULL;
}

static int child_compare(const void *left, const void *right)
{
    const PlanChild *a = left;
    const PlanChild *b = right;
    return strcmp(a->name, b->name);
}

static Result scan_directory(Plan *plan, const char *path, const char *name,
                             uint32_t *out_index)
{
    uint32_t dir_index = 0;
    Result result = add_directory(plan, name, &dir_index);
    if (R_FAILED(result))
        return result;

    DIR *directory = opendir(path);
    if (!directory)
        return io_error();
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char *child_path = join_path(path, entry->d_name);
        if (!child_path) {
            result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            break;
        }
        struct stat info;
        if (stat(child_path, &info) != 0) {
            free(child_path);
            result = io_error();
            break;
        }
        if (S_ISDIR(info.st_mode)) {
            uint32_t child_index = 0;
            result = scan_directory(plan, child_path, entry->d_name, &child_index);
            if (R_SUCCEEDED(result) &&
                !add_child(&plan->dirs[dir_index], true, child_index, entry->d_name))
                result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            free(child_path);
        } else if (S_ISREG(info.st_mode)) {
            if (!grow_array((void **)&plan->files, &plan->file_capacity,
                            plan->file_count + 1, sizeof(*plan->files))) {
                free(child_path);
                result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
                break;
            }
            uint32_t file_index = (uint32_t)plan->file_count++;
            plan->files[file_index] = (PlanFile){
                .name = strdup(entry->d_name),
                .path = child_path,
                .size = (uint64_t)info.st_size,
            };
            if (!plan->files[file_index].name ||
                !add_child(&plan->dirs[dir_index], false, file_index, entry->d_name))
                result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        } else {
            free(child_path);
        }
        if (R_FAILED(result))
            break;
    }
    closedir(directory);
    if (R_SUCCEEDED(result) && plan->dirs[dir_index].child_count > 1)
        qsort(plan->dirs[dir_index].children, plan->dirs[dir_index].child_count,
              sizeof(*plan->dirs[dir_index].children), child_compare);
    if (R_SUCCEEDED(result))
        *out_index = dir_index;
    return result;
}

/* Package meta blocks: a TLV list per package, stored after the blob region.
 * Records are sorted by type; for a type that appears twice the package-level
 * record (NPDM, build ID, provenance) wins. */
#define NUP_NPDM_MAX_SIZE (256 * 1024)
#define NUP_META_MAX_RECORDS 32

typedef struct {
    uint16_t type;
    const uint8_t *data;
    uint32_t size;
} MetaRecord;

static void add_meta_record(MetaRecord *records, size_t *count, uint16_t type,
                            const void *data, uint32_t size)
{
    if (*count >= NUP_META_MAX_RECORDS)
        return;
    records[(*count)++] = (MetaRecord){ type, data, size };
}

static bool read_exefs_file(const char *exefs, const char *name, void *buffer, size_t size)
{
    char *path = join_path(exefs, name);
    if (!path)
        return false;
    FILE *file = fopen(path, "rb");
    free(path);
    if (!file)
        return false;
    bool ok = fread(buffer, 1, size, file) == size;
    fclose(file);
    return ok;
}

static Result build_package_meta(PlanPackage *package, const char *exefs, const OzNupInput *input)
{
    MetaRecord records[NUP_META_MAX_RECORDS];
    size_t count = 0;

    if (exefs && exefs[0]) {
        static uint8_t npdm[NUP_NPDM_MAX_SIZE];
        char *npdm_path = join_path(exefs, "main.npdm");
        struct stat info;
        if (npdm_path && stat(npdm_path, &info) == 0 && info.st_size > 0 &&
            (uint64_t)info.st_size <= sizeof(npdm)) {
            if (read_exefs_file(exefs, "main.npdm", npdm, (size_t)info.st_size))
                add_meta_record(records, &count, 0x0001 /* NPDM */, npdm,
                                (uint32_t)info.st_size);
        }
        free(npdm_path);

        /* Build ID = ModuleId, bytes 0x40..0x60 of main (NSO0 or NRO0). */
        uint8_t header[0x60];
        if (read_exefs_file(exefs, "main", header, sizeof(header)) &&
            (!memcmp(header, "NSO0", 4) || !memcmp(header + 0x10, "NRO0", 4)))
            add_meta_record(records, &count, 0x0007 /* BUILD_ID */, header + 0x40, 0x20);
    }

    static const char source_dump[] = "OunceCake";
    add_meta_record(records, &count, 0x0008 /* SOURCE_DUMP */, source_dump,
                    sizeof(source_dump) - 1);

    const uint8_t *extra = input->meta;
    for (size_t at = 0; extra && at + 8 <= input->meta_size;) {
        uint16_t type = (uint16_t)(extra[at] | extra[at + 1] << 8);
        uint32_t size = (uint32_t)extra[at + 4] | (uint32_t)extra[at + 5] << 8 |
                        (uint32_t)extra[at + 6] << 16 | (uint32_t)extra[at + 7] << 24;
        if (size > input->meta_size - at - 8)
            break;
        add_meta_record(records, &count, type, extra + at + 8, size);
        at += 8 + (size_t)size;
    }

    /* Stable insertion sort by type, then drop later duplicates. */
    for (size_t i = 1; i < count; ++i) {
        MetaRecord record = records[i];
        size_t j = i;
        while (j && records[j - 1].type > record.type) {
            records[j] = records[j - 1];
            --j;
        }
        records[j] = record;
    }
    size_t total = 0;
    for (size_t i = 0; i < count; ++i)
        if (!i || records[i].type != records[i - 1].type)
            total += 8 + records[i].size;

    Result result = 0;
    uint8_t *block = total ? malloc(total) : NULL;
    if (total && !block)
        result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    else {
        size_t at = 0;
        for (size_t i = 0; i < count; ++i) {
            if (i && records[i].type == records[i - 1].type)
                continue;
            const MetaRecord *record = &records[i];
            block[at + 0] = (uint8_t)record->type;
            block[at + 1] = (uint8_t)(record->type >> 8);
            block[at + 2] = block[at + 3] = 0;
            for (int b = 0; b < 4; ++b)
                block[at + 4 + b] = (uint8_t)(record->size >> (8 * b));
            memcpy(block + at + 8, record->data, record->size);
            at += 8 + record->size;
        }
        package->meta = block;
        package->meta_size = total;
    }
    /* The NPDM record's data was malloc'd and is no longer referenced. */
    return result;
}

static void free_plan(Plan *plan)
{
    for (size_t i = 0; i < plan->dir_count; ++i) {
        free(plan->dirs[i].name);
        for (size_t j = 0; j < plan->dirs[i].child_count; ++j)
            free(plan->dirs[i].children[j].name);
        free(plan->dirs[i].children);
    }
    for (size_t i = 0; i < plan->file_count; ++i) {
        free(plan->files[i].name);
        free(plan->files[i].path);
    }
    for (size_t i = 0; plan->packages && i < plan->package_count; ++i)
        free(plan->packages[i].meta);
    free(plan->dirs);
    free(plan->files);
    free(plan->packages);
    memset(plan, 0, sizeof(*plan));
}

static Result scan_sources(Plan *plan, const OzNupInput *inputs, int input_count,
                           OzNupMountFn mount, OzNupUnmountFn unmount, void *user,
                           OzNupProgressFn progress, uint64_t *byte_count,
                           unsigned *file_count)
{
    (void)progress;
    (void)byte_count;
    (void)file_count;
    plan->inputs = inputs;
    plan->packages = calloc((size_t)input_count, sizeof(*plan->packages));
    if (!plan->packages)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    plan->package_count = (size_t)input_count;

    Result result = 0;
    for (int i = 0; i < input_count; ++i) {
        uint32_t root = 0;
        result = add_directory(plan, "", &root);
        if (R_FAILED(result))
            return result;
        PlanPackage *package = &plan->packages[i];
        *package = (PlanPackage){
            .title_id = inputs[i].title_id,
            .root_dir = root,
            .exefs_dir = NUP_NO_DIR,
            .romfs_dir = NUP_NO_DIR,
            .version = inputs[i].version,
            .first_file = (uint32_t)plan->file_count,
            .kind = inputs[i].kind,
            .flags = inputs[i].flags,
        };

        char exefs[FS_MAX_PATH] = "";
        char romfs[FS_MAX_PATH] = "";
        result = mount(inputs[i].user, exefs, sizeof(exefs), romfs, sizeof(romfs));
        if (R_SUCCEEDED(result) && exefs[0]) {
            result = scan_directory(plan, exefs, "exefs", &package->exefs_dir);
            if (R_SUCCEEDED(result) &&
                !add_child(&plan->dirs[root], true, package->exefs_dir, "exefs"))
                result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        }
        if (R_SUCCEEDED(result) && romfs[0]) {
            result = scan_directory(plan, romfs, "romfs", &package->romfs_dir);
            if (R_SUCCEEDED(result) &&
                !add_child(&plan->dirs[root], true, package->romfs_dir, "romfs"))
                result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        }
        if (R_SUCCEEDED(result))
            result = build_package_meta(package, exefs, &inputs[i]);
        unmount(user);
        if (R_FAILED(result))
            return result;
        if (!exefs[0] && !romfs[0])
            return MAKERESULT(Module_Libnx, LibnxError_NotFound);
        package->file_count = (uint32_t)plan->file_count - package->first_file;
    }

    uint64_t child_count = 0;
    uint64_t string_size = 0;
    for (size_t i = 0; i < plan->dir_count; ++i) {
        child_count += plan->dirs[i].child_count;
        string_size += strlen(plan->dirs[i].name);
    }
    for (size_t i = 0; i < plan->file_count; ++i)
        string_size += strlen(plan->files[i].name);
    plan->toc_size = sizeof(NupTocHeader) +
                     plan->package_count * sizeof(NupPackageRecord) +
                     plan->dir_count * sizeof(NupDirRecord) +
                     plan->file_count * sizeof(NupFileRecord) +
                     child_count * sizeof(uint32_t) + string_size;
    plan->blob_offset = align_up(NUP_HEADER_SIZE + plan->toc_size, NUP_ALIGN);

    uint64_t position = plan->blob_offset;
    for (size_t i = 0; i < plan->file_count; ++i) {
        PlanFile *file = &plan->files[i];
        if (file->size)
            position = align_up(position, NUP_ALIGN);
        file->extent_offset = position;
        file->extent_size = file->size;
        position += file->size;
    }
    for (size_t i = 0; i < plan->package_count; ++i) {
        PlanPackage *package = &plan->packages[i];
        if (!package->meta_size)
            continue;
        package->meta_offset = position;
        position += package->meta_size;
    }
    plan->file_size = position;
    return 0;
}

static Result build_prefix(Plan *plan, uint8_t **out_prefix)
{
    if (plan->blob_offset > SIZE_MAX)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    uint8_t *prefix = calloc(1, (size_t)plan->blob_offset);
    if (!prefix)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    uint8_t *toc = prefix + NUP_HEADER_SIZE;
    NupTocHeader *toc_header = (NupTocHeader *)toc;
    memcpy(toc_header->magic, "TOC\1", 4);
    toc_header->package_count = (uint32_t)plan->package_count;
    toc_header->dir_count = plan->dir_count;
    toc_header->file_count = plan->file_count;

    uint64_t child_count = 0;
    uint64_t string_size = 0;
    for (size_t i = 0; i < plan->dir_count; ++i) {
        child_count += plan->dirs[i].child_count;
        string_size += strlen(plan->dirs[i].name);
    }
    for (size_t i = 0; i < plan->file_count; ++i)
        string_size += strlen(plan->files[i].name);

    size_t packages_at = sizeof(*toc_header);
    size_t dirs_at = packages_at + plan->package_count * sizeof(NupPackageRecord);
    size_t files_at = dirs_at + plan->dir_count * sizeof(NupDirRecord);
    size_t children_at = files_at + plan->file_count * sizeof(NupFileRecord);
    size_t strings_at = children_at + (size_t)child_count * sizeof(uint32_t);
    toc_header->string_pool_offset = strings_at;
    toc_header->string_pool_size = string_size;

    NupPackageRecord *packages = (NupPackageRecord *)(toc + packages_at);
    for (size_t i = 0; i < plan->package_count; ++i) {
        PlanPackage *source = &plan->packages[i];
        packages[i] = (NupPackageRecord){
            .title_id = source->title_id,
            .root_dir = source->root_dir,
            .exefs_dir = source->exefs_dir,
            .romfs_dir = source->romfs_dir,
            .version = source->version,
            .kind = source->kind,
            .flags = source->flags,
            .meta_offset = source->meta_offset,
            .meta_size = (uint32_t)source->meta_size,
        };
    }

    NupDirRecord *dirs = (NupDirRecord *)(toc + dirs_at);
    NupFileRecord *files = (NupFileRecord *)(toc + files_at);
    uint32_t *children = (uint32_t *)(toc + children_at);
    uint8_t *strings = toc + strings_at;
    uint32_t child_at = 0;
    uint32_t string_at = 0;
    for (size_t i = 0; i < plan->dir_count; ++i) {
        PlanDir *source = &plan->dirs[i];
        size_t length = strlen(source->name);
        source->first_child = child_at;
        source->name_offset = string_at;
        memcpy(strings + string_at, source->name, length);
        string_at += (uint32_t)length;
        dirs[i] = (NupDirRecord){
            .name_offset = source->name_offset,
            .name_length = (uint32_t)length,
            .first_child = source->first_child,
            .child_count = (uint32_t)source->child_count,
        };
        for (size_t j = 0; j < source->child_count; ++j) {
            PlanChild *child = &source->children[j];
            children[child_at++] = child->directory ? child->index
                                                    : (uint32_t)plan->dir_count + child->index;
        }
    }
    for (size_t i = 0; i < plan->file_count; ++i) {
        PlanFile *source = &plan->files[i];
        size_t length = strlen(source->name);
        source->name_offset = string_at;
        memcpy(strings + string_at, source->name, length);
        string_at += (uint32_t)length;
        files[i] = (NupFileRecord){
            .name_offset = source->name_offset,
            .name_length = (uint32_t)length,
            .size = source->size,
            .extent_offset = source->size ? source->extent_offset : 0,
            .extent_size = source->extent_size,
            .codec = 0,
        };
        memcpy(files[i].hash, source->hash, sizeof(source->hash));
    }

    NupHeader *header = (NupHeader *)prefix;
    memcpy(header->magic, "NUP\1", 4);
    header->header_size = NUP_HEADER_SIZE;
    header->header_version = 1;
    header->toc_offset = NUP_HEADER_SIZE;
    header->toc_size = plan->toc_size;
    header->blob_offset = plan->blob_offset;
    header->file_size = plan->file_size;
    header->package_count = (uint32_t)plan->package_count;
    sha256CalculateHash(header->toc_hash, toc, (size_t)plan->toc_size);
    Sha256Context uuid_hash;
    sha256ContextCreate(&uuid_hash);
    for (size_t i = 0; i < plan->package_count; ++i) {
        sha256ContextUpdate(&uuid_hash, &plan->packages[i].title_id, 8);
        sha256ContextUpdate(&uuid_hash, &plan->packages[i].version, 4);
        sha256ContextUpdate(&uuid_hash, &plan->packages[i].kind, 1);
    }
    uint8_t uuid[32];
    sha256ContextGetHash(&uuid_hash, uuid);
    memcpy(header->uuid, uuid, sizeof(header->uuid));
    *out_prefix = prefix;
    return 0;
}

static Result write_zeros(FILE *output, uint64_t count)
{
    static const uint8_t zeros[256] = { 0 };
    while (count) {
        size_t chunk = count > sizeof(zeros) ? sizeof(zeros) : (size_t)count;
        if (fwrite(zeros, 1, chunk, output) != chunk)
            return io_error();
        count -= chunk;
    }
    return 0;
}

static Result read_and_hash_file(PlanFile *file, FILE *output, void *buffer,
                                 size_t buffer_size, OzNupProgressFn progress,
                                 uint64_t *byte_count, unsigned *file_count)
{
    FILE *input = fopen(file->path, "rb");
    if (!input)
        return io_error();
    Sha256Context hash;
    sha256ContextCreate(&hash);
    uint64_t remaining = file->size;
    Result result = 0;
    while (remaining) {
        size_t wanted = remaining > buffer_size ? buffer_size : (size_t)remaining;
        size_t got = fread(buffer, 1, wanted, input);
        if (got != wanted || fwrite(buffer, 1, got, output) != got) {
            result = io_error();
            break;
        }
        sha256ContextUpdate(&hash, buffer, got);
        remaining -= got;
        *byte_count += got;
        if (progress && !progress(*byte_count, *file_count, file->path)) {
            result = MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen);
            break;
        }
    }
    fclose(input);
    if (R_SUCCEEDED(result)) {
        sha256ContextGetHash(&hash, file->hash);
        ++*file_count;
    }
    return result;
}

static Result process_files(Plan *plan, FILE *output, OzNupMountFn mount,
                            OzNupUnmountFn unmount, void *user, void *buffer,
                            size_t buffer_size, OzNupProgressFn progress,
                            uint64_t *byte_count, unsigned *file_count)
{
    Result result = 0;
    uint64_t position = plan->blob_offset;
    for (size_t package_index = 0;
         R_SUCCEEDED(result) && package_index < plan->package_count; ++package_index) {
        char exefs[FS_MAX_PATH] = "";
        char romfs[FS_MAX_PATH] = "";
        result = mount(plan->inputs[package_index].user, exefs, sizeof(exefs), romfs,
                       sizeof(romfs));
        if (R_FAILED(result))
            break;
        PlanPackage *package = &plan->packages[package_index];
        uint32_t end = package->first_file + package->file_count;
        for (uint32_t i = package->first_file; R_SUCCEEDED(result) && i < end; ++i) {
            PlanFile *file = &plan->files[i];
            if (file->size) {
                result = write_zeros(output, file->extent_offset - position);
                position = file->extent_offset;
            }
            if (R_SUCCEEDED(result))
                result = read_and_hash_file(file, output, buffer, buffer_size, progress,
                                            byte_count, file_count);
            if (R_SUCCEEDED(result))
                position += file->size;
        }
        unmount(user);
    }
    return result;
}

Result oz_nup_write(const char *path, const OzNupInput *inputs, int count,
                    OzNupMountFn mount, OzNupUnmountFn unmount, void *user,
                    OzNupProgressFn progress, u64 *total_bytes)
{
    if (!path || !inputs || count <= 0 || !mount || !unmount)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (total_bytes)
        *total_bytes = 0;

    Plan plan = { 0 };
    uint64_t byte_count = 0;
    unsigned file_count = 0;
    Result result = scan_sources(&plan, inputs, count, mount, unmount, user, progress,
                                 &byte_count, &file_count);
    if (R_SUCCEEDED(result) && total_bytes)
        *total_bytes = plan.file_size;

    FILE *output = NULL;
    void *output_buffer = NULL;
    void *copy_buffer = NULL;
    if (R_SUCCEEDED(result)) {
        output = fopen(path, "wb+");
        if (!output)
            result = io_error();
    }
    if (output) {
        output_buffer = malloc(1024 * 1024);
        if (output_buffer && setvbuf(output, output_buffer, _IOFBF, 1024 * 1024) != 0) {
            free(output_buffer);
            output_buffer = NULL;
        }
        copy_buffer = malloc(1024 * 1024);
        if (!copy_buffer)
            result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    if (R_SUCCEEDED(result) && ftruncate(fileno(output), (off_t)plan.file_size) != 0)
        result = io_error();
    if (R_SUCCEEDED(result))
        result = write_zeros(output, plan.blob_offset);
    byte_count = 0;
    file_count = 0;
    if (R_SUCCEEDED(result))
        result = process_files(&plan, output, mount, unmount, user, copy_buffer, 1024 * 1024,
                               progress, &byte_count, &file_count);
    for (size_t i = 0; R_SUCCEEDED(result) && i < plan.package_count; ++i) {
        const PlanPackage *package = &plan.packages[i];
        if (!package->meta_size)
            continue;
        if (fseeko(output, (off_t)package->meta_offset, SEEK_SET) != 0 ||
            fwrite(package->meta, 1, package->meta_size, output) != package->meta_size)
            result = io_error();
    }
    uint8_t *prefix = NULL;
    if (R_SUCCEEDED(result))
        result = build_prefix(&plan, &prefix);
    if (R_SUCCEEDED(result) &&
        (fseeko(output, 0, SEEK_SET) != 0 ||
         fwrite(prefix, 1, (size_t)plan.blob_offset, output) != plan.blob_offset))
        result = io_error();
    free(prefix);
    if (output && R_SUCCEEDED(result) && fflush(output) != 0)
        result = io_error();
    if (output && fclose(output) != 0 && R_SUCCEEDED(result))
        result = io_error();
    free(output_buffer);
    free(copy_buffer);
    if (R_FAILED(result)) {
        dump_log("NUP write failed: %08x\n", (unsigned)result);
        unlink(path);
    }
    free_plan(&plan);
    return result;
}
