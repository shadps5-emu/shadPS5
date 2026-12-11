# Changelog

## 2026-12-11

* Tiled images are detiled and tiled on the GPU by shadPS4's tile manager, with a compute shader
  for each of the PS5's block families: 256 B, 4 KB and 64 KB standard blocks, partially resident
  blocks, render targets and depth, 2D and 3D, any element size from 1 to 16 bytes, mips with
  their tails, and layers. The texture cache uploads every tiled image the tile manager can do,
  reads it back tiled, and a texel buffer that reads a tiled image gets it tiled. This replaces
  the CPU's detiling of 32-bit render targets, and `display_buffer.cpp` is gone.
* The PS5's NSA image instructions read each address from the VGPR the instruction names for
  it, instead of from consecutive VGPRs after the first.
* `s_clause` and `s_waitcnt_depctr`, gfx10's scheduling hints, are no-ops, and the
  `s_cbranch_cdbg*` branches, which branch only with a debugger attached, are never taken.
  Before, a shader with them stopped the emulator.
* A PS5 shader not starting with the PS4's `s_mov_b32 vcc_hi` is logged at Debug instead of
  as a warning for every shader.
* The presenter's game frame fences are reset, submitted and polled under one lock, as the
  present thread and the GPU thread both use them.
* Closing the window no longer destroys the presenter and its rasterizer while the GPU and the
  game still run, which could fail page_manager's "Not enough watchers" assertion: the pads are
  let go and the emulator exits.
* The log names each thread: the game's threads by the names they're created or renamed with,
  the emulator's by theirs, whole even past the 15 characters Linux keeps for a thread. Before,
  every line said `(main)`. `common/thread.cpp` has shadPS4's thread naming, in place of the
  stubs.
* The kernel's file functions, from shadPS4: `stat`, `lstat` and `fstat`, `pread`, `pwrite`,
  `readv`, `writev`, `preadv` and `pwritev`, `truncate` and `ftruncate`, `fsync`, `mkdir`,
  `rmdir`, `unlink`, `rename`, `access`, `sceKernelCheckReachability`, `fcntl`, `dup` and `dup2`,
  `getdents` and `getdirentries`, and their `sceKernel*` forms. Directories list, through `read`,
  `lseek` and `getdents`. The devices `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom`
  and `/dev/srandom`. Closing an event queue's handle closes the queue, and `fstat` on it says
  it's a FIFO. `/dev/dmem1` waits for the memory manager's port.
* shadPS4's update, patch and mod overlays: a game's `-mods` folder, then its `-UPDATE` or
  `-patch` folder, come before the game in `/app0` and `/hostapp`, unless game patches are
  ignored. A folder's listing has the mounts under it.
* A minimal libSceAmpr and libkernel APR, the PS5's file reads through command buffers, for the
  games that load their data with them: paths resolve to IDs through the mount points, with their
  sizes and stats, file reads are recorded in a command buffer, and a submission reads them into the
  game's memory, writes its result and gives an ID that can be waited on. Submissions run at once,
  on the submitting thread. No gather or scatter reads, waits, writes or events on completion,
  markers or AMM yet.
* libSceAgc's synchronisation packets, laid out as the library writes them: `sceAgcCbNop`,
  `sceAgcCbReleaseMem`, `sceAgcDcbDmaData`, `sceAgcDcbWaitRegMem` (its wait between USERDATA_2
  tags that hold its address), `sceAgcDcbPushMarker` and `sceAgcDcbPopMarker`,
  `sceAgcDcbWaitUntilSafeForRendering`, and the patch functions
  `sceAgcDmaDataPatchSetDstAddressOrOffset`,
  `sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate`, `sceAgcWaitRegMemPatchAddress` and
  `sceAgcQueueEndOfPipeActionPatchAddress`. Before, they were stubs returning null, and a game
  that builds these packets in a scratch buffer, moves them and patches them crashed in
  `sceAgcGetDataPacketPayloadAddress`.
* The GPU's command processor runs shadPS4's `DMA_DATA`, `WAIT_REG_MEM` and `RELEASE_MEM`, and
  the PS5's `WAIT_REG_MEM_64`. A wait hands the GPU's thread back until its test passes, and an
  end-of-pipe write lands at once. Without a rasterizer, a DMA to or from memory is done on the
  CPU. End-of-pipe interrupts are only logged for now.
