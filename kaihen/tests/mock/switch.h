/*
 * Host stand-in for libnx + libkaihen, used only by tests/syntax.sh so the
 * dumper's sources can be parsed and type-checked without a Switch 2
 * toolchain. It is never part of the NRO build (SOURCES is source/ only).
 *
 * Declarations mirror the calls this fork makes, with the same shapes the
 * toolchain's wrappers use. Buffer and handle options of the dispatch macros
 * are accepted and ignored, the same way the compiler would skip them.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result;
typedef u32 Handle;

#define INVALID_HANDLE ((Handle)0)
#define MAKERESULT(module, description) ((((module) & 0x1ff) << 9) | ((description) & 0x1ff))
#define R_SUCCEEDED(res) ((res) == 0)
#define R_FAILED(res) ((res) != 0)
#define R_VALUE(res) (res)

typedef enum {
    Module_Libnx = 345,
} MockModule;

typedef enum {
    LibnxError_NotFound = 0,
    LibnxError_IoError,
    LibnxError_BadInput,
    LibnxError_ShouldNotHappen,
    LibnxError_OutOfMemory,
    LibnxError_AlreadyInitialized,
    LibnxError_NotInitialized,
} LibnxError;

#define FS_MAX_PATH 0x301

typedef struct {
    Handle handle;
    u32 object_id;
    u32 own_handle;
    u32 type;
} Service;

typedef struct {
    Service s;
} FsStorage;

typedef struct {
    Service s;
} FsFileSystem;
typedef FsFileSystem FsCodeInfo;

typedef enum {
    NcmStorageId_None = 0,
    NcmStorageId_Host = 1,
    NcmStorageId_GameCard = 2,
    NcmStorageId_NandSystem = 3,
    NcmStorageId_NandUser = 4,
    NcmStorageId_SdCard = 5,
} NcmStorageId;

typedef struct {
    u8 c[16];
} NcmContentId;

typedef enum {
    NcmContentType_Meta = 0,
    NcmContentType_Program = 1,
    NcmContentType_Data = 2,
    NcmContentType_Control = 3,
    NcmContentType_HtmlDocument = 4,
    NcmContentType_LegalInformation = 5,
    NcmContentType_DeltaFragment = 6,
} NcmContentType;

typedef struct {
    NcmContentId content_id;
    u8 content_type;
    u8 attr;
    u8 id_offset;
    u64 size;
} NcmContentInfo;

typedef struct {
    u64 id;
    u32 version;
    u8 type;
    u8 install_type;
    u8 padding[2];
} NcmContentMetaKey;

typedef enum {
    NcmContentMetaType_SystemProgram = 0x01,
    NcmContentMetaType_Application = 0x80,
    NcmContentMetaType_Patch = 0x81,
    NcmContentMetaType_AddOnContent = 0x82,
    NcmContentMetaType_DataPatch = 0x84,
} NcmContentMetaType;

typedef enum {
    NcmContentInstallType_Full = 0,
    NcmContentInstallType_FragmentOnly = 1,
    NcmContentInstallType_Unknown = 2,
} NcmContentInstallType;

typedef struct {
    Service s;
} NcmContentMetaDatabase;

typedef struct {
    Service s;
} NcmContentStorage;

typedef enum {
    FsContentAttributes_None = 0,
} FsContentAttributes;

typedef enum {
    SfBufferAttr_In = 0x1,
    SfBufferAttr_Out = 0x2,
    SfBufferAttr_HipcPointer = 0x4,
    SfBufferAttr_HipcMapAlias = 0x8,
    SfBufferAttr_HipcAutoSelect = 0x10,
} SfBufferAttr;

typedef enum {
    SfOutHandleAttr_HipcCopy = 0x10,
} SfOutHandleAttr;

Result mock_dispatch(Service *s, u32 command);
Result mock_dispatch_in(Service *s, u32 command, const void *in, size_t size);
Result mock_dispatch_out(const void *out, size_t size);

#define serviceDispatch(s, cmd, ...) mock_dispatch((s), (cmd))
#define serviceDispatchIn(s, cmd, in, ...) mock_dispatch_in((s), (cmd), &(in), sizeof(in))
#define serviceDispatchInOut(s, cmd, in, out, ...) \
    (mock_dispatch_in((s), (cmd), &(in), sizeof(in)), mock_dispatch_out(&(out), sizeof(out)))

Result serviceCreate(Service *s, Handle handle);
void serviceClose(Service *s);
Result serviceConvertToDomain(Service *s);
void serviceAssumeDomain(Service *s);

Result smInitialize(void);
void smExit(void);
Result smGetService(Service *s, const char *name);
Handle smGetServiceOverride(u32 name);
u32 smEncodeName(const char *name);

Result ncmInitialize(void);
void ncmExit(void);
Result ncmOpenContentMetaDatabase(NcmContentMetaDatabase *db, NcmStorageId storage_id);
void ncmContentMetaDatabaseClose(NcmContentMetaDatabase *db);
Result ncmContentMetaDatabaseList(NcmContentMetaDatabase *db, s32 *out_total_entries,
                                  s32 *out_entries_written, NcmContentMetaKey *out_info,
                                  size_t max_out_info, NcmContentMetaType meta_type,
                                  u64 application_id, u64 min_title_id, u64 max_title_id,
                                  NcmContentInstallType install_type);
Result ncmContentMetaDatabaseListContentInfo(NcmContentMetaDatabase *db, s32 *out_entries,
                                             NcmContentInfo *out_info, size_t max_out_info,
                                             const NcmContentMetaKey *key, s32 offset);
Result ncmOpenContentStorage(NcmContentStorage *cs, NcmStorageId storage_id);
void ncmContentStorageClose(NcmContentStorage *cs);
Result ncmContentStorageGetPath(NcmContentStorage *cs, char *out, size_t size,
                                const NcmContentId *content_id);

Service *fsGetServiceSession(void);
Result fsGetProgramId(u64 *out_program_id, const char *content_path, FsContentAttributes attr);

Result fsdevMountSdmc(void);
void *fsdevGetDeviceFileSystem(const char *name);
int fsdevMountDevice(const char *name, FsFileSystem fs);
int fsdevUnmountDevice(const char *name);

Result romfsMountFromStorage(FsStorage storage, u64 id, const char *name);
void romfsUnmount(const char *name);

/* hid */
typedef struct {
    u64 buttons;
} PadState;

