// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  libSceSaveData's PS5 functions: the directory name search, Mount3 and Umount2, the
//               parameters and icon, and the transactions. A save is a folder of the user's
//               savedata_prospero/<title ID>, mounted at /savedata<slot>. No save data memory,
//               backups or events.
//   2026-12-23  sceSaveDataDelete.
//   2026-12-23  DescribeSave, for the save data dialog.
//   2026-12-25  sceSaveDataGetEventResult.
//   2026-12-29  The save data memory, with shadPS4's structs.

#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>
#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::SaveData {

constexpr u64 SAVE_DATA_BLOCK_SIZE = 32_KB;
constexpr u64 SAVE_DATA_BLOCKS_MIN = 48;
constexpr u64 SAVE_DATA_BLOCKS_MAX = 32768;
constexpr u32 SAVE_DATA_DIRNAME_MAX_COUNT = 1024;
constexpr size_t SAVE_DATA_MOUNT_MAX_COUNT = 16;
constexpr size_t SAVE_DATA_TRANSACTION_RESOURCE_MAX_COUNT = 16;
constexpr size_t SAVE_DATA_ICON_MAX_SIZE = 776 * 436 * 4;

// Mount3's modes. A save that's mounted read-only is writable from Prepare to the end of the
// update: RDWR isn't used.
constexpr u32 SAVE_DATA_MOUNT_MODE_RDONLY = 1u << 0;
constexpr u32 SAVE_DATA_MOUNT_MODE_RDWR = 1u << 1;
constexpr u32 SAVE_DATA_MOUNT_MODE_CREATE = 1u << 2;
constexpr u32 SAVE_DATA_MOUNT_MODE_COPY_ICON = 1u << 4;
constexpr u32 SAVE_DATA_MOUNT_MODE_CREATE2 = 1u << 5;
constexpr u32 SAVE_DATA_MOUNT_MODE_IGNORE_CREATE_LIMIT = 1u << 6;

// Mount3's status: whether it made the save.
constexpr u32 SAVE_DATA_MOUNT_STATUS_CREATED = 1;

// Umount2's modes. Without COMMIT, a save with an update that isn't committed stays mounted.
constexpr u32 SAVE_DATA_UMOUNT_MODE_COMMIT = 1u << 0;
constexpr u32 SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC = 1u << 16;

// Prepare's modes. An update that isn't committed leaves the save broken, unless DESTRUCT_OFF.
constexpr u32 SAVE_DATA_PREPARE_MODE_DESTRUCT_OFF = 1u << 0;
constexpr u32 SAVE_DATA_PREPARE_MODE_ENABLE_CANCEL = 1u << 1;
constexpr u32 SAVE_DATA_PREPARE_MODE_IGNORE_CANCEL_ON_HOST = 1u << 2;

constexpr u32 SAVE_DATA_COMMIT_MODE_BACKUP_ASYNC = 1;

// SetParam's types.
constexpr u32 SAVE_DATA_PARAM_TYPE_ALL = 0;
constexpr u32 SAVE_DATA_PARAM_TYPE_TITLE = 1;
constexpr u32 SAVE_DATA_PARAM_TYPE_SUB_TITLE = 2;
constexpr u32 SAVE_DATA_PARAM_TYPE_DETAIL = 3;
constexpr u32 SAVE_DATA_PARAM_TYPE_USER_PARAM = 4;

struct ProsperoSaveDataDirName {
    char data[32];
};

struct ProsperoSaveDataTitleId {
    char data[10];
    char padding[6];
};

enum class ProsperoSaveDataSortKey : u32 {
    DirName = 0,
    UserParam = 1,
    Blocks = 2,
    Mtime = 3,
    FreeBlocks = 5,
};

enum class ProsperoSaveDataSortOrder : u32 {
    Ascent = 0,
    Descent = 1,
};

struct ProsperoSaveDataParam {
    char title[128];
    char sub_title[128];
    char detail[1024];
    u32 user_param;
    s32 pad;
    s64 mtime;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataParam) == 0x530);

