// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The devtools over the game's code and memory: guest_code.h, the memory search, and the
// disassembler, memory viewer and memory map windows.

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include "common/singleton.h"
#include "core/devtools/guest_code.h"
#include "core/devtools/widget/disassembler.h"
#include "core/devtools/widget/memory_map.h"
#include "core/devtools/widget/memory_search.h"
#include "core/devtools/widget/memory_viewer.h"
#include "core/file_sys/fs.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/module.h"
#include "elf_builder.h"
#include "imgui_text.h"

namespace fs = std::filesystem;
using namespace Core;
namespace G = Core::Devtools::GuestCode;
using Core::Devtools::Widget::MemorySearch;

namespace {

using TestElf::LinkModule;
using TestElf::R_JUMP_SLOT;

// The eboot's code, at 0:
//   00  call 0x20             to the PLT entry for hleFunc
//   05  lea rax, [rip+...]    hleFunc's GOT slot, 0x4000
//   0c  jmp 0x10
//   0e  ud2
//   10  ret                   the entry point
//   11  int3 x 15
//   20  jmp [rip+...]         through hleFunc's GOT slot
//   26  db 0x06               not an instruction in 64-bit code
std::vector<u8> Code() {
    std::vector<u8> code = {
        0xE8, 0x1B, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x05, 0xF4,
        0x3F, 0x00, 0x00, 0xEB, 0x02, 0x0F, 0x0B, 0xC3,
    };
    code.resize(0x20, 0xCC);
    const std::vector<u8> plt = {0xFF, 0x25, 0xDA, 0x3F, 0x00, 0x00, 0x06};
    code.insert(code.end(), plt.begin(), plt.end());
    return code;
}
constexpr u64 CODE_SIZE = 0x27;

// hleFunc from libSceHle (ID 2, "C"), funcA from libGame (1, "B") and missing, which nothing
// has: GOT slots 0x4000, 0x4008 and 0x4010.
std::vector<u8> Eboot() {
    return LinkModule({{"libGame", 1, 1}, {"libSceHle", 1, 2}}, {{"libGame", 1}, {"libSceHle", 2}},
                      {
                          {"funcA#B#B", 1, 2},
                          {"hleFunc#C#C", 1, 2},
                          {"missing#B#B", 1, 2},
                      },
                      {},
                      {
                          {0x4000, R_JUMP_SLOT, 2},
                          {0x4008, R_JUMP_SLOT, 1},
                          {0x4010, R_JUMP_SLOT, 3},
                      },
                      {}, {}, Code());
}

// libGame, exporting funcA at 0x10.
std::vector<u8> GameLibrary() {
    TestElf::Options library;
    library.type = 0xFE18;
    return LinkModule({{"libGame", 1, 0, true}}, {{"libGame", 0, true}},
                      {{"funcA#A#A", 1, 2, 0x10}}, {}, {}, library);
}

u64 PS5_SYSV_ABI HleFunc() {
    return 0;
}

// The eboot and libGame loaded and relocated, with hleFunc from HLE.
class GuestCodeTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_guest_code_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root / "sce_module");
        mnt()->Mount(root, "/app0", true);
        Write("eboot.bin", Eboot());
        Write("sce_module/libGame.prx", GameLibrary());
        linker = std::make_unique<Linker>();
        ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
        ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
        auto* sym = &linker->GetHLESymbols();
        LIB_FUNCTION("hleFunc", "libSceHle", 1, "libSceHle", HleFunc);
        ASSERT_TRUE(linker->RelocateAllImports());
        base = linker->GetModule(0)->GetBaseAddress();
        game = linker->GetModule(1)->GetBaseAddress();
        reader = G::LiveReader(*linker, *memory);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        linker.reset();
        mnt()->UnmountAll();
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    void Write(const fs::path& name, const std::vector<u8>& bytes) {
        std::ofstream(root / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    std::unique_ptr<Linker> linker;
    u64 base = 0;
    u64 game = 0;
    G::Reader reader;
};

} // namespace