typedef struct {
    int count;
    struct {
        u32 x, y;
    } touches[16];
} HidTouchScreenState;

enum {
    HidNpadStyleSet_NpadStandard = 1,
    HidNpadButton_A = 1u << 0,
    HidNpadButton_B = 1u << 1,
    HidNpadButton_Up = 1u << 2,
    HidNpadButton_Down = 1u << 3,
    HidNpadButton_Left = 1u << 4,
    HidNpadButton_Right = 1u << 5,
    HidNpadButton_Plus = 1u << 6,
    HidNpadButton_Minus = 1u << 7,
    HidNpadButton_Y = 1u << 9,
};

void padConfigureInput(u32 max_players, u64 style_set);
void padInitializeDefault(PadState *pad);
void padUpdate(PadState *pad);
u64 padGetButtonsDown(const PadState *pad);

Result hidGetTouchScreenStates(HidTouchScreenState *states, s32 count);
Result hidInitializeTouchScreen(void);
Result hidSetTouchScreenOutputRanges(s32 width, s32 height);

/* framebuffer / window */
typedef struct {
    void *data;
} NWindow;

typedef struct {
    void *data;
} Framebuffer;

enum { PIXEL_FORMAT_RGBA_8888 = 0 };

NWindow *nwindowGetDefault(void);
Result nwindowSetDimensions(NWindow *window, u32 width, u32 height);
Result framebufferCreate(Framebuffer *framebuffer, NWindow *window, u32 width, u32 height,
                         u32 format, u32 num_framebuffers);
Result framebufferMakeLinear(Framebuffer *framebuffer);
void framebufferClose(Framebuffer *framebuffer);
void *framebufferBegin(Framebuffer *framebuffer, u32 *out_stride);
void framebufferEnd(Framebuffer *framebuffer);

/* console fallback */
typedef struct {
    struct {
        const u16 *gfx;
    } font;
} PrintConsole;

PrintConsole *consoleInit(void *config);
PrintConsole *consoleGetDefault(void);
void consoleUpdate(void *context);
void consoleExit(void *context);

bool appletMainLoop(void);
void svcSleepThread(s64 nanoseconds);
u64 armGetSystemTick(void);
u64 armTicksToNs(u64 ticks);

/* set: system language, used to pick Chinese or English UI text */
typedef enum {
    SetLanguage_JA = 0,
    SetLanguage_ENUS = 1,
    SetLanguage_FR = 2,
    SetLanguage_DE = 3,
    SetLanguage_IT = 4,
    SetLanguage_ES = 5,
    SetLanguage_ZHCN = 6,
    SetLanguage_KO = 7,
    SetLanguage_NL = 8,
    SetLanguage_PT = 9,
    SetLanguage_RU = 10,
    SetLanguage_ZHTW = 11,
    SetLanguage_ENGB = 12,
    SetLanguage_FRCA = 13,
    SetLanguage_ES419 = 14,
    SetLanguage_ZHHANS = 15,
    SetLanguage_ZHHANT = 16,
    SetLanguage_PTBR = 17,
} SetLanguage;

Result setInitialize(void);
void setExit(void);
Result setGetSystemLanguage(u64 *LanguageCode);
Result setMakeLanguage(u64 LanguageCode, SetLanguage *Language);

/* ns: application control data, read to show the title name on screen */
typedef enum {
    NsApplicationControlSource_CacheOnly = 0,
    NsApplicationControlSource_Storage = 1,
    NsApplicationControlSource_StorageOnly = 2,
} NsApplicationControlSource;

typedef struct {
    char name[0x200];
    char author[0x100];
} NacpLanguageEntry;

typedef union {
    NacpLanguageEntry lang[16];
    struct {
        u16 buffer_size;
        u8 buffer[0x2FFE];
    } compressed_data;
} NacpLanguageEntryData;

typedef struct {
    NacpLanguageEntryData lang_data;
    u8 isbn[0x25];
    u8 startup_user_account;
    u8 user_account_switch_lock;
    u8 add_on_content_registration_type;
    u32 attribute_flag;
    u32 supported_language_flag;
    u32 parental_control_flag;
    u8 screenshot;
    u8 video_capture;
    u8 data_loss_confirmation;
    u8 play_log_policy;
    u64 presence_group_id;
    s8 rating_age[0x20];
    char display_version[0x10];
    u8 titles_data_format;
    u8 acd_index;
} NacpStruct;

typedef struct {
    NacpStruct nacp;
    u8 icon[0x20000];
} NsApplicationControlData;

Result nsInitialize(void);
void nsExit(void);
Result nsGetApplicationControlData(NsApplicationControlSource source, u64 application_id,
                                   NsApplicationControlData *buffer, size_t size,
                                   u64 *actual_size);