struct ProsperoSaveDataDirNameSearchCond {
    s32 user_id;
    s32 pad;
    const ProsperoSaveDataTitleId* title_id;
    const ProsperoSaveDataDirName* dir_name;
    ProsperoSaveDataSortKey key;
    ProsperoSaveDataSortOrder order;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDirNameSearchCond) == 0x40);

struct ProsperoSaveDataSearchInfo {
    u64 blocks;
    u64 free_blocks;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataSearchInfo) == 0x30);

struct ProsperoSaveDataDirNameSearchResult {
    u32 hit_num;
    s32 pad;
    ProsperoSaveDataDirName* dir_names;
    u32 dir_names_num;
    u32 set_num;
    ProsperoSaveDataParam* params;
    ProsperoSaveDataSearchInfo* infos;
    u8 reserved[12];
    s32 pad2;
};
static_assert(sizeof(ProsperoSaveDataDirNameSearchResult) == 0x38);

struct ProsperoSaveDataMountPoint {
    char data[16];
};

struct ProsperoSaveDataMount3 {
    s32 user_id;
    s32 pad;
    const ProsperoSaveDataDirName* dir_name;
    u64 blocks;
    u64 system_blocks;
    u32 mount_mode;
    s32 pad2;
    s32 resource;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataMount3) == 0x50);

struct ProsperoSaveDataMountResult {
    ProsperoSaveDataMountPoint mount_point;
    u64 required_blocks;
    u32 unused;
    u32 mount_status;
    u8 reserved[28];
    s32 pad;
};
static_assert(sizeof(ProsperoSaveDataMountResult) == 0x40);

struct ProsperoSaveDataIcon {
    void* buf;
    std::size_t buf_size;
    std::size_t data_size;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataIcon) == 0x38);

struct ProsperoSaveDataPrepareParam {
    s32 resource;
    u32 prepare_mode;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataPrepareParam) == 0x28);

struct ProsperoSaveDataCommitParam {
    s32 resource;
    u32 commit_mode;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataCommitParam) == 0x28);

struct ProsperoSaveDataDelete {
    s32 user_id;
    s32 pad;
    const ProsperoSaveDataTitleId* title_id;
    const ProsperoSaveDataDirName* dir_name;
    u32 unused;
    u8 reserved[32];
    s32 pad2;
};
static_assert(sizeof(ProsperoSaveDataDelete) == 0x40);

enum class ProsperoSaveDataEventType : u32 {
    UmountBackupEnd = 1,
    BackupEnd = 2,
    MemorySyncEnd = 3,
    CommitBackupEnd = 4,
};

// The end of something the library did in the background.
struct ProsperoSaveDataEvent {
    ProsperoSaveDataEventType type;
    s32 error_code;
    s32 user_id;
    s32 pad;
    ProsperoSaveDataTitleId title_id;
    ProsperoSaveDataDirName dir_name;
    u8 reserved[40];
};
static_assert(sizeof(ProsperoSaveDataEvent) == 0x68);

// A user's save data memory: saves of the library's own, one for each slot, that a game reads and
// writes without mounting them.
constexpr u32 SAVE_DATA_MEMORY_SLOTS = 4;

struct ProsperoSaveDataMemoryData {
    void* buf;
    u64 buf_size;
    s64 offset;
    u8 reserved[40];
};
static_assert(sizeof(ProsperoSaveDataMemoryData) == 0x40);

struct ProsperoSaveDataMemorySetup2 {
    u32 option;
    s32 user_id;
    u64 memory_size;
    u64 icon_memory_size;
    const ProsperoSaveDataParam* init_param;
    const ProsperoSaveDataIcon* init_icon;
    u32 slot_id;
    u8 reserved[20];
};
static_assert(sizeof(ProsperoSaveDataMemorySetup2) == 0x40);

struct ProsperoSaveDataMemorySetupResult {
    u64 existed_memory_size;
    u8 reserved[16];
};
static_assert(sizeof(ProsperoSaveDataMemorySetupResult) == 0x18);

