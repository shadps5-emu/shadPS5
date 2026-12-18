// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's dynlib.h: the dynamic linker. The PS5's proc param has the PS4 and
//               PS5 SDK versions where the PS4's has one, and no memory param (param.json gives
//               the memory sizes). A PS5 module's tables are in its loader segment. SymDef is
//               defined here, for MSVC.
//   2026-12-15  LoadNeededSharedObjects takes the HLE modules.
//   2026-12-15  The module param's fields named as the PS5 has them: entry count, then the PS4 and
//               PS5 SDK versions.
//   2026-12-18  DescribeSymbolName, for the devtools.

#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "common/enum.h"
#include "common/sx_lock.h"
#include "core/kernel/errno.h"
#include "core/kernel/queue.h"
#include "core/kernel/vm_map.h"
#include "core/libraries/libs.h"
#include "core/loader/elf.h"
#include "core/thread.h"

namespace Core {

enum class RtldFlags : u16 {
    MainProgram = 0x1,
    TlsDone = 0x8,
    InitList = 0x10,
    DagInited = 0x40,
    System = 0x100,
    AppModule = 0x400,
    JumpSlotsDone = 0x800,
    OnFiniList = 0x1000,
};
DECLARE_ENUM_FLAG_OPERATORS(RtldFlags)

enum class PreloadFlags : u32 {
    None = 0,
    DlOpen = 0x2,
    Wire = 0x20,
    SkipCallerDir = 0x40,
};
DECLARE_ENUM_FLAG_OPERATORS(PreloadFlags)

inline constexpr u32 DynlibsInfoHideSegments = 0x1;
inline constexpr u32 DynlibsInfoHideInfoEx = 0x2;

struct Tcb;
class MemoryManager;
struct Proc;

struct ProsperoProcParam {
    static constexpr u32 Magic = 0x4942524f;

    u64 size;
    u32 magic;
    u32 entry_count;
    u32 ps4_sdk_version;
    u32 sdk_version;
    char* process_name;
    char* main_thread_name;
    u32* main_thread_prio;
    u32* main_thread_stack_size;
    void* libc_param;
    void* mem_param;
    void* fs_param;
    u32* process_preload_enable;
    u64 unknown1;
};
static_assert(sizeof(ProsperoProcParam) == 0x60);

struct ProsperoModuleParam {
    static constexpr u32 Magic = 0x3c13f4bf;

    u64 size;
    u32 magic;
    u32 entry_count;
    u32 ps4_sdk_version;
    u32 sdk_version;
};

using ExitFunc = PS5_SYSV_ABI void (*)();

struct HeapAPI {
    PS5_SYSV_ABI void* (*heap_malloc)(u64);
    PS5_SYSV_ABI void (*heap_free)(void*);
    PS5_SYSV_ABI void* (*heap_calloc)(u64, u64);
    PS5_SYSV_ABI void* (*heap_realloc)(void*, u64);
    PS5_SYSV_ABI void* (*heap_memalign)(u64, u64);
    PS5_SYSV_ABI s32 (*heap_posix_memalign)(void**, u64, u64);
    PS5_SYSV_ABI s32 (*heap_reallocalign)(void*, u64, u64);
    PS5_SYSV_ABI s32 (*heap_malloc_stats)(void*);
    PS5_SYSV_ABI s32 (*heap_malloc_stats_fast)(void*);
    PS5_SYSV_ABI u64 (*heap_malloc_usable_size)(void*);
};

using AppHeapAPI = HeapAPI*;

static constexpr size_t SCE_DBG_MAX_NAME_LENGTH = 256;
static constexpr size_t SCE_DBG_MAX_SEGMENTS = 4;
static constexpr size_t SCE_DBG_NUM_FINGERPRINT = 20;

struct ProsperoKernelModuleSegmentInfo {
    VAddr address;
    s32 size;
    s32 prot;
};

struct ProsperoKernelModuleInfo {
    u64 st_size = sizeof(ProsperoKernelModuleInfo);
    std::array<char, SCE_DBG_MAX_NAME_LENGTH> name;
    std::array<ProsperoKernelModuleSegmentInfo, SCE_DBG_MAX_SEGMENTS> segments;
    u32 num_segments;
    std::array<u8, SCE_DBG_NUM_FINGERPRINT> fingerprint;
};
static_assert(sizeof(ProsperoKernelModuleInfo) == 0x160);

struct ProsperoKernelModuleInfoEx {
    u64 st_size = sizeof(ProsperoKernelModuleInfoEx);
    std::array<char, SCE_DBG_MAX_NAME_LENGTH> name;
    s32 id;
    u32 tls_index;
    VAddr tls_init_addr;
    u32 tls_init_size;
    u32 tls_size;
    u32 tls_offset;
    u32 tls_align;
    VAddr init_proc_addr;
    VAddr fini_proc_addr;
    u64 reserved1;
    u64 reserved2;
    VAddr eh_frame_hdr_addr;
    VAddr eh_frame_addr;
    u32 eh_frame_hdr_size;
    u32 eh_frame_size;
    std::array<ProsperoKernelModuleSegmentInfo, SCE_DBG_MAX_SEGMENTS> segments;
    u32 segment_count;
    u32 ref_count;
};
static_assert(sizeof(ProsperoKernelModuleInfoEx) == 0x1a8);

struct LibraryInfo;

struct LibraryEntry : StailqEntry<LibraryEntry> {
    u32 name_offset{};
    u16 version{};
    u16 id{};
    u16 attr{};
    bool exported{};
};

struct ObjListEntry : StailqEntry<ObjListEntry> {
    LibraryInfo* obj{};
};

struct NeededEntry : StailqEntry<NeededEntry> {
    LibraryInfo* obj{};
    std::string_view name;
};

struct NameEntry : StailqEntry<NameEntry> {
    std::string name;
};

struct ThreadLocalImage {
    u32 align;
    u32 image_size;
    u32 offset;
    u32 modid;
    VAddr image_virtual_addr;
    u32 init_image_size;
};

struct RelData : ListEntry<RelData> {
    u32 refs = 0;
    std::string file_path;
    std::vector<u8> dynamic;
    std::vector<u8> sce_dynlib_data;
    // A PS5 module's tables are in its loader segment, which sce_dynlib_data then holds: their
    // tags hold addresses, from this segment's address.
    std::optional<u64> loader_vaddr;
    std::string comment;