TEST_F(GuestCodeTest, Modules) {
#ifdef ARCH_X86_64
    EXPECT_EQ(Module::GetTrampolineSize(), 8_MB) << "the instruction patcher's";
#endif
    const auto modules = G::ListModules(*linker);
    ASSERT_EQ(modules.size(), 2u);
    const auto& eboot = modules[0];
    EXPECT_EQ(eboot.name, "eboot.bin");
    EXPECT_EQ(eboot.base, base);
    EXPECT_EQ(eboot.entry, base + 0x10);
    const u64 aligned = linker->GetModule(0)->aligned_base_size;
    EXPECT_EQ(eboot.size, aligned + Module::GetTrampolineSize());
    ASSERT_FALSE(eboot.code.empty());
    EXPECT_EQ(eboot.code[0].start, base) << "the executable segment";
    EXPECT_EQ(eboot.code[0].end, base + CODE_SIZE);
    if (Module::GetTrampolineSize() != 0) {
        ASSERT_EQ(eboot.code.size(), 2u);
        EXPECT_EQ(eboot.code[1].start, base + aligned) << "the trampolines";
        EXPECT_EQ(eboot.code[1].end, base + aligned + Module::GetTrampolineSize());
    } else {
        EXPECT_EQ(eboot.code.size(), 1u);
    }
    EXPECT_EQ(modules[1].name, "libGame.prx");
    EXPECT_EQ(modules[1].base, game);
}

TEST_F(GuestCodeTest, ReadsCodeOnly) {
    u8 bytes[16]{};
    EXPECT_EQ(reader.read(base, bytes, 5), 5u);
    EXPECT_EQ(bytes[0], 0xE8);
    EXPECT_EQ(reader.read(base + 0x20, bytes, sizeof(bytes)), 7u) << "to the end of the code";
    EXPECT_EQ(reader.read(base + 0x4000, bytes, 8), 0u) << "data";
    EXPECT_EQ(reader.read(0x1000, bytes, 8), 0u) << "outside the modules";
    if (Module::GetTrampolineSize() != 0) {
        const u64 trampolines = base + linker->GetModule(0)->aligned_base_size;
        EXPECT_EQ(reader.read(trampolines, bytes, sizeof(bytes)), sizeof(bytes));
        EXPECT_EQ(reader.read_elf(trampolines, bytes, sizeof(bytes)), 0u) << "not in the file";
    }

    // The file's bytes, to the end of the segment's file part.
    std::memset(bytes, 0, sizeof(bytes));
    EXPECT_EQ(reader.read_elf(base + 5, bytes, 3), 3u);
    EXPECT_EQ(bytes[0], 0x48);
    EXPECT_EQ(bytes[2], 0x05);
    EXPECT_EQ(reader.read_elf(base + 0x24, bytes, sizeof(bytes)), 3u);
    EXPECT_EQ(reader.read_elf(base + 0x4000, bytes, 8), 0u) << "not code";
}

TEST_F(GuestCodeTest, Names) {
    EXPECT_EQ(reader.import_name(base + 0x4000), "hleFunc (libSceHle) -> HLE");
    EXPECT_EQ(reader.import_name(base + 0x4008), "funcA (libGame) -> libGame.prx+0x10");
    const std::string missing = reader.import_name(base + 0x4010);
    EXPECT_EQ(missing.rfind("missing (libGame) -> 0x", 0), 0u) << missing << ": its stub";
    EXPECT_EQ(reader.import_name(base + 0x4018), "") << "no import's slot";
    *reinterpret_cast<u64*>(base + 0x4010) = 0;
    EXPECT_EQ(reader.import_name(base + 0x4010), "missing (libGame) -> not resolved");
    EXPECT_EQ(reader.import_name(base + 0x4004), "");
    EXPECT_EQ(reader.symbol_name(game + 0x10), "funcA (libGame)");
    EXPECT_EQ(reader.symbol_name(game + 0x11), "");
    EXPECT_EQ(reader.locate(game + 0x10), "libGame.prx+0x10");
    EXPECT_EQ(reader.locate(0x1000), "");
}