struct ProsperoSaveDataMemoryGet2 {
    s32 user_id;
    s32 pad;
    ProsperoSaveDataMemoryData* data;
    ProsperoSaveDataParam* param;
    ProsperoSaveDataIcon* icon;
    u32 slot_id;
    u8 reserved[28];
};
static_assert(sizeof(ProsperoSaveDataMemoryGet2) == 0x40);

struct ProsperoSaveDataMemorySet2 {
    s32 user_id;
    s32 pad;
    const ProsperoSaveDataMemoryData* data;
    const ProsperoSaveDataParam* param;
    const ProsperoSaveDataIcon* icon;
    u32 data_num;
    u32 slot_id;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataMemorySet2) == 0x48);

struct ProsperoSaveDataMemorySync {
    s32 user_id;
    u32 slot_id;
    u32 option;
    u8 reserved[28];
};
static_assert(sizeof(ProsperoSaveDataMemorySync) == 0x28);

s32 PS5_SYSV_ABI sceSaveDataInitialize3(const void* init);
s32 PS5_SYSV_ABI sceSaveDataTerminate();
s32 PS5_SYSV_ABI sceSaveDataCreateTransactionResource(u32 size);
s32 PS5_SYSV_ABI sceSaveDataDeleteTransactionResource(s32 resource);
s32 PS5_SYSV_ABI sceSaveDataDirNameSearch(const ProsperoSaveDataDirNameSearchCond* cond,
                                          ProsperoSaveDataDirNameSearchResult* result);
s32 PS5_SYSV_ABI sceSaveDataMount3(const ProsperoSaveDataMount3* mount,
                                   ProsperoSaveDataMountResult* mount_result);
s32 PS5_SYSV_ABI sceSaveDataUmount2(u32 mode, const ProsperoSaveDataMountPoint* mount_point);
s32 PS5_SYSV_ABI sceSaveDataPrepare(const ProsperoSaveDataMountPoint* mount_point,
                                    const ProsperoSaveDataPrepareParam* param);
s32 PS5_SYSV_ABI sceSaveDataCommit(const ProsperoSaveDataCommitParam* param);
s32 PS5_SYSV_ABI sceSaveDataCancel(s32 resource);
s32 PS5_SYSV_ABI sceSaveDataDelete(const ProsperoSaveDataDelete* del);
s32 PS5_SYSV_ABI sceSaveDataSetParam(const ProsperoSaveDataMountPoint* mount_point, u32 param_type,
                                     const void* param_buf, std::size_t param_buf_size);
s32 PS5_SYSV_ABI sceSaveDataSaveIcon(const ProsperoSaveDataMountPoint* mount_point,
                                     const ProsperoSaveDataIcon* icon);

// Makes a slot's memory ready. The result is the size it had, 0 if it's new.
s32 PS5_SYSV_ABI sceSaveDataSetupSaveDataMemory2(const ProsperoSaveDataMemorySetup2* setup,
                                                 ProsperoSaveDataMemorySetupResult* result);
s32 PS5_SYSV_ABI sceSaveDataGetSaveDataMemory2(ProsperoSaveDataMemoryGet2* get);
s32 PS5_SYSV_ABI sceSaveDataSetSaveDataMemory2(const ProsperoSaveDataMemorySet2* set);
s32 PS5_SYSV_ABI sceSaveDataSyncSaveDataMemory(const ProsperoSaveDataMemorySync* sync);

// Takes the oldest event. param must be null.
s32 PS5_SYSV_ABI sceSaveDataGetEventResult(const void* param, ProsperoSaveDataEvent* event);

// Where the user's saves of a title are on the host.
std::filesystem::path SaveUserDir(std::string_view title_id, s32 user_id);

// What a dialog shows of a save.
struct SaveDescription {
    ProsperoSaveDataParam param; // with the time of its last write
    u64 size;                    // in bytes, of the blocks its files take
    std::vector<u8> icon;        // a PNG, or nothing
    bool is_broken;
};

// Of a title, or of the game if title_id is empty. Nothing if it isn't there.
std::optional<SaveDescription> DescribeSave(s32 user_id, std::string_view title_id,
                                            std::string_view dir_name);

// Unmounts every save, for a game that ends. One whose update wasn't committed goes back to how it
// was before it when it's next looked for.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::SaveData