    const void* hash_table = nullptr;
    u64 hash_table_size = 0;
    u32 nbuckets{};
    u32 nchains{};

    const char* str_table = nullptr;
    u64 str_table_size = 0;

    const elf_symbol* symbol_table = nullptr;
    u64 symbol_table_total_size = 0;
    u64 symbol_table_entries_size = 0;

    const elf_relocation* jmp_relocation_table = nullptr;
    u64 jmp_relocation_table_size = 0;
    s64 jmp_relocation_type = 0;

    const elf_relocation* relocation_table = nullptr;
    u64 relocation_table_size = 0;
    u64 relocation_table_entries_size = 0;
};

class MemoryManager;

struct LibraryInfo {
    ~LibraryInfo();

    VAddr GetRelocBase() const noexcept {
        return relocbase;
    }

    VAddr GetEntryAddr() const noexcept {
        return relocbase + elf.GetElfEntry();
    }

    bool IsValid() const noexcept {
        return image_base != 0;
    }

    bool IsSystemLib() const {
        return True(rtld_flags & RtldFlags::System);
    }

    bool IsDynamic() const noexcept {
        return rel_data != nullptr && !rel_data->dynamic.empty();
    }

    void SetReloBit(u32 index) {
        relo_bits_process[index / 64] |= u64{1} << (index % 64);
    }

    void ClearReloBit(u32 index) {
        relo_bits_process[index / 64] &= ~(u64{1} << (index % 64));
    }

    bool TestReloBit(u32 index) const {
        return (relo_bits_process[index / 64] >> (index % 64)) & 1;
    }

    std::string_view ObjGetStr(u64 offset) const;

    // The symbol name at offset in the string table, as "nid (library)" or its name, for the
    // devtools.
    std::string DescribeSymbolName(u64 offset) const;

    const LibraryEntry* GetSubModule(u16 id) const;
    const LibraryEntry* GetSubLib(u16 id) const;

