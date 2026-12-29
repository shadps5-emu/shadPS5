// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's process.cpp: the process and module functions of libkernel and the
//               process entry, which links the game's modules, runs their initializers and jumps
//               to the game's entry. Only PS5 behaviour: the newest SDK's rules, the PS4 SDK
//               version of the proc param for sceKernelGetCompiledSdkVersion (the PS5's libkernel
//               exports it as sceKernelGetPs4CompiledSdkVersion), neo mode and authentic neo as the
//               PS5's libkernel reports them, a retail console and no module SDK check. No neo
//               mode switch, SoC id or CPU mode. libSceSysmodule isn't preloaded yet.
//   2026-12-13  The primary thread gets its Pthread, as in shadPS4.
//   2026-12-15  The process entry loads libSceSysmodule and runs its preload, as the PS5's
//               libkernel does for a PS5 process.
//   2026-12-15  sceKernelGetProsperoCompiledSdkVersion, and the two exports libSceSysmodule imports
//               whose names aren't known: whether an address is in a module, and a module SDK check
//               against the game's SDK, which stands in for the system software's. A failed start
//               is ESTART for a game built with PS5 SDK 9.00 or newer, as the PS5's libkernel has
//               it. The dynlib load and object-member wrappers are declared for libSceSysmodule.
//   2026-12-17  exit logs the stub calls before it ends the emulator.
//   2026-12-22  sceKernelGetCurrentCpu gives a CPU of the thread's affinity.
//   2026-12-29  A Unity game whose eboot doesn't export scriptingGetMem gets one from here.

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/aerolib/stubs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

static std::mutex g_rtld_module_lock;
using ThreadAtexitCountFn = PS5_SYSV_ABI s32 (*)(s32);
using ThreadAtexitReportFn = PS5_SYSV_ABI void (*)(s32);
static ThreadAtexitCountFn g_thread_atexit_count{};
static ThreadAtexitReportFn g_thread_atexit_report{};
static s32 g_guest_argc{};
static const char** g_guest_argv{};
static const char** g_guest_environ{};
static const char* g_guest_progname = "";

s32 PS5_SYSV_ABI sceKernelIsInSandbox() {
    return 1;
}

s32 PS5_SYSV_ABI sceKernelHasNeoMode() {
    return 1;
}

s32 PS5_SYSV_ABI sceKernelIsAuthenticNeo() {
    return 1;
}

s32 PS5_SYSV_ABI sceKernelIsDevkit() {
    return 0;
}

s32 PS5_SYSV_ABI sceKernelIsProspero() {
    return 1;
}

s32 PS5_SYSV_ABI sceKernelIsCEX() {
    return !sceKernelIsDevkit();
}