* System dialogs: shadPS4's libSceCommonDialog and libSceMsgDialog, whose message dialog is drawn
  in an ImGui window over the game with its text and buttons, and answered with the mouse, the
  keyboard or a pad. A game waiting for its dialog to finish no longer waits forever.
  libSceSaveDataDialog's status: an opened save data dialog isn't drawn yet, and finishes with OK.
* libSceSaveData's PS5 functions: the directory name search, `sceSaveDataMount3` and
  `sceSaveDataUmount2`, the parameters, icon, delete and transactions. A save is a folder of the
  user's `savedata_prospero/<title ID>` in the PS5's `/user/home`, mounted at `/savedata<n>`.
* `sceRtcGetCurrentTick` and `sceRtcGetTickResolution`, from shadPS4. Before, the tick was left
  unwritten.
* libSceSystemService's status, parameters, splash screen and events, from shadPS4: nothing is
  shown over the game, the language and enter button are the settings', and there are no events
  yet. Before, the status the game reads every frame was left unwritten.

## 2026-12-10

* Boost containers: the buffer cache's range sets are shadPS4's again, on Boost's interval sets
  and maps, and the rasterizer, graphics pipelines, scheduler, resource pools, memory copies and
  thread reaping use Boost's small and static vectors where shadPS4 does. On Linux, the page
  manager reads the address space's usable regions as the Boost intervals they now are.
* First pixels: the GPU's draws are drawn. The rasterizer, from shadPS4, runs each draw with its
  graphics pipeline, render targets and depth buffer, through new buffer and texture caches that
  follow the game's memory with a page manager, and the PS5's surface layouts (its swizzle modes,
  mip tails, render target and depth sizes). The presenter, now on Vulkan's scheduler with the
  Vulkan Memory Allocator, prepares each flipped buffer's frame on the GPU's thread from the
  texture cache, with a post-process pass, and shows it in the "Display" window. Tiled images
  aren't detiled on the GPU yet: a 32-bit render target, as display buffers are, is detiled on the
  CPU and uploaded, so frames the CPU writes are still shown; other tiled images are left cleared.
  A display buffer whose tiling mode is linear is read as linear. Dreaming Sarah shows its title
  menu. vma is a new submodule (`git submodule update --init --recursive`).
* Shader translation: a draw compiles its shaders. The GPU's draws go to the rasterizer, which
  the presenter makes with the GPU (not with `null_gpu`): its pipeline cache reads the pixel and
  geometry stages' programs from the registers, at the PS5's offsets, and translates them to
  SPIR-V, the vertex shader being the PS5's NGG one. A PS5 program has no header, so each shader
  `sceAgcCreateShader` makes goes to a shader map with its size, by the address a draw has. The
  translator reads the PS5's V# and T#, its single format field, its vertex fetch from the
  attribute and buffer tables, `V_DOT2C_F32_F16`, `GS_ALLOC_REQ`, `S_CODE_END` and the primitive
  export. Nothing is drawn yet: only what the CPU writes to the flipped buffers is seen. The device
  now needs the vertex attribute divisor and robustness2 extensions. Dreaming Sarah compiles its
  shaders.
* The shader recompiler, from shadPS4: the decoder, the translator to IR, the IR passes and the
  SPIR-V backend, built into the emulator but not run yet. The decoder reads the PS5's instruction
  set: its opcode tables, VOP3's own layout, SMEM, MIMG's dimension and NSA addresses, FLAT and
  the instructions the PS4 doesn't have. An instruction no table has is decoded as `UNKNOWN` and
  logged. The shader list shows a shader's instructions, decoded, instead of its program as hex
  dwords. New GPU settings `direct_memory_access_enabled` and `inline_fetch_shader` (read only),
  and the `Render.Recompiler` log class. sirit is a new submodule
  (`git submodule update --init --recursive`).