    LibraryInfo* next{};
    Core::MemoryManager* memory{};
    std::string lib_path;
    std::string name;
    Loader::Elf elf;
    s32 id{};
    VAddr image_base{};
    u64 mapsize{};
    VAddr relocbase{};
    VAddr mapbase{};
    u64 text_size{};
    VAddr data_addr{};
    u64 data_size{};
    u32 ref_count{};
    RtldFlags rtld_flags{};
    std::atomic<s32> thread_dtor_count{};
    bool started{};
    bool is_hle{};
    VAddr hle_metadata_addr{};
    u64 hle_metadata_size{};
    Libraries::HleModuleInit hle_dt_init{};
    Libraries::HleProcessEntry hle_process_entry{};
    const Libraries::HleModuleDefinition* hle_definition{};
    VAddr proc_param_virtual_addr{};
    u64 proc_param_size{};
    VAddr module_param_virtual_addr{};
    u64 module_param_size{};
    std::string interpreter_path{};
    VAddr eh_frame_hdr_addr{};
    VAddr eh_frame_addr{};
    u32 eh_frame_hdr_size{};
    u32 eh_frame_size{};
    VAddr init_proc_addr{};
    VAddr fini_proc_addr{};
    VAddr pltgot{};
    bool textrel{};
    std::string original_filename;
    std::string soname;
    RelData* rel_data{};
    ThreadLocalImage tls{};
    VAddr relro_addr{};
    u64 relro_size{};
    ProsperoKernelModuleInfo info{};
    std::vector<u64> relo_bits_process;
    Stailq<NeededEntry> needed;
    Stailq<NameEntry> names;
    Stailq<LibraryEntry> lib_table;
    Stailq<LibraryEntry> lib_modules;
    Stailq<ObjListEntry> dagmembers;
    Stailq<ObjListEntry> dldags;
};

struct ExecImageParams {
    Core::MemoryManager* memory{};
    std::string lib_path;
    std::string name;
    Loader::Elf elf;
    VAddr image_base{};
    u64 mapsize{};
    VAddr relocbase{};
    VAddr mapbase{};
    u64 text_size{};
    VAddr data_addr{};
    u64 data_size{};
    VAddr proc_param_virtual_addr{};
    u64 proc_param_size{};
    VAddr module_param_virtual_addr{};
    u64 module_param_size{};
    std::string interpreter_path;
    VAddr eh_frame_hdr_addr{};
    u32 eh_frame_hdr_size{};
    ThreadLocalImage tls{};
    VAddr relro_addr{};
    u64 relro_size{};
    ProsperoKernelModuleInfo info{};
};

KernelError AcquirePerFileInfoObj(LibraryInfo& obj);
void ReleasePerFileInfoObj(LibraryInfo& obj);
KernelError DigestDynamic(LibraryInfo& obj);

// A symbol and the object that defines it. Complete here: MSVC's std::span needs it for the
// default arguments below.
struct SymDef {
    LibraryInfo* object{};
    const elf_symbol* symbol{};
};
struct SymLook;
struct DoneList;

struct DynlibsInfo {
private:
    static void FreeObject(LibraryInfo* obj);
    void ObjFree(LibraryInfo* obj);

    struct ObjDeleter {
        void operator()(LibraryInfo* obj) const {
            FreeObject(obj);
        }
    };

    using PendingObject = std::unique_ptr<LibraryInfo, ObjDeleter>;

public:
    DynlibsInfo();
    ~DynlibsInfo();
    DynlibsInfo(const DynlibsInfo&) = delete;
    DynlibsInfo& operator=(const DynlibsInfo&) = delete;

    KernelError LoadNeededSharedObjects(Libraries::HleModuleRegistry& hle_modules);
    KernelError LoadRelocate();
    KernelError LoadHleModule(const Libraries::HleModuleDefinition& definition,
                              LibraryInfo*& object, u32 flags);
    KernelError BindHleModuleImports(const Libraries::HleModuleDefinition& definition);
    KernelError LoadPrx(std::string_view path, LibraryInfo*& obj, u32 flags);
    s32 AllocHandle();
    KernelError UnloadPrx(s32 handle);
    LibraryInfo* GetLibByAddr(VAddr address, u32 segment_flags);
    LibraryInfo* FindObjByHandle(s32 handle);
    void* Dlsym(s32 handle, std::string_view name, bool encoded = false);
    void SetHeapApi(void* funcs[]);
    void DebugDump();
    void DiscardExecObject();
    void AbortExec();
    KernelError ProcInitializeStep1(ExecImageParams& image, LibraryInfo*& object);
    KernelError ProcInitializeStep2();
    void CopyExecutableSdkVersion();
    KernelError ProcInitializeStep3(const Libraries::HleModuleRegistry& hle_modules,
                                    VAddr& entry_addr);