TEST_F(GuestCodeTest, Disassembles) {
    const auto lines = G::Disassemble(reader, base, 100);
    ASSERT_EQ(lines.size(), 22u) << "to the end of the code";

    EXPECT_EQ(lines[0].address, base);
    EXPECT_EQ(lines[0].length, 5);
    EXPECT_TRUE(lines[0].valid);
    EXPECT_TRUE(lines[0].is_branch);
    EXPECT_TRUE(lines[0].is_call);
    EXPECT_EQ(lines[0].target, base + 0x20);
    EXPECT_EQ(lines[0].comment, "hleFunc (libSceHle) -> HLE") << "through its PLT entry";
    EXPECT_EQ(lines[0].text.rfind("call ", 0), 0u) << lines[0].text;
    EXPECT_FALSE(lines[0].patched);

    EXPECT_EQ(lines[1].address, base + 5);
    EXPECT_FALSE(lines[1].is_branch);
    EXPECT_EQ(lines[1].memory, base + 0x4000);
    EXPECT_EQ(lines[1].comment, "hleFunc (libSceHle) -> HLE") << "its GOT slot";
    EXPECT_EQ(lines[1].text.rfind("lea rax, ", 0), 0u) << lines[1].text;

    EXPECT_TRUE(lines[2].is_branch);
    EXPECT_FALSE(lines[2].is_call);
    EXPECT_EQ(lines[2].target, base + 0x10);
    EXPECT_EQ(lines[2].comment, "") << "jumps stay in their function";
    EXPECT_EQ(lines[3].text, "ud2");
    EXPECT_EQ(lines[4].text, "ret");
    EXPECT_EQ(lines[5].text, "int3");

    const auto& plt = lines[20];
    EXPECT_EQ(plt.address, base + 0x20);
    EXPECT_EQ(plt.memory, base + 0x4000);
    EXPECT_EQ(plt.comment, "hleFunc (libSceHle) -> HLE");
    const auto& bad = lines[21];
    EXPECT_FALSE(bad.valid);
    EXPECT_EQ(bad.length, 1);
    EXPECT_EQ(bad.text, "db 0x06");

    EXPECT_EQ(G::Disassemble(reader, base, 3).size(), 3u);
    EXPECT_TRUE(G::Disassemble(reader, base + 0x4000, 3).empty()) << "data";

    // A call to a module's own code is named by where it goes.
    G::Reader named = reader;
    named.import_name = nullptr;
    const auto call = G::Disassemble(named, base, 1);
    ASSERT_EQ(call.size(), 1u);
    EXPECT_EQ(call[0].comment, "eboot.bin+0x20");
}

TEST_F(GuestCodeTest, DisassemblesAround) {
    std::size_t at = 99;
    const auto lines = G::DisassembleAround(reader, base + 0x10, 3, 1, &at);
    ASSERT_EQ(at, 3u);
    ASSERT_EQ(lines.size(), 5u);
    EXPECT_EQ(lines[0].address, base + 5) << "lined up with the code from its start";
    EXPECT_EQ(lines[1].address, base + 0xC);
    EXPECT_EQ(lines[2].address, base + 0xE);
    EXPECT_EQ(lines[3].address, base + 0x10);
    EXPECT_EQ(lines[4].address, base + 0x11);

    const auto first = G::DisassembleAround(reader, base, 3, 0, &at);
    EXPECT_EQ(at, 0u) << "nothing before the code";
    ASSERT_EQ(first.size(), 1u);
}