// The PS5's libkernel exports this NID as sceKernelGetPs4CompiledSdkVersion: the PS4 SDK version of
// the proc param.
s32 PS5_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    *ver = static_cast<s32>(Core::CurProc().p_dynlib.ps4_sdk_version);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGetProsperoCompiledSdkVersion(s32* ver) {
    if (!ver) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    *ver = static_cast<s32>(Core::CurProc().p_dynlib.sdk_version);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGetCurrentCpu() {
    LOG_DEBUG(Lib_Kernel, "called");
    // One the thread may run on: a game may use a thread it keeps on a CPU by that CPU's number.
    const u64 cpus =
        g_curthread != nullptr ? g_curthread->affinity & PROSPERO_KERNEL_CPUMASK_DEFAULT : 0;
    return cpus != 0 ? std::countr_zero(cpus) : 0;
}

static s32 SyscallResult(Core::KernelError error) {
    if (error != Core::KernelError::Ok) {
        *__Error() = Core::ToErrno(error);
        return -1;
    }
    return 0;
}

void* PS5_SYSV_ABI sceKernelGetProcParam() {
    VAddr address{};
    u64 size{};
    return Core::SysDynlibGetProcParam(Core::CurProc(), &address, &size) == Core::KernelError::Ok
               ? reinterpret_cast<void*>(address)
               : nullptr;
}

static s32 LoadStartModuleImpl(const char* module_filename, u64 args, const void* argp, u32 flags,
                               const void* opt, s32* out_res, bool validate_flags) {
    if (!module_filename) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if ((validate_flags && flags != 0) || opt != nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto& process = Core::CurProc();
    auto& dl = process.p_dynlib;
    constexpr size_t MaxPath = 0x400;
    const size_t path_length = strnlen(module_filename, MaxPath);
    if (path_length == MaxPath) {
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    const std::string guest_path(module_filename, path_length);
    if (guest_path.empty()) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    LOG_INFO(Lib_Kernel, "called filename = {}, args = {}", guest_path, args);

    s32 handle{};
    if (const auto error = Core::SysDynlibLoadPrx(process, guest_path.c_str(), flags, &handle);
        error != Core::KernelError::Ok) {
        return ToProsperoError(error);
    }
    auto* object = dl.FindObjByHandle(handle);
    if (!object) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }

    if (object->started) {
        return handle;
    }
    if (object->tls.image_size != 0) {
        IncrementTlsGeneration();
    }

    VAddr module_param_addr{};
    if (const auto error = Core::SysDynlibGetObjMember(process, handle, 8, &module_param_addr);
        error != Core::KernelError::Ok) {
        return ToProsperoError(error);
    }
    // TODO: refusing modules built with a newer SDK than the firmware, once the PS5's firmware
    // version is known. shadPS4 checks against the PS4's.
    if (module_param_addr != 0) {
        const auto* module_param =
            reinterpret_cast<const Core::ProsperoModuleParam*>(module_param_addr);
        if (module_param->size < sizeof(Core::ProsperoModuleParam)) {
            return PROSPERO_KERNEL_ERROR_ENOEXEC;
        }
    }

    using InitProc = PS5_SYSV_ABI s32 (*)(u64, const void*, void*);
    s32 start_result{};
    bool ran_init = false;
    if (object->is_hle) {
        if (object->hle_dt_init && False(object->rtld_flags & Core::RtldFlags::OnFiniList)) {
            void* module_start_param = dl.Dlsym(handle, "BaOKcng8g88", true);
            start_result = object->hle_dt_init(args, argp, module_start_param);
            ran_init = true;
        }
    } else {
        VAddr init_addr{};
        if (const auto error = Core::SysDynlibGetObjMember(process, handle, 1, &init_addr);
            error != Core::KernelError::Ok) {
            return ToProsperoError(error);
        }
        if (init_addr != 0) {
            void* module_start_param = dl.Dlsym(handle, "BaOKcng8g88", true);
            start_result = reinterpret_cast<InitProc>(init_addr)(args, argp, module_start_param);
            ran_init = true;
        }
    }
    if (ran_init) {
        if (out_res) {
            *out_res = start_result;
        }

        if (start_result < 0) {
            VAddr fini_addr{};
            if (Core::SysDynlibGetObjMember(process, handle, 2, &fini_addr) ==
                    Core::KernelError::Ok &&
                fini_addr != 0) {
                reinterpret_cast<InitProc>(fini_addr)(0, nullptr, nullptr);
            }
            // ESTART when asked for, or for a game built with PS5 SDK 9.00 or newer; EINVAL for
            // older ones, as the PS5's libkernel has it.
            return (flags & 0x10000) != 0 || dl.sdk_version >= 0x09000000
                       ? PROSPERO_KERNEL_ERROR_ESTART
                       : PROSPERO_KERNEL_ERROR_EINVAL;
        }
    }
    object->started = true;
    return handle;
}

s32 PS5_SYSV_ABI sceKernelLoadStartModule(const char* moduleFileName, u64 args, const void* argp,
                                          u32 flags, const void* pOpt, s32* pRes) {
    return LoadStartModuleImpl(moduleFileName, args, argp, flags, pOpt, pRes, true);
}

s32 PS5_SYSV_ABI sceKernelLoadStartModuleForSysmodule(const char* moduleFileName, u64 args,
                                                      const void* argp, u32 flags, const void* pOpt,
                                                      s32* pRes) {
    return LoadStartModuleImpl(moduleFileName, args, argp, flags, pOpt, pRes, false);
}

s32 PS5_SYSV_ABI SysDynlibLoadPrx(const char* path, u32 flags, s32* handle, u32) {
    return SyscallResult(Core::SysDynlibLoadPrx(Core::CurProc(), path, flags, handle));
}

static s32 PS5_SYSV_ABI SysDynlibUnloadPrx(s32 handle) {
    return SyscallResult(Core::SysDynlibUnloadPrx(Core::CurProc(), handle));
}

s32 PS5_SYSV_ABI SysDynlibGetObjMember(s32 handle, u32 member, VAddr* value) {
    return SyscallResult(Core::SysDynlibGetObjMember(Core::CurProc(), handle, member, value));
}

bool PS5_SYSV_ABI KernelIsAddressInModule(s32 handle, VAddr addr) {
    const auto* object = Core::CurProc().p_dynlib.FindObjByHandle(handle);
    return object && addr >= object->mapbase && addr - object->mapbase < object->mapsize;
}

s32 PS5_SYSV_ABI KernelCheckModuleSdkVersion(u32 sdk_version) {
    // The system software stands in as the version the game was built for: the PS5 runs nothing
    // built for newer system software, and shadPS5 has no system software version of its own.
    const u32 system_version = Core::CurProc().p_dynlib.sdk_version;
    return (sdk_version & 0xffff0000) <= (system_version & 0xffff0000)
               ? PROSPERO_OK
               : PROSPERO_KERNEL_ERROR_EOPNOTSUPP;
}

static void PS5_SYSV_ABI _sceKernelSetThreadAtexitCount(ThreadAtexitCountFn fn) {
    g_thread_atexit_count = fn;
}

static void PS5_SYSV_ABI _sceKernelSetThreadAtexitReport(ThreadAtexitReportFn fn) {
    g_thread_atexit_report = fn;
}

static s32 PS5_SYSV_ABI _sceKernelRtldThreadAtexitIncrement(VAddr addr) {
    std::scoped_lock lk{g_rtld_module_lock};
    auto* mod = Core::CurProc().p_dynlib.GetLibByAddr(addr, 7);
    if (!mod) {
        return -1;
    }
    ++mod->thread_dtor_count;
    return 0;
}

static void PS5_SYSV_ABI _sceKernelRtldThreadAtexitDecrement(VAddr addr) {
    std::scoped_lock lk{g_rtld_module_lock};
    if (auto* mod = Core::CurProc().p_dynlib.GetLibByAddr(addr, 7)) {
        --mod->thread_dtor_count;
    }
}

s32 PS5_SYSV_ABI sceKernelStopUnloadModule(s32 handle, u64 args, const void* argp, u32 flags,
                                           const void* pOpt, s32* pRes) {
    if (flags != 0 || pOpt != nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (handle == 0) {
        LOG_ERROR(Lib_Kernel, "Unloading main module is prohibited.");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    auto& process = Core::CurProc();
    auto& dl = process.p_dynlib;
    std::unique_lock lk{g_rtld_module_lock};

    auto* object = dl.FindObjByHandle(handle);
    if (!object) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }

    LOG_INFO(Lib_Kernel, "called handle = {:#x}, name = {}, ref_count = {}", handle, object->name,
             object->ref_count);

    const s32 dtor_count = object->thread_dtor_count.load();
    if (dtor_count != 0 && object->ref_count == 1 &&
        !(g_thread_atexit_count && g_thread_atexit_count(handle) == dtor_count)) {
        LOG_ERROR(Lib_Kernel, "cannot unload {}", object->name);
        if (g_thread_atexit_report) {
            g_thread_atexit_report(handle);
        }
        return PROSPERO_KERNEL_ERROR_EBUSY;
    }

    if (object->ref_count == 1) {
        VAddr fini_addr{};
        if (!object->is_hle) {
            Core::SysDynlibGetObjMember(process, handle, 2, &fini_addr);
        }
        if (fini_addr != 0) {
            lk.unlock();
            void* module_stop_param = dl.Dlsym(handle, "KpDMrPHvt3Q", true);
            using FiniProc = PS5_SYSV_ABI s32 (*)(u64, const void*, void*);
            const s32 stop_result =
                reinterpret_cast<FiniProc>(fini_addr)(args, argp, module_stop_param);
            if (pRes) {
                *pRes = stop_result;
            }
            lk.lock();
        }
        if (object->thread_dtor_count.load() != 0) {
            UNREACHABLE_MSG("Thread-specific destructor created after module_stop");
        }
        if (object->tls.image_size != 0) {
            IncrementTlsGeneration();
        }
    }

    const auto result = Core::SysDynlibUnloadPrx(process, handle);
    if (result != Core::KernelError::Ok) {
        if (result == Core::KernelError::Srch || result == Core::KernelError::Fault) {
            return ToProsperoError(result);
        }
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return PROSPERO_OK;
}

// What Unity's player exports to its IL2CPP module, for the memory of the garbage collector: it's
// called without a check. Direct memory for the CPU and the GPU, in whole pages.
static void* PS5_SYSV_ABI scriptingGetMem(u32 alignment, u64 size) {
    constexpr s32 MEMORY_TYPE = 12;
    constexpr s32 PROT_CPU_GPU_RW = 0x33;
    const u64 length = Common::AlignUp(size, 16_KB);
    const u64 page_alignment = std::bit_ceil(std::max<u64>(alignment, 16_KB));
    s64 phys_addr{};
    if (sceKernelAllocateMainDirectMemory(length, page_alignment, MEMORY_TYPE, &phys_addr) !=
        PROSPERO_OK) {
        return nullptr;
    }
    void* address = nullptr;
    if (sceKernelMapNamedDirectMemory(&address, length, PROT_CPU_GPU_RW, 0, phys_addr,
                                      page_alignment, "scriptingGetMem") != PROSPERO_OK) {
        sceKernelReleaseDirectMemory(phys_addr, length);
        return nullptr;
    }
    return address;
}

s32 PS5_SYSV_ABI sceKernelDlsym(s32 handle, const char* symbol, void** addrp) {
    const auto result = Core::SysDynlibDlsym(Core::CurProc(), handle, symbol, addrp);
    if (result == Core::KernelError::Srch && addrp) {
        const auto* eboot = Core::CurProc().p_dynlib.libprogram;
        if (eboot && handle == eboot->id && std::string_view{symbol} == "scriptingGetMem") {
            LOG_WARNING(Lib_Kernel, "The game exports no scriptingGetMem: using shadPS5's");
            *addrp = reinterpret_cast<void*>(HleFunctionAddress<&scriptingGetMem>());
            return PROSPERO_OK;
        }
        *addrp = nullptr;
    }
    return ToProsperoError(result);
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                 ProsperoModuleInfoForUnwind* info) {
    if (static_cast<u32>(flags) - 1 >= 2) {
        if (info) {
            std::memset(info, 0, sizeof(ProsperoModuleInfoForUnwind));
        }
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (!info) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (info->st_size <= 0x12f) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    LOG_INFO(Lib_Kernel, "called addr = {:#x}, flags = {:#x}", addr, flags);
    auto& dl = Core::CurProc().p_dynlib;
    auto* module = dl.GetLibByAddr(addr, static_cast<u32>(flags));
    if (!module) {
        std::memset(info, 0, sizeof(ProsperoModuleInfoForUnwind));
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }

    Core::ProsperoKernelModuleInfoEx mod_info{};
    mod_info.st_size = sizeof(mod_info);
    if (Core::SysDynlibGetInfoEx(Core::CurProc(), module->id, 2, &mod_info) !=
        Core::KernelError::Ok) {
        std::memset(info, 0, sizeof(ProsperoModuleInfoForUnwind));
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }

    std::memcpy(info->name.data(), mod_info.name.data(), info->name.size());
    info->eh_frame_hdr_addr = mod_info.eh_frame_hdr_addr;
    info->eh_frame_addr = mod_info.eh_frame_addr;
    info->eh_frame_size = mod_info.eh_frame_size;
    info->seg0_addr = mod_info.segments[0].address;
    info->seg0_size = mod_info.segments[0].size;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfoFromAddr(VAddr addr, s32 flags,
                                                Core::ProsperoKernelModuleInfoEx* info) {
    if (static_cast<u32>(flags) - 1 >= 2) {
        if (info) {
            std::memset(static_cast<void*>(info), 0, sizeof(Core::ProsperoKernelModuleInfoEx));
        }
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (info == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }

    LOG_DEBUG(Lib_Kernel, "called addr = {:#x}, flags = {:#x}, caller = {:p}, info = {:p}", addr,
              flags, reinterpret_cast<void*>(Core::g_guest_caller_address),
              static_cast<void*>(info));
    auto& dl = Core::CurProc().p_dynlib;
    auto* module = dl.GetLibByAddr(addr, static_cast<u32>(flags));
    if (!module) {
        std::memset(static_cast<void*>(info), 0, sizeof(Core::ProsperoKernelModuleInfoEx));
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }

    Core::ProsperoKernelModuleInfoEx mod_info{};
    mod_info.st_size = sizeof(mod_info);
    if (Core::SysDynlibGetInfoEx(Core::CurProc(), module->id, 0, &mod_info) !=
        Core::KernelError::Ok) {
        std::memset(static_cast<void*>(info), 0, sizeof(Core::ProsperoKernelModuleInfoEx));
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    *info = mod_info;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfo(s32 handle, Core::ProsperoKernelModuleInfo* info) {
    return ToProsperoError(Core::SysDynlibGetInfo(Core::CurProc(), handle, info));
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfo2(s32 handle, Core::ProsperoKernelModuleInfo* info) {
    return ToProsperoError(Core::SysDynlibGetInfo2(Core::CurProc(), handle, info));
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfoInternal(s32 handle,
                                                Core::ProsperoKernelModuleInfoEx* info) {
    std::scoped_lock lock{g_rtld_module_lock};
    const auto error = Core::SysDynlibGetInfoEx(Core::CurProc(), handle, 0, info);
    if (error == Core::KernelError::Ok || error == Core::KernelError::Fault ||
        error == Core::KernelError::Srch || error == Core::KernelError::Perm) {
        return ToProsperoError(error);
    }
    return PROSPERO_KERNEL_ERROR_EINVAL;
}

s32 PS5_SYSV_ABI __elf_phdr_match_addr(const Core::ProsperoKernelModuleInfoEx* info, VAddr addr) {
    const u32 count = std::min<u32>(info->segment_count, info->segments.size());
    for (u32 i = 0; i < count; ++i) {
        const auto& seg = info->segments[i];
        if ((seg.prot & 4) != 0 && seg.address <= addr &&
            addr < seg.address + static_cast<u32>(seg.size)) {
            return 1;
        }
    }
    return 0;
}

s32 PS5_SYSV_ABI sceKernelGetModuleList(s32* handles, u64 num_array, u64* out_count) {
    return ToProsperoError(Core::SysDynlibGetList(Core::CurProc(), handles, num_array, out_count));
}

s32 PS5_SYSV_ABI sceKernelGetModuleList2(s32* handles, u64 num_array, u64* out_count) {
    return ToProsperoError(Core::SysDynlibGetList2(Core::CurProc(), handles, num_array, out_count));
}

s32 PS5_SYSV_ABI sceKernelGetExecutableModuleHandle() {
    auto& dl = Core::CurProc().p_dynlib;
    std::shared_lock lock{dl.sx_bind};
    return dl.libprogram ? dl.libprogram->id : -1;
}

s32 PS5_SYSV_ABI __sys_get_proc_type_info(void* info) {
    return SyscallResult(Core::SysGetProcTypeInfo(Core::CurProc(), info));
}

u32 PS5_SYSV_ABI posix_getuid() {
    return 1;
}

s32 PS5_SYSV_ABI exit(s32 status) {
    // The stubs the game called, before the emulator ends.
    Core::AeroLib::LogStubCalls();
    UNREACHABLE_MSG("Exiting with status code {}", status);
    return 0;
}

s32 PS5_SYSV_ABI sceKernelSetProcessProperty(u32 prop_type, [[maybe_unused]] const void* prop_data,
                                             size_t prop_size, [[maybe_unused]] u64 unk1,
                                             [[maybe_unused]] u64 unk2) {
    LOG_ERROR(Lib_Kernel, "(STUBBED) type = {:#x}, size = {}", prop_type, prop_size);
    return PROSPERO_OK;
}

static s32 PS5_SYSV_ABI getargc() {
    return g_guest_argc;
}

static const char** PS5_SYSV_ABI getargv() {
    return g_guest_argv;
}

static VAddr ParseInitialStack(VAddr stack_base) {
    const auto argc = static_cast<s32>(*reinterpret_cast<const u64*>(stack_base));
    auto** argv = reinterpret_cast<const char**>(stack_base + sizeof(u64));
    g_guest_environ = argv + argc + 1;
    auto** env = g_guest_environ;
    while (*env != nullptr) {
        ++env;
    }

    std::array<const Core::ElfAuxEntry*, 0x18> aux_info{};
    for (auto* aux = reinterpret_cast<const Core::ElfAuxEntry*>(env + 1);
         aux->type != Core::ElfAuxType::Null; ++aux) {
        const auto type = static_cast<u64>(aux->type);
        if (type < aux_info.size()) {
            aux_info[type] = aux;
        }
    }

    g_guest_argc = argc;
    g_guest_argv = argv;
    g_guest_progname = "";
    if (argc > 0 && argv[0]) {
        const char* slash = std::strrchr(argv[0], '/');
        g_guest_progname = slash ? slash + 1 : argv[0];
    }

    const auto* entry = aux_info[static_cast<u64>(Core::ElfAuxType::Entry)];
    ASSERT_MSG(entry && entry->value != 0, "libkernel startup has no AT_ENTRY address");
    return entry->value;
}

static VAddr ProsperoRtldEntry(Core::Proc& process, VAddr stack_base) {
    const VAddr main_entry = ParseInitialStack(stack_base);
    auto& dl = process.p_dynlib;

    using MutexEnable = PS5_SYSV_ABI void (*)();
    MutexEnable mutex_enable{};
    if (auto* libc_internal = dl.libc_internal; libc_internal && !libc_internal->is_hle) {
        using MallocInit = PS5_SYSV_ABI s32 (*)();
        auto malloc_init =
            reinterpret_cast<MallocInit>(dl.Dlsym(libc_internal->id, "_malloc_init"));
        mutex_enable = reinterpret_cast<MutexEnable>(
            dl.Dlsym(libc_internal->id, "sceLibcInternalMemoryMutexEnable"));
        ASSERT_MSG(malloc_init && mutex_enable,
                   "Unable to resolve libSceLibcInternal heap initialization functions");
        ASSERT_MSG(malloc_init() == 0, "libSceLibcInternal _malloc_init failed");
    }

    Libraries::Kernel::InitializePrimaryThread(process.main_thread, process.initial_stack_start,
                                               process.initial_stack_size);
    Libraries::Kernel::InitializePrimaryThreadTls();
    if (mutex_enable) {
        mutex_enable();
    }

    using InitProc = PS5_SYSV_ABI s32 (*)(u64, const void*, void*);
    for (const auto& entry : dl.list_main) {
        auto* object = entry.obj;
        if (!object || object->id == 0 || object->started) {
            continue;
        }
        if (object->is_hle && object->hle_dt_init) {
            void* module_start = dl.Dlsym(object->id, "module_start");
            object->hle_dt_init(0, nullptr, module_start);
        } else if (const VAddr init_addr = object->init_proc_addr; init_addr != 0) {
            void* module_start = dl.Dlsym(object->id, "module_start");
            reinterpret_cast<InitProc>(init_addr)(0, nullptr, module_start);
        }
        object->started = true;
    }

    ASSERT_MSG(Core::SysDynlibDoCopyRelocations(process) == Core::KernelError::Ok,
               "libkernel copy-relocation check failed");

    // libSceSysmodule loads the modules libkernel preloads for every game, as on the PS5.
    const s32 sysmodule_handle = sceKernelLoadStartModuleForSysmodule(
        "/system/common/lib/libSceSysmodule.sprx", 0, nullptr, 0, nullptr, nullptr);
    ASSERT_MSG(sysmodule_handle >= 0, "Unable to load libSceSysmodule.sprx: {:#x}",
               sysmodule_handle);

    void* preload_module{};
    const s32 dlsym_result =
        sceKernelDlsym(sysmodule_handle, "sceSysmodulePreloadModuleForLibkernel", &preload_module);
    ASSERT_MSG(dlsym_result == PROSPERO_OK && preload_module,
               "Unable to resolve sceSysmodulePreloadModuleForLibkernel: {:#x}", dlsym_result);
    using PreloadProc = PS5_SYSV_ABI s32 (*)();
    const s32 preload_result = reinterpret_cast<PreloadProc>(preload_module)();
    ASSERT_MSG(preload_result == PROSPERO_OK, "sceSysmodulePreloadModuleForLibkernel failed: {:#x}",
               preload_result);

    return main_entry;
}

static void PS5_SYSV_ABI ProsperoRtldExit() {
    LOG_DEBUG(Lib_Kernel, "ProsperoRtldExit called");
}

[[noreturn]] void HleProcessEntry(VAddr stack_base) {
    auto& process = Core::CurProc();
    ASSERT_MSG(Core::SysDynlibProcessNeededAndRelocate(process) == Core::KernelError::Ok,
               "libkernel process-needed-and-relocate syscall failed");
    const VAddr main_entry = ProsperoRtldEntry(process, stack_base);
    Core::RunMainEntry(main_entry, stack_base, reinterpret_cast<VAddr>(&ProsperoRtldExit));
}

void RegisterProcess(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&g_guest_environ>("+2thxYZ4syk");
    lib.Export<&g_guest_progname>("djxxOmW6-aw");
    lib.Export<&sceKernelSetProcessProperty>("-W4xI5aVI8w");
    lib.Export<&sceKernelIsInSandbox>("xeu-pV8wkKs");
    lib.Export<&sceKernelGetCompiledSdkVersion>("WB66evu8bsU");
    lib.Export<&sceKernelGetProsperoCompiledSdkVersion>("GGeRJk1XdWc");
    lib.Export<&KernelIsAddressInModule>("2xg4JXvaJ6k");
    lib.Export<&KernelCheckModuleSdkVersion>("cvFtKaAYbHE");
    lib.Export<&sceKernelHasNeoMode>("rNRtm1uioyY");
    lib.Export<&sceKernelIsAuthenticNeo>("cbn9Di01j0k");
    lib.Export<&sceKernelIsDevkit>("QNjGUdj1HPM");
    lib.Export<&sceKernelIsProspero>("mpxAdqW7dKY");
    lib.Export<&sceKernelIsCEX>("8aCOCGoRkUI");
    lib.Export<&sceKernelGetCurrentCpu>("g0VTBxfJyu0");
    lib.Export<&sceKernelGetProcParam>("959qrazPIrg");
    lib.Export<&sceKernelLoadStartModule>("wzvqT4UqKX8");
    lib.Export<&sceKernelLoadStartModuleForSysmodule>("Gg3+yWL6DWU");
    lib.Export<&SysDynlibLoadPrx>("nZHk+lpqwVQ");
    lib.Export<&SysDynlibUnloadPrx>("GQli4UAXTfQ");
    lib.Export<&SysDynlibGetObjMember>("6eh9QGpaRWw");
    lib.Export<&_sceKernelSetThreadAtexitCount>("pB-yGZ2nQ9o");
    lib.Export<&_sceKernelSetThreadAtexitReport>("WhCc1w3EhSI");
    lib.Export<&_sceKernelRtldThreadAtexitIncrement>("Tz4RNUCBbGI");
    lib.Export<&_sceKernelRtldThreadAtexitDecrement>("8OnWXlgQlvo");
    lib.Export<&sceKernelStopUnloadModule>("QKd0qM58Qes");
    lib.Export<&sceKernelDlsym>("LwG8g3niqwA");
    lib.Export<&sceKernelGetModuleInfoForUnwind>("RpQJJVKTiFM");
    lib.Export<&sceKernelGetModuleInfoFromAddr>("f7KBOafysXo");
    lib.Export<&sceKernelGetModuleInfo>("kUpgrXIrz7Q");
    lib.Export<&sceKernelGetModuleInfo2>("QgsKEUfkqMA");
    lib.Export<&sceKernelGetModuleInfoInternal>("HZO7xOos4xc");
    lib.Export<&__elf_phdr_match_addr>("Fjc4-n1+y2g");
    lib.Export<&sceKernelGetModuleList>("IuxnUuXk6Bg");
    lib.Export<&sceKernelGetModuleList2>("ZzzC3ZGVAkc");
    lib.Export<&sceKernelGetExecutableModuleHandle>("wJABa1X4+ec");
    lib.Export<&__sys_get_proc_type_info>("nG-FYqFutUo");
    lib.Export<&getargc>("iKJMWrAumPE");
    lib.Export<&getargv>("FJmglmTMdr4");
    lib.Export<&posix_getuid>("kg4x8Prhfxw");
    lib.Export<&exit>("6Z83sYWFlA8");
    auto& lib_psmkit = module.AddLibrary("libkernel_psmkit", 1, "libkernel");
    lib_psmkit.Export<&sceKernelSetProcessProperty>("-W4xI5aVI8w");
    lib_psmkit.Export<&sceKernelGetModuleInfoFromAddr>("f7KBOafysXo");
    auto& lib_cpumode_platform = module.AddLibrary("libkernel_cpumode_platform", 1, "libkernel");
    lib_cpumode_platform.Export<&sceKernelIsProspero>("mpxAdqW7dKY");
    auto& lib_module_info = module.AddLibrary("libkernel_module_info", 1, "libkernel");
    lib_module_info.Export<&sceKernelGetModuleInfo2>("QgsKEUfkqMA");
    lib_module_info.Export<&sceKernelGetModuleList2>("ZzzC3ZGVAkc");
}

} // namespace Libraries::Kernel