    MemoryManager* p_vmspace;
    Common::SxLock sx_bind;
    LibraryInfo* libprogram{};
    LibraryInfo* libkernel{};
    LibraryInfo* libc_internal{};
    PendingObject pending_exec;
    elf_symbol sym_zero{};
    u32 obj_count{};
    s32 next_handle{1};
    // The PS5 SDK version the game was built with, and the PS4 one its proc param has too.
    u32 sdk_version{};
    u32 ps4_sdk_version{};
    Stailq<LibraryInfo> objects;
    Stailq<ObjListEntry> list_main;
    Stailq<ObjListEntry> list_global;
    u32 tls_max{};
    size_t tls_static_space{};
    u64 tls_last_offset{};
    u64 tls_last_size{};
    size_t tls_static_size{};
    u32 bits{};
    AppHeapAPI heap_api{};

private:
    static void InitDag(LibraryInfo& root, u32 object_count);
    static void RefDag(LibraryInfo& root);
    static void UnrefDag(LibraryInfo& root);
    static void SetLoadPrxFlags(LibraryInfo& object, u32 flags);
    bool LookupHleImportSymbol(std::string_view nid, std::string_view library,
                               std::string_view module, u16 version, u8 symbol_type,
                               VAddr& out_addr);
    static bool ParseMangledSymbol(const LibraryInfo& obj, std::string_view name,
                                   std::string_view& nid, std::string_view& library,
                                   std::string_view& module);
    KernelError RelocateObject(LibraryInfo* root);
    KernelError ChangeRelroProtectionAll(MemoryProt protection);
    KernelError RelocateOneObject(LibraryInfo& obj, bool relocate_jmp_slots);
    KernelError RelocEntry(LibraryInfo& object, const elf_relocation& rela, u32 index,
                           std::span<SymDef> cache = {});
    KernelError RelocJmpSlot(LibraryInfo& object, u32 index, bool from_fault,
                             std::span<SymDef> cache = {});
    void* DoDlsym(LibraryInfo& object, std::string_view name, bool encoded,
                  std::string_view libname = {});
    bool ResolveStub(LibraryInfo& object, u32 symbol_index, u64& address);
    LibraryInfo* FindObjByHandleLocked(s32 handle) const;
    LibraryInfo* FindObjByPath(std::string_view path) const;
    PendingObject ObjNew(std::string_view path);
    LibraryInfo* LinkObject(PendingObject obj);
    void UnlinkObject(LibraryInfo& obj);
    void UnloadObject(LibraryInfo& obj);
    LibraryInfo* DoLoadObject(std::string_view requested_path, std::string_view resolved_path,
                              KernelError& error, bool wire = false);
    LibraryInfo* PreloadPrxModules(std::string_view requested_path, LibraryInfo* caller,
                                   PreloadFlags flags, bool relative, KernelError& error);
    KernelError AssignStaticTls(LibraryInfo& object);
    LibraryInfo* CreateHleModule(const Libraries::HleModuleDefinition& definition,
                                 KernelError& error);
    KernelError BindHleImports(const Libraries::HleModuleDefinition* definition);
    KernelError RelocNonPlt(LibraryInfo& obj);
    KernelError RelocJmpSlots(LibraryInfo& obj);
    KernelError UnlinkNonPltRelocEach(LibraryInfo& obj, LibraryInfo& root);
    KernelError UnlinkPltRelocEach(LibraryInfo& obj, LibraryInfo& root);
    void UnlinkImportedSymbols(LibraryInfo& root);
    bool SymLookGlobal(SymLook& req, DoneList& done);
    SymDef SymLookDefault(SymLook& req);
    SymDef FindSymDef(LibraryInfo& obj, u32 symnum, bool in_plt, std::span<SymDef> cache = {});
    KernelError RelocateTextOrDataSegment(const LibraryInfo& obj, const void* src, VAddr dst,
                                          size_t size) const;
    bool ResolveLazyPlt(void* context);
    void LoadCustomModules();
};

struct Proc {
    DynlibsInfo p_dynlib;
    Libraries::HleModuleRegistry hle_modules;
    Core::NativeThread main_thread;
    VAddr initial_stack_start{};
    u64 initial_stack_size{};
};

Proc& CurProc();

KernelError SysDynlibGetList(Proc& process, s32* handles, u64 capacity, u64* count);
KernelError SysDynlibGetList2(Proc& process, s32* handles, u64 capacity, u64* count);
KernelError SysDynlibGetProcParam(Proc& process, VAddr* address, u64* size);
KernelError SysDynlibDlsym(Proc& process, s32 handle, const char* symbol, void** address);
KernelError SysDynlibLoadPrx(Proc& process, const char* path, u32 flags, s32* handle);
KernelError SysDynlibUnloadPrx(Proc& process, s32 handle);
KernelError SysDynlibLoadHle(Proc& process, const Libraries::HleModuleDefinition& definition,
                             s32* handle, u32 flags = 0);
KernelError SysDynlibGetObjMember(Proc& process, s32 handle, u32 member, VAddr* value);
KernelError SysDynlibGetInfo(Proc& process, s32 handle, ProsperoKernelModuleInfo* info);
KernelError SysDynlibGetInfo2(Proc& process, s32 handle, ProsperoKernelModuleInfo* info);
KernelError SysDynlibGetInfoEx(Proc& process, s32 handle, u32 flags,
                               ProsperoKernelModuleInfoEx* info);
KernelError SysDynlibProcessNeededAndRelocate(Proc& process);
KernelError SysDynlibDoCopyRelocations(Proc& process);
KernelError SysGetProcTypeInfo(Proc& process, void* info);

} // namespace Core