* Agc context state operations: `sceAgcDcbContextStateOp` writes a clear, push, pop or push and
  clear of the context registers, with the PS5's packet sizes (`sceAgcDcbContextStateOpGetSize`
  gives them). The GPU runs them: one context can be pushed, a second push or a pop with nothing
  pushed is ignored and logged, a clear zeros the context registers, and a queue reset with
  `PopContext` pops a pushed context first. Dreaming Sarah no longer calls it as a stub.
* `LinkerTest.ExceptionLog` passes on Windows: it finds the throw's caller after the type's name,
  which only hosts that can demangle it follow with the demangled name.
* The GPU's command processor: a submitted command buffer goes to it, made at the first submit,
  and it runs the buffer on its own thread (`shadPS5:GpuCommandProcessor`), in the order they
  were submitted. It keeps the context, shader and user config registers the buffer sets, directly
  or through the indirect register packets, resets them as a queue reset asks, counts the draws,
  and passes the flips to video out. An unknown packet, or one it can't run, stops the emulator.
  The frame graph shows the draw calls per frame. When the game is released the GPU stops first,
  then the vblanks.
* Agc draw packets: `sceAgcSuspendPoint`, and the command buffer writers a game draws with:
  `sceAgcDcbSetIndexSize`, `sceAgcDcbSetIndexBuffer`, `sceAgcDcbSetNumInstances`,
  `sceAgcDcbDrawIndexAuto`, `sceAgcDcbDrawIndexOffset`, `sceAgcDcbEventWrite` and
  `sceAgcDcbAcquireMem`, with their `GetSize` functions. The draws take their initiator from the
  modifier, events with an address write it 8-byte aligned and cache flushes use event index 4,
  and a memory acquire gives its range in 256-byte units. A missing or full command buffer, an
  odd index buffer address or a bad event type stops the emulator; instances and memory
  acquires return null instead. A submitted command buffer is walked by each packet's length, a
  NOP of the largest count being one dword, and each packet is logged at Trace with its opcode's
  name. Dreaming Sarah no longer calls these as stubs.
* Stub calls are counted by the module that called them. A stub's log line names its caller as
  `module+offset`, and when the game ends, exits, crashes or its window is closed, the log ends
  with a summary: for each calling module, the stubs it called, most called first, with their
  NIDs and counts. The counts start over with each game.
* A module's EH frame header is decoded, and `sceKernelGetModuleInfoForUnwind` gives a game's
  unwinder the module's name, its first segment and its EH frames, as libkernel does: flags of 3 or
  more are EINVAL and clear the info, a null info is EFAULT, a size smaller than the info is
  EINVAL, an address in no module is ESRCH, and the info keeps its size. Games whose C++
  exceptions unwind through their modules can find the frames.
* With `log_exceptions` (Debug) on, the game's C++ exceptions are logged as they're thrown: an
  import of `__cxa_throw`, `__cxa_rethrow` or `std::_Xout_of_range`, `_Xlength_error`,
  `_Xinvalid_argument` or `_Xruntime_error` from a module goes through a wrapper that logs the
  thrown type (demangled where the host can), the caller as `module+offset`, the thread, and any
  text the exception object points to, then jumps on. Off by default.
* The shaders a game creates can be dumped and listed. With `dump_shaders` (GPU) on, each shader
  `sceAgcCreateShader` makes is written to `user/shader/dumps/{title id}/{type}_{hash}.bin`, with
  its header as text next to it; the hash is XXH3-64 of the program, as the binary's footer gives
  its size.
  With `shader_collect` (Debug) on, it goes to the devtools' new shader list (GPU Tools > Show
  shader list), searched by name, where a shader's window shows its program as hex dwords or its
  header and opens its code in the memory viewer. xxHash is a new submodule.
* Kernel event flags: `sceKernelCreateEventFlag`, `sceKernelDeleteEventFlag`,
  `sceKernelWaitEventFlag`, `sceKernelPollEventFlag`, `sceKernelSetEventFlag`,
  `sceKernelClearEventFlag` and `sceKernelCancelEventFlag`, from shadPS4 and as libkernel uses
  them. A flag is a 32-bit handle; waiters wait for all (AND) or any (OR) of their bits, in FIFO
  or priority order, and may clear the bits they woke on. A single-waiter flag refuses a second
  waiter, a timed-out wait returns the bits it saw, and a successful one the time left. Cancel and
  delete wake every waiter. Games that sync their threads on flags no longer run past them.