TEST_F(GuestCodeTest, PatchedCode) {
    const u64 page = base & ~(GUEST_PAGE_SIZE - 1);
    ASSERT_EQ(
        memory->Protect(page, GUEST_PAGE_SIZE, MemoryProt::CpuReadWrite | MemoryProt::CpuExec), 0);
    *reinterpret_cast<u8*>(base + 0x10) = 0x90;
    ASSERT_EQ(memory->Protect(page, GUEST_PAGE_SIZE, MemoryProt::CpuRead | MemoryProt::CpuExec), 0);
    const auto lines = G::Disassemble(reader, base + 0xE, 2);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_FALSE(lines[0].patched);
    EXPECT_TRUE(lines[1].patched);
    EXPECT_EQ(lines[1].text, "nop");
    EXPECT_EQ(lines[1].elf_text, "ret");

    G::Reader no_file = reader;
    no_file.read_elf = nullptr;
    EXPECT_FALSE(G::Disassemble(no_file, base + 0x10, 1)[0].patched);
}

TEST_F(GuestCodeTest, ReadsMappedMemory) {
    // Three pages, the middle one not readable. Executable from the start, as a game's code is:
    // flexible memory is otherwise shared memory, which macOS can't make executable later.
    void* addr = nullptr;
    ASSERT_EQ(memory->MapMemory(&addr, 0, 3 * GUEST_PAGE_SIZE,
                                MemoryProt::CpuReadWrite | MemoryProt::CpuExec,
                                MemoryMapFlags::NoFlags, VMAType::Flexible, "three pages"),
              0);
    const u64 at = reinterpret_cast<u64>(addr);
    std::memset(addr, 0x5A, GUEST_PAGE_SIZE);
    ASSERT_EQ(memory->Protect(at + GUEST_PAGE_SIZE, GUEST_PAGE_SIZE, MemoryProt::NoAccess), 0);
    std::vector<u8> bytes(3 * GUEST_PAGE_SIZE);
    EXPECT_EQ(memory->ReadMapped(at, bytes.data(), bytes.size()), GUEST_PAGE_SIZE);
    EXPECT_EQ(bytes[GUEST_PAGE_SIZE - 1], 0x5A);
    EXPECT_EQ(memory->ReadMapped(at + GUEST_PAGE_SIZE, bytes.data(), 16), 0u);
    EXPECT_EQ(memory->ReadMapped(at + 2 * GUEST_PAGE_SIZE, bytes.data(), 2 * GUEST_PAGE_SIZE),
              GUEST_PAGE_SIZE)
        << "to the end of the mapping";
    EXPECT_EQ(memory->ReadMapped(0x1000, bytes.data(), 16), 0u) << "below the address space";
    EXPECT_EQ(memory->ReadMapped(~u64{0} - 7, bytes.data(), 16), 0u);

    // The areas, with what's readable.
    bool found = false;
    for (const auto& area : G::ListAreas(*memory)) {
        if (area.start == at) {
            found = true;
            EXPECT_EQ(area.size, GUEST_PAGE_SIZE);
            EXPECT_TRUE(area.readable);
            EXPECT_EQ(area.type, "Flexible");
            EXPECT_EQ(area.name, "three pages");
        }
        if (area.start == at + GUEST_PAGE_SIZE) {
            EXPECT_FALSE(area.readable);
        }
        EXPECT_NE(area.type, "Free");
    }
    EXPECT_TRUE(found);

    // Execute-only, as a game's code usually is: read too, and left execute-only.
    std::memset(addr, 0, GUEST_PAGE_SIZE);
    ASSERT_EQ(memory->Protect(at + GUEST_PAGE_SIZE, GUEST_PAGE_SIZE, MemoryProt::CpuReadWrite), 0);
    std::memset(reinterpret_cast<void*>(at + GUEST_PAGE_SIZE), 0xC3, GUEST_PAGE_SIZE);
    ASSERT_EQ(memory->Protect(at + GUEST_PAGE_SIZE, GUEST_PAGE_SIZE, MemoryProt::CpuExec), 0);
    EXPECT_EQ(memory->ReadMapped(at, bytes.data(), bytes.size()), bytes.size());
    EXPECT_EQ(bytes[GUEST_PAGE_SIZE], 0xC3);
    EXPECT_EQ(bytes[2 * GUEST_PAGE_SIZE - 1], 0xC3);
    EXPECT_EQ(bytes[0], 0);
    for (const auto& area : G::ListAreas(*memory)) {
        if (area.start == at + GUEST_PAGE_SIZE) {
            EXPECT_TRUE(area.readable) << "for the devtools";
        }
    }
#ifdef __linux__
    std::ifstream maps{"/proc/self/maps"};
    std::string line;
    std::string perms;
    while (std::getline(maps, line)) {
        const u64 start = std::stoull(line.substr(0, line.find('-')), nullptr, 16);
        const u64 end = std::stoull(line.substr(line.find('-') + 1), nullptr, 16);
        if (start <= at + GUEST_PAGE_SIZE && at + GUEST_PAGE_SIZE < end) {
            perms = line.substr(line.find(' ') + 1, 3);
        }
    }
    EXPECT_EQ(perms, "--x") << "execute-only again on the host";
#endif
    EXPECT_EQ(memory->UnmapMemory(at, 3 * GUEST_PAGE_SIZE), 0);
}

