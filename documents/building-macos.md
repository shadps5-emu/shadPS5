<!--
SPDX-FileCopyrightText: 2024 shadPS4 Emulator Project
SPDX-FileCopyrightText: 2026 shadPS5 Emulator Project
SPDX-License-Identifier: GPL-2.0-or-later
-->

## Build shadPS5 for macOS

You need a Mac with Apple Silicon, macOS 26 or newer and Xcode 26 or newer.

### Install the tools

Install [Homebrew](https://brew.sh/), then:
```
brew install cmake ninja
```

macOS has no Vulkan of its own. The build makes the KosmicKrisp Vulkan driver, which needs these:
```
brew install meson pkg-config llvm spirv-tools spirv-llvm-translator libclc
pip3 install --break-system-packages mako packaging pyyaml
```

You can skip the driver with `-DENABLE_SYSTEM_VULKAN=ON` when configuring. You then need a Vulkan setup of your own that runs shadPS5.

### Build

```
git clone --recursive https://github.com/shadps5-emu/shadPS5.git
cd shadPS5
cmake -G Ninja -B build -DCMAKE_OSX_ARCHITECTURES=x86_64
cmake --build build
```

Keep these files together, the emulator finds its driver next to itself:
```
shadPS5
libvulkan.dylib
libvulkan_kosmickrisp.dylib
kosmickrisp_mesa_icd.json
```