* Thread-specific data: `scePthreadKeyCreate`, `scePthreadKeyDelete`, `scePthreadSetspecific`
  and `scePthreadGetspecific`, and their POSIX names, from shadPS4 and as libkernel keeps it. There
  are 256 keys from 0; a thread's value is read only while its key hasn't been deleted and
  recreated, and an exiting thread runs its keys' destructors first, up to 4 rounds. Games that
  keep their state in a key no longer read null for it and crash.
* The pad follows libScePad.sprx. One lock covers the pads, and the checks come in its order.
  `scePadOpen` takes the port types 0, 2, 3, 4 and 16 (16 for SYSTEM only) and at most 24 pads,
  and a pad belongs to a logged in user with a user's ID (0x10000000 to 0x3FFFFFFF).
  `scePadReadState` and `scePadSetLightBar` check their pointer first, and a pad no device drives
  reads its sticks centred and lies still. Any colour lights the bar: only a PS4 process is
  refused a dark one. `scePadResetLightBar` is new, and the light bar takes the colour of the
  handle's user, not player 1's.
* `VideoOutTest.Ports` waits for the flip of a reopened port before reading its flip status, as a
  slow machine may not have flipped yet; it failed on the macOS runner.
* The pad: `scePadInit`, `scePadOpen`, `scePadReadState` and `scePadSetLightBar`, from shadPS4,
  for player 1. The keyboard and SDL gamepads drive it with fixed default bindings: N is cross,
  Enter options, the arrows the d-pad, WASD the left stick and IJKL the right one; a gamepad's
  controls are its own. The light bar shows on gamepads that have one. The SharpEmu demo can be
  played.
* Games whose `libc.prx` traces its heap no longer crash as they start,
  writing to address 0: `sceLibcHeapGetTraceInfo` now gives libc the tables it writes to, instead
  of a stub that left them null. It matches libSceLibcInternal.sprx: the info's size isn't checked
  and heap tracing is reported off. A game's release clears them.
* `PresenterTest.NullGpuNotice` turns null GPU on itself, as it is off by default now, and puts it back after.
* `GuestCodeTest.ReadsMappedMemory` no longer crashes on macOS: its pages are mapped executable from the start, as a game's code is, since macOS can't make flexible memory's shared memory executable afterwards.
* A user's settings in `users.json` now give what the user service gives the game:
  `accessibility` (`vibration` and `trigger_effect`: 0 off, 1 strong, 2 medium, 3 weak;
  `chat_transcription`, `press_and_hold_delay`, `zoom_enabled` and `zoom_follow_focus`: 0 off,
  1 on), `age_level` (4294967295 for no age restriction) and `game_presets` (`difficulty`,
  `priority`, `invert_flags`, `display_subtitles`, `audio_language`, `joinable_user_type` and
  `invitable_user_type`, 0 when not set). The defaults are the values from before, and they are
  written to `users.json` when it is saved.
* The user directory's `ps5/` folder now has the PS5's folders: `dev`, `mnt`, `preinst`,
  `system`, `system_data`, `system_ex`, `system_tmp`, `update` and `user`. A user's home folder
  is `ps5/user/home/<id>` with the ID in 8 hex digits (`10000000`), and has
  `savedata_prospero`, `savedata_prospero_meta/user` and `trophy2/nobackup/data`; the user
  also gets `ps5/system_data/priv/home/<id>` and
  `ps5/system_data/savedata_prospero/<id>/db/user`. Only the PS5's folders are in `ps5/`: the
  emulator's files stay in the user directory, and a user's inputs are in `inputs/<id>`. A game
  gets `/download0` (`ps5/user/download/<title id>`) and `/temp0`
  (`ps5/user/temp/fsroot_temp/<title id>_000`), and its `ps5/user/appmeta/<title id>`.