TEST_F(GuestCodeTest, DisassemblerWindow) {
    Core::Devtools::Widget::Disassembler window;
    window.linker = linker.get();
    window.memory = memory;
    window.open = true;
    window.GoTo(base);
    const std::string text = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(text.find("hleFunc (libSceHle) -> HLE"), std::string::npos) << text;
    EXPECT_NE(text.find("eboot.bin+0x5"), std::string::npos) << text;
    EXPECT_NE(text.find("e8 1b 00 00 00"), std::string::npos) << text;
    EXPECT_NE(text.find("22 instructions"), std::string::npos) << text;

    window.GoTo(base + 0x4000);
    const std::string data = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(data.find("No guest code at"), std::string::npos) << data;
}

TEST_F(GuestCodeTest, DisassemblerModuleList) {
    Core::Devtools::Widget::Disassembler window;
    window.linker = linker.get();
    window.memory = memory;
    window.open = true;
    TestImGui::Session session;
    const auto draw = [&] { window.Draw(); };
    session.Frame(draw);
    session.Frame(draw);
    const ImGuiWindow* imgui_window = ImGui::FindWindowByName("Disassembler");
    ASSERT_NE(imgui_window, nullptr);

    // The list, from the module box at the toolbar's start.
    const ImVec2 box{imgui_window->ContentRegionRect.Min.x + 20.0f,
                     imgui_window->ContentRegionRect.Min.y + 8.0f};
    session.Click(box, draw);
    ASSERT_FALSE(GImGui->OpenPopupStack.empty()) << "the list is open";
    const ImGuiWindow* list = GImGui->OpenPopupStack.back().Window;
    ASSERT_NE(list, nullptr);
    const std::string items = session.Frame(draw);
    EXPECT_NE(items.find("eboot.bin"), std::string::npos) << items;
    EXPECT_NE(items.find("libGame.prx"), std::string::npos) << items;

    // Choosing the eboot goes to its entry point; the list is reloaded meanwhile.
    session.Click({list->Pos.x + 30.0f, list->Pos.y + list->WindowPadding.y + 6.0f}, draw);
    EXPECT_TRUE(GImGui->OpenPopupStack.empty()) << "the list is closed";
    const std::string text = session.Frame(draw);
    EXPECT_NE(text.find("{ eboot.bin }"), std::string::npos) << text;
    EXPECT_NE(text.find("{ 0000000000400010 }"), std::string::npos) << "its entry: " << text;
    EXPECT_NE(text.find("eboot.bin+0x10   22 instructions"), std::string::npos) << text;
}

