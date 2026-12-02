// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  shadPS5's: TcbCtor and TcbDtor, which shadPS4 declares where they're used.
//   2026-11-24  RegisterRtld, which shadPS4 declares in threads.h.

#pragma once

#include "core/tls.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

struct Pthread;

// A thread's TCB, with the eboot's static TLS in front of it and a DTV. The primary thread's is
// flexible memory, the rest the game's heap (or the host's, before the game has one).
Core::Tcb* TcbCtor(Pthread* thread, int initial);

// Frees a TCB, its static TLS and the TLS blocks other modules got on first use.
void TcbDtor(Core::Tcb* oldtls);

// __tls_get_addr, the runtime linker's part of libkernel.
void RegisterRtld(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