* A user's ID is now from 0x10000000 to 0x3FFFFFFF, the range the system libraries check, and
  the default user is 0x10000000 instead of 1000. Some functions also take 0, 0xFE (everyone),
  0xFF (system) and -1 (invalid) for no particular user; `IsValidUserId` checks both. Loading
  `users.json` removes the users whose ID is out of the range, and makes the default user when
  no user is left; adding such a user fails. A user 1000's `home` folder is left as it is.
* libSceUserService now matches the PS5 module more closely. IsLoggedIn returns 1 or 0 for a
  user, and `NOT_INITIALIZED` before Initialize. Added GetUserNumber (the user's player
  number), GetGamePresets (no preset set, only the struct size the game gives is written),
  GetAgeLevel (no age restriction) and the ChatTranscription, TriggerEffect and ZoomFollowFocus
  accessibility getters. The PressAndHoldDelay, Vibration and ZoomEnabled getters now take a
  user and an out value. All of these return `NOT_INITIALIZED` before Initialize,
  `NOT_LOGGED_IN` for a user that isn't logged in and `INVALID_ARGUMENT` for a null pointer.
  Vibration and the trigger effect are strong, and the other settings are off. GetUserName
  returns `NOT_INITIALIZED` before Initialize and `INVALID_ARGUMENT` for an unknown user,
  instead of the name shadPS5.

## 2026-12-09

* Added libSceUserService with the PS5 module's functions. Initialize takes NULL params (priority 700 or a priority from 256 to 767, Initialize2 the same range; both return`ALREADY_INITIALIZED` when called twice. The other functions return `NOT_INITIALIZED` before Initialize, GetEvent and UnregisterEventCallback `INVALID_ARGUMENT` for a null pointer, and GetEvent gives only login and logout events. Initialize queues a login event for every user
  already logged in, and Terminate clears the events and callbacks. Added the users
  (`users.json` in the user folder, with a default user 1000 named shadPS5) and their settings,
  and a `home` folder with a folder for each user. The user at player index 1 is logged in when a game loads, and the service is reset
  when the game is released. The tests are in `shadps5_userservice_test`.

## 2026-12-08

* Added a memory map, a disassembler and a memory viewer to the devtools' "Debug" menu. The
  memory map lists the virtual areas (type, protection, name) and the direct memory, and a
  double-click opens an area in the memory viewer. The disassembler (Zydis) shows the code at
  an address or a module+offset, with the module, symbol and branch targets. The memory viewer
  reads only mapped, readable memory, and searches it for bytes, numbers or text. Their state is
  saved in ImGui's ini. The memory manager gets `ReadMapped` and `ForEachArea`, modules their
  trampoline size and the linker `WithModules`. On Windows, backing memory is mapped with full
  access and protected after, so it can later be made executable. magic_enum is a new submodule
  (`git submodule update --init`).
* Added Dear ImGui and the devtools. The presenter now draws the game's frame as an ImGui image
  in a "Display" window that fills the window, and the ImGui layers on top of it. F10 shows an
  FPS counter, and Ctrl+F10 the devtools menu bar: "GPU Tools" with the frame info (frame graph,
  frame and presenter times, flip frame and output resolution) and help, and "Debug" with the
  module list. Their state is saved in ImGui's ini. The presenter keeps drawing every 16 ms
  while a window needs it. Added the General `show_fps_counter` and `console_language` settings
  and an Input group (`cursor_state`, `cursor_hide_timeout`, `is_circle_enter`). The fonts are
  embedded (licenses in `LICENSES/`). The Vulkan backend locks its descriptor pool, because game
  frames add their textures on the flipping threads while the present thread draws.

## 2026-12-07

* Added the SDL window (SDL3) and a null Vulkan presenter, which shows black frames at the
  game's flips and vblanks and follows the window's size. Games run in a window by default;
  `--headless` runs them without one, and without a window or a Vulkan device they run without
  one too. Closing the window ends the emulator. Added the GPU and Vulkan settings. SDL3,
  Vulkan-Headers and Dear ImGui are new submodules (`git submodule update --init`). The tests are
  in `shadps5_presenter_test` and `shadps5_file_sys_test`.