TEST_F(GuestCodeTest, MemoryViewerWindow) {
    Core::Devtools::Widget::MemoryViewer window;
    window.linker = linker.get();
    window.memory = memory;
    window.GoTo(base);
    EXPECT_TRUE(window.open);
    const std::string text = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(text.find("0000000000400000:  E8  1B  00  00  00  48"), std::string::npos)
        << "the eboot's code at " << std::hex << base << ": " << text;
    EXPECT_NE(text.find("read-only, refreshed every frame"), std::string::npos) << text;

    window.GoTo(0x10000);
    const std::string unmapped = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(unmapped.find("0000000000010000-000000000001ffff: nothing readable"),
              std::string::npos)
        << unmapped;

    // Some pages readable, the others shown as zeros.
    void* addr = nullptr;
    ASSERT_EQ(memory->MapMemory(&addr, 0, 2 * GUEST_PAGE_SIZE, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::NoFlags, VMAType::Flexible, "two pages"),
              0);
    const u64 at = reinterpret_cast<u64>(addr);
    ASSERT_EQ(memory->Protect(at + GUEST_PAGE_SIZE, GUEST_PAGE_SIZE, MemoryProt::NoAccess), 0);
    window.GoTo(at);
    const std::string some = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_EQ(memory->UnmapMemory(at, 2 * GUEST_PAGE_SIZE), 0);
    const u64 unreadable = 16 - GUEST_PAGE_SIZE / 0x1000;
    EXPECT_NE(some.find(std::to_string(unreadable) + " of 16 pages are not readable"),
              std::string::npos)
        << some;
}

TEST_F(GuestCodeTest, MemoryMapWindow) {
    Core::Devtools::Widget::MemoryMapViewer window;
    window.open = true;
    const std::string text = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(text.find("eboot.bin"), std::string::npos) << text;
    EXPECT_NE(text.find("libGame.prx"), std::string::npos) << text;
    EXPECT_NE(text.find("Flexible"), std::string::npos) << text;
}

namespace {

// Memory for the search: size bytes from 0x10000, with unreadable pages.
struct FakeMemory {
    static constexpr u64 Base = 0x10000;
    std::vector<u8> bytes;
    std::vector<u64> unreadable_pages; // addresses

    explicit FakeMemory(u64 size) : bytes(size) {}

    void Put(u64 address, const std::string& text) {
        std::memcpy(bytes.data() + (address - Base), text.data(), text.size());
    }

    bool Readable(u64 address) const {
        const u64 page = address & ~u64{0xFFF};
        for (const u64 p : unreadable_pages) {
            if (p == page) {
                return false;
            }
        }
        return address >= Base && address - Base < bytes.size();
    }

    MemorySearch::ReadFunc Reader() {
        return [this](u64 address, void* dst, std::size_t size) {
            std::size_t done = 0;
            while (done < size && Readable(address + done)) {
                static_cast<u8*>(dst)[done] = bytes[address + done - Base];
                done++;
            }
            return done;
        };
    }
};

std::vector<u8> Pattern(MemorySearch::Kind kind, const std::string& text) {
    std::vector<u8> out;
    std::string error;
    EXPECT_TRUE(MemorySearch::ParsePattern(kind, text, &out, &error)) << error;
    return out;
}

std::string PatternError(MemorySearch::Kind kind, const std::string& text) {
    std::vector<u8> out;
    std::string error;
    EXPECT_FALSE(MemorySearch::ParsePattern(kind, text, &out, &error)) << text;
    return error;
}

} // namespace

TEST(MemorySearchTest, Patterns) {
    using K = MemorySearch::Kind;
    EXPECT_EQ(Pattern(K::Hex, "48 8b05,FF"), (std::vector<u8>{0x48, 0x8B, 0x05, 0xFF}));
    EXPECT_EQ(Pattern(K::Text, "ab"), (std::vector<u8>{'a', 'b'}));
    EXPECT_EQ(Pattern(K::U32, "0x01020304"), (std::vector<u8>{4, 3, 2, 1}));
    EXPECT_EQ(Pattern(K::U32, "1'000"), (std::vector<u8>{0xE8, 0x03, 0, 0}));
    EXPECT_EQ(Pattern(K::U64, "0x0102030405060708"), (std::vector<u8>{8, 7, 6, 5, 4, 3, 2, 1}));
    EXPECT_EQ(PatternError(K::Hex, "4"), "an odd number of hex digits");
    EXPECT_EQ(PatternError(K::Hex, "4g"), "not a hex digit: g");
    EXPECT_EQ(PatternError(K::Hex, " "), "nothing to find");
    EXPECT_EQ(PatternError(K::Text, ""), "nothing to find");
    EXPECT_EQ(PatternError(K::U32, "0x100000000"), "too large");
    EXPECT_EQ(PatternError(K::U32, "-1"), "not an unsigned integer");
    EXPECT_EQ(PatternError(K::U64, "12x"), "not an unsigned integer");
    EXPECT_EQ(PatternError(K::U64, "99999999999999999999"), "too large");
}