* `sceVideoOutRegisterBuffers2` also checks the attribute's tiling mode (0 to 4,
  `INVALID_TILING_MODE`), aspect ratio (0, `INVALID_ASPECT_RATIO`) and option bits (bits 0 to 2
  all or none, and only 3, 4, 5 and 31 besides, `INVALID_OPTION`). An uncompressed set has no DCC
  control; a compressed one is tiled (mode 0 or 4) and has a DCC control of 0x24, 0x48, 0x208 or
  0x100024, 0x48 only up to 2560 pixels wide and 0x24 and 0x100024 too unless 64 bits a pixel
  (`INVALID_DCC_CONTROL`). Added the `INVALID_MODE`, `INVALID_DCC_CONTROL`, `RESOURCE_MISMATCH`
  and `TIMED_OUT` errors, and names for the ASAP and window flip modes, the tiling modes and the
  strict colorimetry and premultiplied alpha options.
* Video out now checks its arguments as libSceVideoOut does. A port's events are named by their
  kind and port, so `sceVideoOutGetEventId` reads the kind from the ident's top 16 bits, and
  deleting an event that isn't there is `INVALID_EVENT`. A port opens for the system user
  (255) only. `sceVideoOutRegisterBuffers2` checks in the module's order: null pointers before
  the handle, then the option, pitch, set index (`INVALID_INDEX`), range and category,
  metadata on uncompressed buffers, at least two buffers, a taken set (`SLOT_OCCUPIED`), and
  the attribute's reserved fields, option bits, resolution and pixel format.
  `sceVideoOutUnregisterBuffers` of an unknown set is `INVALID_VALUE`. A flip's index is
  checked before its mode, and modes 1 to 4, 8 and 9 are valid.
* The event queues now match libkernel more closely. A wait checks the count before the queue
  and zeroes the count it returns on every error. Timer events count in whole milliseconds, at
  least one. Short HR timers are waited on together with the other events and fire with a count
  of 1, and deleting an HR timer finds it whether it's short or not. Event data is signed, and
  the Ampr, external trigger and process descriptor filters and three more flags are named.
* Added the kernel event queues, with user, timer and HR timer events, and libSceVideoOut's
  ports, buffer registration, flip rate, flips, and flip, vblank and pre-vblank events, paced by
  a 60 Hz vblank thread. Nothing is shown yet. Added `sceAgcDcbSetFlip`, and
  `sceAgcDriverSubmitDcb` and `sceAgcDriverSubmitMultiDcbs`, which run only the command
  buffer's flips. The tests are in `shadps5_equeue_test` and `shadps5_videoout_test`.
* Added libSceAgc's command buffer and its register packet functions: the indirect Cx, Sh and Uc
  register packets and their patching, the direct Sh register range, `sceAgcDcbResetQueue`,
  `sceAgcGetDataPacketPayloadAddress`, `sceAgcCreatePrimState` and
  `sceAgcCreateInterpolantMapping`. The shader header now has its special registers and
  semantics. Bad arguments are errors, and nothing is written before they're checked.
* Added the names of eight libSceAgc functions that games import to the NID table, so the log
  names them instead of saying `Unknown`. Each name was checked against its NID.
* Moved the Agc tests out of the linker tests into their own `shadps5_agc_test`. It calls the
  functions directly, without loading modules or setting up guest memory.
* Added `sceAgcCreateShader`: it checks the shader header, turns its offsets into pointers and
  points the program address registers at the shader's code. Bad arguments, headers and code
  addresses are `0x8A6C0005`. Shaders aren't registered with the renderer or dumped yet.
* Added the file functions the game needs: `_open`, `_close`, `_read`, `_write` and `lseek`,
  with the file handle table and the standard handles, whose lines reach the log as Tty.
  Directories open and close, but reading, seeking or writing in one is EISDIR. Other devices and
  file functions are not ported yet.
* Added kernel semaphores: `sceKernelCreateSema`, `sceKernelWaitSema`,
  `sceKernelSignalSema`, `sceKernelPollSema`, `sceKernelCancelSema` and `sceKernelDeleteSema`.
  As in libkernel, creating one with an option parameter is EINVAL.
* Added `CLOCK_BOOTTIME`, counted as the monotonic clock, and
  `CLOCK_PROCESS_CPUTIME_ID` to `clock_gettime`, and `CLOCK_BOOTTIME` to `clock_getres`.
  `sceKernelSleep` returns unsigned.
* Fixed a race in the condition variable test: the signalling thread signals until the waiter
  wakes, as its first signal could come before the wait and be lost.

## 2026-12-06

* Added shadPS4's time functions: `nanosleep`, `usleep`, `sleep`, `clock_gettime`,
  `clock_getres`, `gettimeofday`, the timezone and the process time, with `SetPosixErrno`. As in
  libkernel, `sceKernelSleep` sleeps whole seconds without overflowing, `sceKernelGetProcessTime`
  reads `CLOCK_PROCTIME`, `sceKernelGettimeofday(NULL)` returns EFAULT, `sleep` sleeps at most
  `INT_MAX` seconds and returns the rest, and `_nanosleep` is exported only from libkernel. Timed
  condition variable waits now read their clock through `clock_gettime`.
* Added shadPS4's condition variables and sleep queues: `pthread_cond_*`, `pthread_condattr_*`
  and `scePthreadCond*`, with deferred wakeups through the mutex. There is no cancellation yet.
* Added libSceAgc's `sceAgcInit`, `sceAgcGetRegisterDefaults2` and
  `sceAgcGetRegisterDefaults2Internal`, with the register defaults for versions 0 to 13 and a
  Lib.Agc log class. The rest of libSceAgc is still stubbed.
* Stopped with UNIMPLEMENTED when flexible or direct mapping, or `sceKernelMprotect`, gets the
  PS5's AMPR or ACP prot bits, or when mapping gets flags other than Fixed, NoOverwrite and
  NoCoalesce, which the memory manager doesn't emulate yet.
* Checked the memory functions against PS5's libkernel: flexible mapping refuses the flags and
  prot bits libkernel refuses and drops execute; a direct mapping's alignment must be 0 or a power
  of two of 16 KB to 1 GB; `sceKernelMapDirectMemory` for SDK 2.50 and before, or with DmemCompat,
  has libkernel's own prot, flags and address checks, where execute is EINVAL, and newer SDKs and
  `sceKernelMapDirectMemory2` refuse flags past 24 bits; `sceKernelAvailableDirectMemorySize`
  writes only the outputs it's given, and only on success.
* Added the game's libkernel memory functions, from shadPS4 with PS5 checks: flexible memory
  mapping, unmapping, protection, mlock and virtual query, and direct memory allocation, release,
  available-size and type queries and mapping (`sceKernelMapDirectMemory2` included), with their
  tests.
* Matched guest mutexes to PS5's libkernel: a normal mutex's owner locking it again sleeps forever
  instead of stopping the emulator, a timed lock takes a free mutex before it checks the timeout,
  `pthread_mutex_reltimedlock_np` takes a 32-bit timeout, a mutex can be named only once, and
  `scePthreadMutexInitForInternalLibc` makes a private mutex.
* 
* Added guest pthread mutexes and mutex attributes, from shadPS4, with their tests.
* Reported a module segment's CPU protection, not its ELF flags, in the module info.
* Added the guest's pthread cleanup push and pop, which `pthread_once` and `pthread_exit` use, and
  returned success from POSIX `sched_yield`.
* Restored a thread stack's and its guard page's protection and name before unmapping them, so
  Windows unmaps them as one mapping.
* Fixed a race in the pthread tests.
* Synced with shadPS4: thread IDs start after 100001, the default thread attributes have a guard
  page, a new stack starts with a zeroed frame that ends a backtrace, and `Join` builds on macOS.
* Added emulated guest pthreads from shadPS4: creating, running, joining, detaching and exiting
  threads, `pthread_once`, thread IDs and names, the `pthread_attr_*` functions, thread stacks and
  per-thread TLS, with `sceKernelGetProcParam` and `exit`.
* Executed games: the linker starts dependent modules after their dependencies and runs the
  executable on the first guest pthread.
* Excluded PS5 dynamic and no-access loader segments from reported module segments and changed
  segment overflow to a warning.
* Skipped missing SELF library-version data without reporting a read error.
* Kept the original primary TLS allocation when another initial thread allocates TLS.
* Clarified power-of-two alignment expressions without changing their behavior.