TEST(MemorySearchTest, FindsAcrossSlicesAndPages) {
    // 3 MiB: a match across the first 1 MiB slice's end, one at the end, one past an unreadable
    // page, and one across it, which can't be found.
    FakeMemory memory(3u << 20);
    const u64 slice_end = FakeMemory::Base + (1u << 20);
    memory.Put(slice_end - 2, "needle");
    memory.Put(FakeMemory::Base + (3u << 20) - 6, "needle");
    memory.unreadable_pages.push_back(FakeMemory::Base + 0x5000);
    memory.Put(FakeMemory::Base + 0x5000 - 3, "needle");
    memory.Put(FakeMemory::Base + 0x6000, "needle");
    memory.Put(FakeMemory::Base, "needle");

    MemorySearch search;
    search.Start(Pattern(MemorySearch::Kind::Text, "needle"),
                 {{FakeMemory::Base, FakeMemory::Base + (3u << 20)}}, memory.Reader());
    EXPECT_TRUE(search.Running());
    EXPECT_EQ(search.Total(), 3u << 20);
    EXPECT_TRUE(search.Step(1u << 20)) << "one step doesn't search it all";
    EXPECT_LT(search.Searched(), search.Total());
    while (search.Step()) {
    }
    EXPECT_FALSE(search.Running());
    EXPECT_EQ(search.Searched(), search.Total());
    EXPECT_EQ(search.Hits(), (std::vector<u64>{FakeMemory::Base, FakeMemory::Base + 0x6000,
                                               slice_end - 2, FakeMemory::Base + (3u << 20) - 6}));
    EXPECT_FALSE(search.HitLimit());
    EXPECT_FALSE(search.Cancelled());
    EXPECT_EQ(search.PatternSize(), 6u);
}

TEST(MemorySearchTest, RangesLimitAndCancel) {
    FakeMemory memory(0x4000);
    for (u64 i = 0; i < 0x40; i++) {
        memory.Put(FakeMemory::Base + i * 0x100, "x");
    }
    MemorySearch search;
    // Ranges in order: the second first.
    search.Start({'x'},
                 {{FakeMemory::Base + 0x1000, FakeMemory::Base + 0x1201},
                  {FakeMemory::Base, FakeMemory::Base + 0x101}},
                 memory.Reader());
    while (search.Step()) {
    }
    EXPECT_EQ(search.Hits(), (std::vector<u64>{FakeMemory::Base + 0x1000, FakeMemory::Base + 0x1100,
                                               FakeMemory::Base + 0x1200, FakeMemory::Base,
                                               FakeMemory::Base + 0x100}));

    search.Start({'x'}, {{FakeMemory::Base, FakeMemory::Base + 0x4000}}, memory.Reader(), 5);
    while (search.Step()) {
    }
    EXPECT_EQ(search.Hits().size(), 5u);
    EXPECT_TRUE(search.HitLimit());

    search.Start({'x'}, {{FakeMemory::Base, FakeMemory::Base + 0x4000}}, memory.Reader());
    EXPECT_TRUE(search.Step(0x800));
    search.Cancel();
    EXPECT_FALSE(search.Running());
    EXPECT_TRUE(search.Cancelled());
    EXPECT_FALSE(search.Step());
    EXPECT_EQ(search.Hits().size(), 8u);

    search.Start({'x'}, {}, memory.Reader());
    EXPECT_FALSE(search.Running()) << "nowhere to search";
}
