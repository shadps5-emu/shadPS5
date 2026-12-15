// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-12  shadPS4's sysmodule_table.h with the PS5 table in place of the PS4 one, as
//               libSceSysmodule has it. The struct and the flags enum are shadPS4's, with the
//               PS5's flag 0x80 added and the PS4-only IsNeo, IsNeoMode and IsPrivEx dropped.
//   2026-12-15  Brought over from shadps5test.
//   2026-12-15  The arrays are inline variables, so the table can be included where it's tested;
//               checked row by row against the PS5's libSceSysmodule.sprx.
//
// shadPS4's table is the array PS4 firmware 12.52's libSceSysmodule hardcodes. This one is the
// array the PS5 libSceSysmodule.sprx hardcodes for PS5 processes (the one it uses when
// sceKernelIsPs4Process() is 0), dumped the same way:
//
//   - All 416 slots, in the library's order, so the indexes in the arrays below are the
//     library's own. Slot 0 and the unused slots are empty rows, as shadPS4's slot 0 is.
//   - Ids, names, flags and load lists as stored. A load list starts with the module itself
//     and repeats a module when the library's list does.
//   - Names are the library's, so ten public modules carry ".native" (libSceNgs2.native,
//     libSceFont.native, ...): that is the file the PS5 loads for them.

#pragma once

#include <array>

#include "common/types.h"

namespace Libraries::SysModule {

/**
 * libSceSysmodule hardcodes an array of valuable data about loading each PS5 module.
 * This header stores the contents of this array, as dumped from the PS5 libSceSysmodule (13.60),
 * and altered to fit within my simplified internal module struct.
 */

// This is an internal struct. Doesn't match the real one exactly.
struct ProsperoSysmoduleModuleInternal {
    u32 id;             // User requested ID
    s32 handle;         // Handle of the module, once loaded
    s32 is_loaded;      // 0 by default, set to 1 once loaded.
    s32 flags;          // Miscellaneous details about the module
    const char* name;   // Name of the actual SPRX/PRX library
    const u16* to_load; // Pointer to an array of modules to load
    s32 num_to_load;    // Number of indicies in the array of modules
};

// This enum contains helpful identifiers for some bits used in the flags of a module.
enum ProsperoSysmoduleModuleInternalFlags : s32 {
    IsCommon = 1,        // Module is located in /system/common/lib
    IsPriv = 2,          // Module is located in /system/priv/lib
    IsGame = 4,          // Module is located in /app0/sce_module
    IsDebug = 8,         // Module should only be loaded on devkit/testkit consoles
    IsDipsw = 0x80,      // PS5 only; loaded only when /dev/dipsw ioctl 0x40048807 allows
    IsCommonEx = 0x1000, // Module is located in /system_ex/common_ex/lib
};

// Arrays of modules to load for each module.
// The stored values are valid indices to modules in g_modules_array.
inline u16 g_libSceMat_modules[1] = {3};
inline u16 g_libSceNet_modules[1] = {6};
inline u16 g_libSceIpmi_modules[1] = {7};
inline u16 g_libSceMbus_modules[2] = {8, 7};
inline u16 g_libSceRegMgr_modules[1] = {9};
inline u16 g_libSceRtc_modules[1] = {10};
inline u16 g_libSceRazorCpu_modules[1] = {11};
inline u16 g_libSceAvSetting_modules[4] = {12, 8, 7, 7};
inline u16 g_libSceVideoOut_modules[7] = {13, 12, 8, 7, 7, 8, 7};
inline u16 g_libSceAgcDriver_modules[8] = {14, 13, 12, 8, 7, 7, 8, 7};
inline u16 g_libSceAgc_modules[9] = {15, 14, 13, 12, 8, 7, 7, 8, 7};
inline u16 g_libSceAudioOut_modules[4] = {16, 12, 8, 7};
inline u16 g_libSceAudioIn_modules[4] = {17, 16, 8, 7};
inline u16 g_libSceAjmi_modules[1] = {18};
inline u16 g_libSceAjm_native_modules[1] = {19};
inline u16 g_libScePad_modules[2] = {20, 8};
inline u16 g_libSceDbg_modules[1] = {21};
inline u16 g_libSceDbgAssist_modules[1] = {22};
inline u16 g_libSceNetCtl_modules[2] = {23, 7};
inline u16 g_libSceHttp_modules[8] = {24, 25, 10, 6, 10, 23, 7, 6};
inline u16 g_libSceSsl_modules[3] = {25, 10, 6};
inline u16 g_libSceNpCommon_modules[18] = {26, 24, 25, 10, 6, 10, 23, 7, 6,
                                           25, 10, 6,  23, 7, 10, 9,  7, 6};
inline u16 g_libSceNpManager_modules[34] = {27, 26, 24, 25, 10, 6, 10, 23, 7,  6,  25, 10,
                                            6,  23, 7,  10, 9,  7, 6,  24, 25, 10, 6,  10,
                                            23, 7,  6,  25, 10, 6, 23, 7,  10, 6};
inline u16 g_libSceNpWebApi_modules[66] = {
    28, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6,  24, 25,
    10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 6,  26, 24, 25, 10, 6,  10, 23, 7,  6,
    25, 10, 6,  23, 7,  10, 9,  7,  6,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  10, 6};
inline u16 g_libSceSaveData_modules[5] = {29, 31, 7, 10, 7};
inline u16 g_libSceSystemService_modules[3] = {30, 9, 7};
inline u16 g_libSceUserService_modules[2] = {31, 7};
inline u16 g_libSceCommonDialog_modules[1] = {32};
inline u16 g_libSceSysUtil_modules[2] = {33, 9};
inline u16 g_libSceRazorCpu_debug_modules[2] = {34, 11};
inline u16 g_libSceHttp2_modules[21] = {37, 24, 25, 10, 6,  10, 23, 7,  6, 40, 31,
                                        7,  10, 7,  25, 10, 6,  10, 23, 7, 6};
inline u16 g_libSceNpGameIntent_modules[20] = {38, 26, 24, 25, 10, 6,  10, 23, 7, 6,
                                               25, 10, 6,  23, 7,  10, 9,  7,  6, 7};
inline u16 g_libSceNpWebApi2_modules[87] = {
    39, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6,  24, 25,
    10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 6,  26, 24, 25, 10, 6,  10, 23, 7,  6,
    25, 10, 6,  23, 7,  10, 9,  7,  6,  37, 24, 25, 10, 6,  10, 23, 7,  6,  40, 31, 7,  10,
    7,  25, 10, 6,  10, 23, 7,  6,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  10, 6};
inline u16 g_libSceHttpCache_modules[5] = {40, 31, 7, 10, 7};
inline u16 g_libSceAmpr_modules[1] = {42};
inline u16 g_libSceWorkspace_modules[1] = {43};
inline u16 g_libSceHdrScopes_modules[1] = {44};
inline u16 g_libSceSisrMgr_modules[1] = {45};
inline u16 g_libSceDipsw_modules[1] = {64};
inline u16 g_libSceSysCore_modules[2] = {65, 7};
inline u16 g_libScePerf_modules[1] = {66};
inline u16 g_libSceFiber_modules[3] = {67, 70, 11};
inline u16 g_libSceUlt_modules[4] = {68, 67, 70, 11};
inline u16 g_libSceJobManager_modules[2] = {69, 70};
inline u16 g_ulobjmgr_modules[1] = {70};
inline u16 g_libSceDeci5_modules[1] = {72};
inline u16 g_libSceGic_modules[1] = {73};
inline u16 g_libSceGpuTrace_modules[1] = {74};
inline u16 g_libSceVdecCore_native_modules[1] = {75};
inline u16 g_libSceVdecSavc2_native_modules[1] = {76};
inline u16 g_libSceVdecShevc_native_modules[1] = {77};
inline u16 g_libSceVdecsw_modules[2] = {78, 75};
inline u16 g_libSceVideodec2_modules[2] = {79, 75};
inline u16 g_libSceGpuCapture_modules[1] = {80};
inline u16 g_libSceRandom_modules[1] = {82};
inline u16 g_libSceDiscId_modules[1] = {83};
inline u16 g_libSceJpegDec_modules[1] = {84};
inline u16 g_libSceJpegEnc_modules[1] = {85};
inline u16 g_libScePngDec_modules[1] = {86};
inline u16 g_libScePngEnc_modules[1] = {87};
inline u16 g_libSceAc3Enc_modules[2] = {88, 18};
inline u16 g_libSceAt9Enc_modules[1] = {89};
inline u16 g_libSceDtsEnc_modules[2] = {91, 18};
inline u16 g_libSceOpusCeltDec_modules[2] = {92, 18};
inline u16 g_libSceOpusCeltEnc_modules[2] = {93, 18};
inline u16 g_libSceOpusDec_modules[3] = {94, 19, 18};
inline u16 g_libSceOpusSilkEnc_modules[2] = {95, 18};
inline u16 g_libSceSrcUtl_modules[2] = {96, 18};
inline u16 g_libSceAudiodecCpu_modules[1] = {97};
inline u16 g_libSceAudiodecCpuDdp_modules[1] = {98};
inline u16 g_libSceAudiodecCpuDtsHdLbr_modules[1] = {99};
inline u16 g_libSceAudiodecCpuHevag_modules[1] = {100};
inline u16 g_libSceAudiodecCpuM4aac_modules[1] = {101};
inline u16 g_libSceAudiodecCpuDtsHdMa_modules[1] = {102};
inline u16 g_libSceAudiodecCpuLpcm_modules[1] = {103};
inline u16 g_libSceAudiodecCpuTrhd_modules[1] = {104};
inline u16 g_libSceKeyboard_modules[1] = {105};
inline u16 g_libSceM4aacEnc_modules[2] = {106, 18};
inline u16 g_libSceAudiodec_native_modules[3] = {107, 19, 18};
inline u16 g_libSceNgs2_native_modules[2] = {108, 18};
inline u16 g_libSceAudio3d_modules[5] = {109, 16, 12, 8, 7};
inline u16 g_libSceAudioSystem_modules[1] = {110};
inline u16 g_libSceVoice_modules[10] = {111, 19, 17, 16, 8, 7, 16, 12, 8, 7};
inline u16 g_libSceVoiceQos_modules[20] = {112, 111, 19, 17, 16, 8, 7,  16, 12, 8,
                                           7,   19,  17, 16, 8,  7, 16, 12, 8,  7};
inline u16 g_libSceFont_native_modules[1] = {113};
inline u16 g_libSceFontFt_modules[1] = {114};
inline u16 g_libSceFreeTypeOt_modules[1] = {115};
inline u16 g_libSceFreeTypeOl_modules[1] = {116};
inline u16 g_libSceFreeTypeOptOl_modules[1] = {117};
inline u16 g_libSceAcm_modules[1] = {118};
inline u16 g_libSceCesCs_modules[1] = {119};
inline u16 g_libSceMouse_modules[1] = {120};
inline u16 g_libSceSystemGesture_modules[1] = {121};
inline u16 g_libSceVenc_modules[4] = {123, 30, 9, 7};
inline u16 g_libSceHmd_modules[1] = {124};
inline u16 g_libSceAgcVsh_modules[1] = {125};
inline u16 g_libSceAgcVshDebug_modules[1] = {126};
inline u16 g_libSceComposite_modules[1] = {127};
inline u16 g_libSceCompositeExt_modules[1] = {128};
inline u16 g_libSceNgs2_modules[2] = {129, 18};
inline u16 g_libSceVcodec_modules[1] = {130};
inline u16 g_libSceSulphaDrv_modules[1] = {131};
inline u16 g_libSceSulpha_modules[2] = {132, 72};
inline u16 g_libSceAgcResourceRegistration_modules[1] = {133};
inline u16 g_libScePosixForWebKit_modules[1] = {136};
inline u16 g_libSceJson2_modules[1] = {137};
inline u16 g_libSceFrontPanelDisplay_modules[1] = {138};
inline u16 g_libSceVoiceCommand_modules[1] = {139};
inline u16 g_libSceTEEClient_modules[1] = {142};
inline u16 g_libSceAudioPropagation_modules[1] = {143};
inline u16 g_libSceBluetoothHid_modules[1] = {144};
inline u16 g_libSceVdecSvp9_native_modules[1] = {145};
inline u16 g_libSceCamera_modules[3] = {146, 8, 7};
inline u16 g_libSceFace_modules[1] = {147};
inline u16 g_libSceFaceTracker_modules[2] = {148, 147};
inline u16 g_libSceDepth2_modules[1] = {149};
inline u16 g_libSceCamera_2_modules[3] = {150, 8, 7};
inline u16 g_libSceHmd2_modules[1] = {151};
inline u16 g_libSceVrTracker2_modules[1] = {152};
inline u16 g_libScePfs_modules[1] = {153};
inline u16 g_libSceLibreSsl3_modules[2] = {154, 82};
inline u16 g_libSceLibreSsl_modules[2] = {155, 82};
inline u16 g_libSceHidControl_modules[1] = {156};
inline u16 g_libSceFsInternalForVsh_modules[1] = {157};
inline u16 g_libSceUsbd_modules[1] = {158};
inline u16 g_libSceVisionManager_modules[1] = {159};
inline u16 g_libSceXml_modules[1] = {160};
inline u16 g_libSceNpUtility_modules[8] = {161, 26, 24, 23, 328, 7, 82, 6};
inline u16 g_libSceNpMatching2_modules[7] = {162, 27, 26, 24, 25, 23, 6};
inline u16 g_libSceNpScoreRanking_modules[53] = {
    163, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,
    7,   6,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 6,  26,
    24,  25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6};
inline u16 g_libSceRudp_modules[1] = {164};
inline u16 g_libSceNpTus_modules[53] = {165, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,
                                        23,  7,  10, 9,  7,  6,  24, 25, 10, 6,  10, 23, 7,  6,
                                        25,  10, 6,  23, 7,  10, 6,  26, 24, 25, 10, 6,  10, 23,
                                        7,   6,  25, 10, 6,  23, 7,  10, 9,  7,  6};
inline u16 g_libSceGameLiveStreaming_modules[2] = {166, 7};
inline u16 g_libScePlayGo_modules[1] = {168};
inline u16 g_libSceVideoRecording_native_modules[4] = {169, 304, 7, 316};
inline u16 g_libSceIme_modules[2] = {170, 7};
inline u16 g_libSceImeDialog_modules[2] = {171, 7};
inline u16 g_libSceScreenShot_modules[3] = {174, 33, 7};
inline u16 g_libSceNpAuth_modules[3] = {175, 26, 27};
inline u16 g_libSceCdlgUtilServer_modules[2] = {176, 30};
inline u16 g_libSceSaveDataDialog_native_modules[4] = {177, 10, 32, 30};
inline u16 g_libSceMsgDialog_native_modules[1] = {179};
inline u16 g_libSceContentExport_modules[1] = {180};
inline u16 g_libSceAppInstUtil_modules[1] = {181};
inline u16 g_libSceNpCommerce_modules[1] = {182};
inline u16 g_libSceWebBrowserDialog_modules[1] = {184};
inline u16 g_libSceErrorDialog_modules[1] = {185};
inline u16 g_libSceNpTrophy_modules[1] = {186};
inline u16 g_libSceVideoCoreInterface_modules[1] = {187};
inline u16 g_libSceNpSns_modules[1] = {189};
inline u16 g_libSceAppContent_modules[1] = {193};
inline u16 g_libSceMarlin_modules[1] = {194};
inline u16 g_libSceRemoteplay_modules[1] = {196};
inline u16 g_libSceNpEulaDialog_modules[1] = {198};
inline u16 g_libSceBgft_modules[1] = {199};
inline u16 g_libSceBemp2sys_modules[1] = {200};
inline u16 g_libSceBeisobmf_modules[1] = {201};
inline u16 g_libSceVideoNativeExtEssential_modules[1] = {203};
inline u16 g_libScePsm_modules[1] = {205};
inline u16 g_libSceDtcpIp_modules[1] = {206};
inline u16 g_libSceKbEmulate_modules[1] = {207};
inline u16 g_libSceAppChecker_modules[1] = {208};
inline u16 g_libSceContentSearch_modules[1] = {210};
inline u16 g_libSceShareUtility_modules[1] = {211};
inline u16 g_libSceGameUpdate_modules[2] = {214, 7};
inline u16 g_libSceAutoMounterClient_modules[2] = {215, 7};
inline u16 g_libSceVshctl_modules[1] = {216};
inline u16 g_libSceConvertKeycode_modules[1] = {217};
inline u16 g_libSceSharePlay_modules[1] = {218};
inline u16 g_libSceUsbStorage_modules[2] = {219, 7};
inline u16 g_libSceUsbStorageDialog_modules[1] = {220};
inline u16 g_libSceNpSnsYouTubeDialog_modules[2] = {221, 189};
inline u16 g_libSceBackupRestoreUtil_modules[1] = {223};
inline u16 g_libSceSpSysCallWrapper_modules[3] = {226, 23, 7};
inline u16 g_libSceLoginDialog_modules[2] = {229, 7};
inline u16 g_libSceLoginService_modules[2] = {230, 7};
inline u16 g_libSceSigninDialog_modules[2] = {231, 7};
inline u16 g_libSceWkFontConfig_modules[1] = {234};
inline u16 g_libSceLoginMgrServer_modules[1] = {237};
inline u16 g_libSceVideoOutSecondary_modules[10] = {239, 304, 7, 13, 12, 8, 7, 7, 8, 7};
inline u16 g_libSceContentDelete_modules[1] = {240};
inline u16 g_libSceImeBackend_modules[1] = {241};
inline u16 g_libSceNetCtlApDialog_modules[1] = {242};
inline u16 g_libScePlayGoDialog_modules[1] = {243};
inline u16 g_libSceSocialScreen_modules[11] = {244, 239, 304, 7, 13, 12, 8, 7, 7, 8, 7};
inline u16 g_libSceSystemLogger_modules[2] = {250, 7};
inline u16 g_libSceShareFactoryUtil_modules[1] = {253};
inline u16 g_libSceDataTransfer_modules[1] = {254};
inline u16 g_libSceAbstractStorage_modules[1] = {256};
inline u16 g_libSceImageUtil_modules[1] = {257};
inline u16 g_libSceMetadataReaderWriter_modules[1] = {258};
inline u16 g_libSceJpegParser_modules[1] = {259};
inline u16 g_libSceGvMp4Parser_modules[1] = {260};
inline u16 g_libScePngParser_modules[1] = {261};
inline u16 g_libSceGifParser_modules[1] = {262};
inline u16 g_libSceAbstractLocal_modules[1] = {264};
inline u16 g_libSceAbstractYoutube_modules[1] = {266};
inline u16 g_libSceAbstractTwitter_modules[1] = {267};
inline u16 g_libSceNpUniversalDataSystem_modules[1] = {270};
inline u16 g_libSceJitBridge_modules[4] = {275, 30, 9, 7};
inline u16 g_libSceJscCompiler_modules[1] = {276};
inline u16 g_libSceOrbisCompat_modules[23] = {277, 13,  12, 8,  7,  7, 8,  7, 20, 8, 30, 9,
                                              7,   155, 82, 25, 10, 6, 23, 7, 6,  9, 10};
inline u16 g_libSceWeb_modules[6] = {278, 279, 205, 277, 31, 7};
inline u16 g_libSceWebKit2_modules[25] = {279, 281, 277, 13, 12, 8,  7, 7,  8, 7, 20, 8, 30,
                                          9,   7,   155, 82, 25, 10, 6, 23, 7, 6, 9,  10};
inline u16 g_libSceWebKit2Secure_modules[29] = {280, 275, 30, 9, 7,  281, 277, 13, 12, 8,
                                                7,   7,   8,  7, 20, 8,   30,  9,  7,  155,
                                                82,  25,  10, 6, 23, 7,   6,   9,  10};
inline u16 g_libScePrecompiledShaders_modules[1] = {281};
inline u16 g_libSceRnpsAppMgr_modules[1] = {282};
inline u16 g_libSceAsyncStorageInternal_modules[1] = {283};
inline u16 g_libSceNKWeb_modules[1] = {286};
inline u16 g_libSceNKWebKit_modules[3] = {287, 288, 136};
inline u16 g_libSceNKWebKitRequirements_modules[1] = {288};
inline u16 g_libSceVnaInternal_modules[1] = {289};
inline u16 g_libSceVnaWebsocket_modules[1] = {290};
inline u16 g_libSceAvcap2_modules[2] = {304, 7};
inline u16 g_libSceSystemLogger2NativeQueueClient_modules[2] = {305, 7};
inline u16 g_libSceSystemLogger2Delivery_modules[13] = {306, 25, 10, 6, 24, 25, 10,
                                                        6,   10, 23, 7, 6,  6};
inline u16 g_libScePlayerInvitationDialog_modules[1] = {307};
inline u16 g_libScePlayerSelectionDialog_modules[1] = {308};
inline u16 g_libSceShare_native_modules[1] = {309};
inline u16 g_libSceShareInternal_native_modules[1] = {310};
inline u16 g_libSceNpTrophy2_modules[1] = {311};
inline u16 g_libSceVideoStreamingEngine_modules[55] = {
    312, 332, 107, 19, 18, 97, 98, 101, 75, 154, 82, 30, 9,  7,  37, 24, 25, 10, 6,
    10,  23,  7,   6,  40, 31, 7,  10,  7,  25,  10, 6,  10, 23, 7,  6,  23, 7,  25,
    10,  6,   24,  25, 10, 6,  10, 23,  7,  6,   13, 12, 8,  7,  7,  8,  7};
inline u16 g_libSceAvPlayer_native_modules[6] = {313, 79, 75, 107, 19, 18};
inline u16 g_libSceNpSessionSignaling_modules[171] = {
    314, 39, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25,  10, 6,  23, 7,  10, 9,  7,  6,  24,
    25,  10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10,  6,  26, 24, 25, 10, 6,  10, 23, 7,
    6,   25, 10, 6,  23, 7,  10, 9,  7,  6,  37, 24, 25,  10, 6,  10, 23, 7,  6,  40, 31, 7,
    10,  7,  25, 10, 6,  10, 23, 7,  6,  24, 25, 10, 6,   10, 23, 7,  6,  25, 10, 6,  10, 6,
    26,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23,  7,  10, 9,  7,  6,  27, 26, 24, 25,
    10,  6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,   7,  6,  24, 25, 10, 6,  10, 23, 7,
    6,   25, 10, 6,  23, 7,  10, 6,  37, 24, 25, 10, 6,   10, 23, 7,  6,  40, 31, 7,  10, 7,
    25,  10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  328, 7,  82, 6,  10};
inline u16 g_libSceNpEntitlementAccess_modules[1] = {315};
inline u16 g_libSceResourceArbitrator_modules[1] = {316};
inline u16 g_libSceVoiceChat_modules[37] = {317, 27, 26, 24, 25, 10, 6, 10, 23, 7,  6, 25, 10,
                                            6,   23, 7,  10, 9,  7,  6, 24, 25, 10, 6, 10, 23,
                                            7,   6,  25, 10, 6,  23, 7, 10, 6,  7,  10};
inline u16 g_libSceNpCppWebApi_modules[90] = {
    318, 137, 39, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6,  24,
    25,  10,  6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 6,  26, 24, 25, 10, 6,  10, 23, 7,  6,
    25,  10,  6,  23, 7,  10, 9,  7,  6,  37, 24, 25, 10, 6,  10, 23, 7,  6,  40, 31, 7,  10, 7,
    25,  10,  6,  10, 23, 7,  6,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  10, 6,  10};
inline u16 g_libSceMediaFrameworkInterface_modules[2] = {319, 7};
inline u16 g_libSceMediaAppSharedStorage_modules[2] = {320, 7};
inline u16 g_libSceSystemTts_modules[1] = {321};
inline u16 g_libSceNpTextToSpeech_modules[1] = {323};
inline u16 g_libSceNpSpeechToText_modules[1] = {324};
inline u16 g_libSceNpRemotePlaySessionSignaling_modules[172] = {
    325, 314, 39, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25,  10, 6,  23, 7,  10, 9,  7,  6,
    24,  25,  10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10,  6,  26, 24, 25, 10, 6,  10, 23,
    7,   6,   25, 10, 6,  23, 7,  10, 9,  7,  6,  37, 24, 25,  10, 6,  10, 23, 7,  6,  40, 31,
    7,   10,  7,  25, 10, 6,  10, 23, 7,  6,  24, 25, 10, 6,   10, 23, 7,  6,  25, 10, 6,  10,
    6,   26,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23,  7,  10, 9,  7,  6,  27, 26, 24,
    25,  10,  6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,   7,  6,  24, 25, 10, 6,  10, 23,
    7,   6,   25, 10, 6,  23, 7,  10, 6,  37, 24, 25, 10, 6,   10, 23, 7,  6,  40, 31, 7,  10,
    7,   25,  10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  328, 7,  82, 6,  10};
inline u16 g_libSceMusicCoreInterface_modules[1] = {326};
inline u16 g_libSceJemspace_modules[1] = {327};
inline u16 g_libSceSystemLogger2Game_modules[3] = {328, 7, 82};
inline u16 g_libSceVideoArbitration_modules[1] = {331};
inline u16 g_libScePlayReady4_modules[1] = {332};
inline u16 g_libSceBgsStorage_modules[2] = {333, 283};
inline u16 g_libSceCustomMusicSysCallWrapper_modules[1] = {334};
inline u16 g_libSceCustomMusicAudioOut_modules[1] = {335};
inline u16 g_libSceWebmParserMdrw_modules[1] = {336};
inline u16 g_libSceIdu_modules[1] = {337};
inline u16 g_libSceConnectAccountDialog_modules[1] = {338};
inline u16 g_libSceAppDbShellCoreClient_modules[1] = {339};
inline u16 g_libSceIcu_modules[1] = {340};
inline u16 g_libSceGLSlimVSH_modules[1] = {341};
inline u16 g_libcairo_modules[11] = {344, 345, 406, 405, 390, 407, 406, 405, 390, 340, 136};
inline u16 g_libfontconfig_modules[1] = {345};
inline u16 g_libSceTextToSpeech2_modules[5] = {348, 412, 328, 7, 82};
inline u16 g_libSceContentListController_modules[1] = {349};
inline u16 g_libSceJsc_modules[3] = {350, 340, 136};
inline u16 g_libcurl_modules[2] = {351, 136};
inline u16 g_libSceCdlgG2P_modules[1] = {352};
inline u16 g_libSceCdlgPlayerReview_modules[1] = {353};
inline u16 g_libSceVideoStreamingEngine_sys_modules[54] = {
    354, 107, 19, 18, 97, 98, 101, 75, 154, 82, 30, 9,  7,  37, 24, 25, 10, 6,
    10,  23,  7,  6,  40, 31, 7,   10, 7,   25, 10, 6,  10, 23, 7,  6,  23, 7,
    25,  10,  6,  24, 25, 10, 6,   10, 23,  7,  6,  13, 12, 8,  7,  7,  8,  7};
inline u16 g_libSceSystemLogger2_modules[5] = {355, 7, 10, 9, 82};
inline u16 g_libSceJxr_modules[1] = {356};
inline u16 g_libSceJxrParser_modules[1] = {357};
inline u16 g_libSceMediaFrameworkUtil_modules[2] = {358, 7};
inline u16 g_libSceNpPartner001_modules[1] = {359};
inline u16 g_libSceHubAppUtil_modules[1] = {360};
inline u16 g_libSceMusicFrameworkInterface_modules[4] = {361, 319, 7, 367};
inline u16 g_libSceRemotePlayClientIpc_modules[1] = {362};
inline u16 g_libSceEsvm_modules[3] = {363, 319, 7};
inline u16 g_libSceEsvmEngine_modules[23] = {364, 332, 99, 101, 98, 97, 107, 19, 18, 154, 82, 75,
                                             30,  9,   7,  13,  12, 8,  7,   7,  8,  7,   10};
inline u16 g_libSceAvcap2mvr_modules[1] = {366};
inline u16 g_libSceAppDbShellCoreClientForSystemService_modules[1] = {367};
inline u16 g_libSceVdecwrap_modules[2] = {368, 75};
inline u16 g_libSceFontGs_native_modules[1] = {369};
inline u16 g_libwvoec_modules[1] = {370};
inline u16 g_libSceVrSetupDialog_modules[1] = {371};
inline u16 g_libSceProprietaryVoiceChatHelper_native_modules[3] = {373, 7, 10};
inline u16 g_libSceCustomMusicDummy_modules[1] = {374};
inline u16 g_libSceGLSlimClientVSH_modules[1] = {375};
inline u16 g_libSceGLSlimServerVSH_modules[1] = {376};
inline u16 g_libSceRnpsBundle_modules[1] = {377};
inline u16 g_libSceVsePlugin_modules[6] = {378, 79, 75, 107, 19, 18};
inline u16 g_libSceJsi_modules[1] = {379};
inline u16 g_libScePlayAreaEditor_modules[1] = {380};
inline u16 g_libSceCloudMessaging_modules[1] = {381};
inline u16 g_libSceVrTracker2_2_modules[1] = {382};
inline u16 g_libSceNetworkProfiler_modules[1] = {383};
inline u16 g_libSceFontGsm_modules[1] = {384};
inline u16 g_libSceFlexContent_modules[1] = {385};
inline u16 g_libhermes_modules[1] = {386};
inline u16 g_libSceUgcServiceS3_modules[122] = {
    387, 39, 27, 26, 24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6,
    24,  25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  23, 7,  10, 6,  26, 24, 25, 10, 6,  10,
    23,  7,  6,  25, 10, 6,  23, 7,  10, 9,  7,  6,  37, 24, 25, 10, 6,  10, 23, 7,  6,
    40,  31, 7,  10, 7,  25, 10, 6,  10, 23, 7,  6,  24, 25, 10, 6,  10, 23, 7,  6,  25,
    10,  6,  10, 6,  37, 24, 25, 10, 6,  10, 23, 7,  6,  40, 31, 7,  10, 7,  25, 10, 6,
    10,  23, 7,  6,  24, 25, 10, 6,  10, 23, 7,  6,  25, 10, 6,  6,  137};
inline u16 g_libSceNpIga_modules[1] = {388};
inline u16 g_libSceVshJpeg_modules[1] = {389};
inline u16 g_libSceVshPng_modules[1] = {390};
inline u16 g_libSceVshWebP_modules[1] = {391};
inline u16 g_libScePubSubClientShared_modules[1] = {392};
inline u16 g_libSceMat2Enc_modules[1] = {393};
inline u16 g_libSceUgcBgUploaderClient_modules[1] = {394};
inline u16 g_libSceCffMgr_modules[1] = {395};
inline u16 g_libSceNpPartnerSubscription_modules[1] = {396};
inline u16 g_libScePsml_modules[1] = {397};
inline u16 g_libScePsml_2_modules[1] = {398};
inline u16 g_libScePsml_debug_modules[1] = {399};
inline u16 g_libSceSisrSys_modules[1] = {400};
inline u16 g_libScePsmlBcSisr_modules[1] = {401};
inline u16 g_libSceNpAuthAuthorizedAppDialog_modules[1] = {402};
inline u16 g_libCFWML_modules[1] = {403};
inline u16 g_libSceVrHand_modules[1] = {404};
inline u16 g_libSceVshBrotli_modules[1] = {405};
inline u16 g_libSceVshFreeType_modules[3] = {406, 405, 390};
inline u16 g_libSceVshHarfBuzz_modules[5] = {407, 406, 405, 390, 340};
inline u16 g_libScePlayReady4L_modules[1] = {408};
inline u16 g_libSceCdlgAdIdClient_modules[1] = {409};
inline u16 g_libSceVideoStreamingEngineAudioOnly_modules[54] = {
    410, 408, 98, 101, 97, 107, 19, 18, 154, 82, 30, 9,  7,  37, 24, 25, 10, 6,
    10,  23,  7,  6,   40, 31,  7,  10, 7,   25, 10, 6,  10, 23, 7,  6,  24, 25,
    10,  6,   10, 23,  7,  6,   25, 10, 6,   23, 7,  13, 12, 8,  7,  7,  8,  7};
inline u16 g_libSceNpSessionSignalingCrossplay_modules[4] = {411, 328, 7, 82};
inline u16 g_libSceTtsEngine_modules[1] = {412};
inline u16 g_libSceAudiodecCpuOpus_modules[1] = {413};
inline u16 g_libSceWebTransport_modules[1] = {414};
inline u16 g_libSceWtIpcClient_modules[2] = {415, 7};

constexpr u64 g_num_modules = 416;
inline std::array<ProsperoSysmoduleModuleInternal, g_num_modules> g_modules_array = std::to_array<
    ProsperoSysmoduleModuleInternal>(
    {{0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 1, "libkernel", nullptr, 0},
     {0x0, -1, 0, 1, "libSceLibcInternal", nullptr, 0},
     {0x80000048, -1, 0, 9, "libSceMat", g_libSceMat_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 4, "libc", nullptr, 0},
     {0x8000001c, -1, 0, 1, "libSceNet", g_libSceNet_modules, 1},
     {0x8000001d, -1, 0, 1, "libSceIpmi", g_libSceIpmi_modules, 1},
     {0x8000001e, -1, 0, 1, "libSceMbus", g_libSceMbus_modules, 2},
     {0x8000001f, -1, 0, 1, "libSceRegMgr", g_libSceRegMgr_modules, 1},
     {0x80000020, -1, 0, 1, "libSceRtc", g_libSceRtc_modules, 1},
     {0x800000c2, -1, 0, 1, "libSceRazorCpu", g_libSceRazorCpu_modules, 1},
     {0x80000021, -1, 0, 1, "libSceAvSetting", g_libSceAvSetting_modules, 4},
     {0x80000022, -1, 0, 1, "libSceVideoOut", g_libSceVideoOut_modules, 7},
     {0x80000080, -1, 0, 1, "libSceAgcDriver", g_libSceAgcDriver_modules, 8},
     {0x80000094, -1, 0, 1, "libSceAgc", g_libSceAgc_modules, 9},
     {0x80000001, -1, 0, 1, "libSceAudioOut", g_libSceAudioOut_modules, 4},
     {0x80000002, -1, 0, 1, "libSceAudioIn", g_libSceAudioIn_modules, 4},
     {0x8000007e, -1, 0, 1, "libSceAjmi", g_libSceAjmi_modules, 1},
     {0x80000023, -1, 0, 1, "libSceAjm.native", g_libSceAjm_native_modules, 1},
     {0x80000024, -1, 0, 1, "libScePad", g_libScePad_modules, 2},
     {0x80000025, -1, 0, 9, "libSceDbg", g_libSceDbg_modules, 1},
     {0x0, -1, 0, 129, "libSceDbgAssist", g_libSceDbgAssist_modules, 1},
     {0x80000009, -1, 0, 1, "libSceNetCtl", g_libSceNetCtl_modules, 2},
     {0x8000000a, -1, 0, 1, "libSceHttp", g_libSceHttp_modules, 8},
     {0x8000000b, -1, 0, 1, "libSceSsl", g_libSceSsl_modules, 3},
     {0x8000000c, -1, 0, 1, "libSceNpCommon", g_libSceNpCommon_modules, 18},
     {0x8000000d, -1, 0, 1, "libSceNpManager", g_libSceNpManager_modules, 34},
     {0x8000000e, -1, 0, 1, "libSceNpWebApi", g_libSceNpWebApi_modules, 66},
     {0x8000000f, -1, 0, 1, "libSceSaveData", g_libSceSaveData_modules, 5},
     {0x80000010, -1, 0, 1, "libSceSystemService", g_libSceSystemService_modules, 3},
     {0x80000011, -1, 0, 1, "libSceUserService", g_libSceUserService_modules, 2},
     {0x80000018, -1, 0, 1, "libSceCommonDialog", g_libSceCommonDialog_modules, 1},
     {0x80000026, -1, 0, 1, "libSceSysUtil", g_libSceSysUtil_modules, 2},
     {0x80000075, -1, 0, 9, "libSceRazorCpu_debug", g_libSceRazorCpu_debug_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x8000008c, -1, 0, 1, "libSceHttp2", g_libSceHttp2_modules, 21},
     {0x8000008d, -1, 0, 1, "libSceNpGameIntent", g_libSceNpGameIntent_modules, 20},
     {0x8000008f, -1, 0, 1, "libSceNpWebApi2", g_libSceNpWebApi2_modules, 87},
     {0x80000078, -1, 0, 1, "libSceHttpCache", g_libSceHttpCache_modules, 5},
     {0x0, -1, 0, 1, "libSceSaveData.native", nullptr, 0},
     {0x800000b7, -1, 0, 1, "libSceAmpr", g_libSceAmpr_modules, 1},
     {0x800000bb, -1, 0, 1, "libSceWorkspace", g_libSceWorkspace_modules, 1},
     {0x800000bd, -1, 0, 9, "libSceHdrScopes", g_libSceHdrScopes_modules, 1},
     {0x800000d5, -1, 0, 1, "libSceSisrMgr", g_libSceSisrMgr_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000029, -1, 0, 2, "libSceDipsw", g_libSceDipsw_modules, 1},
     {0x80000004, -1, 0, 1, "libSceSysCore", g_libSceSysCore_modules, 2},
     {0x5, -1, 0, 9, "libScePerf", g_libScePerf_modules, 1},
     {0x6, -1, 0, 1, "libSceFiber", g_libSceFiber_modules, 3},
     {0x7, -1, 0, 1, "libSceUlt", g_libSceUlt_modules, 4},
     {0xfe, -1, 0, 4, "libSceJobManager", g_libSceJobManager_modules, 2},
     {0x0, -1, 0, 1, "ulobjmgr", g_ulobjmgr_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x10a, -1, 0, 9, "libSceDeci5", g_libSceDeci5_modules, 1},
     {0x107, -1, 0, 1, "libSceGic", g_libSceGic_modules, 1},
     {0x8000007b, -1, 0, 9, "libSceGpuTrace", g_libSceGpuTrace_modules, 1},
     {0x80000015, -1, 0, 1, "libSceVdecCore.native", g_libSceVdecCore_native_modules, 1},
     {0x80000036, -1, 0, 1, "libSceVdecSavc2.native", g_libSceVdecSavc2_native_modules, 1},
     {0x8000003c, -1, 0, 1, "libSceVdecShevc.native", g_libSceVdecShevc_native_modules, 1},
     {0xe5, -1, 0, 1, "libSceVdecsw", g_libSceVdecsw_modules, 2},
     {0xcf, -1, 0, 1, "libSceVideodec2", g_libSceVideodec2_modules, 2},
     {0x8000007f, -1, 0, 9, "libSceGpuCapture", g_libSceGpuCapture_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xba, -1, 0, 1, "libSceRandom", g_libSceRandom_modules, 1},
     {0x104, -1, 0, 1, "libSceDiscId", g_libSceDiscId_modules, 1},
     {0x8a, -1, 0, 1, "libSceJpegDec", g_libSceJpegDec_modules, 1},
     {0x8b, -1, 0, 1, "libSceJpegEnc", g_libSceJpegEnc_modules, 1},
     {0x8c, -1, 0, 1, "libScePngDec", g_libScePngDec_modules, 1},
     {0x8d, -1, 0, 1, "libScePngEnc", g_libScePngEnc_modules, 1},
     {0x80000013, -1, 0, 2, "libSceAc3Enc", g_libSceAc3Enc_modules, 2},
     {0xd1, -1, 0, 1, "libSceAt9Enc", g_libSceAt9Enc_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000028, -1, 0, 2, "libSceDtsEnc", g_libSceDtsEnc_modules, 2},
     {0x80000044, -1, 0, 1, "libSceOpusCeltDec", g_libSceOpusCeltDec_modules, 2},
     {0x80000043, -1, 0, 1, "libSceOpusCeltEnc", g_libSceOpusCeltEnc_modules, 2},
     {0x80000069, -1, 0, 1, "libSceOpusDec", g_libSceOpusDec_modules, 3},
     {0x80000068, -1, 0, 1, "libSceOpusSilkEnc", g_libSceOpusSilkEnc_modules, 2},
     {0x103, -1, 0, 1, "libSceSrcUtl", g_libSceSrcUtl_modules, 2},
     {0xbd, -1, 0, 1, "libSceAudiodecCpu", g_libSceAudiodecCpu_modules, 1},
     {0xbe, -1, 0, 1, "libSceAudiodecCpuDdp", g_libSceAudiodecCpuDdp_modules, 1},
     {0xc9, -1, 0, 1, "libSceAudiodecCpuDtsHdLbr", g_libSceAudiodecCpuDtsHdLbr_modules, 1},
     {0xe1, -1, 0, 1, "libSceAudiodecCpuHevag", g_libSceAudiodecCpuHevag_modules, 1},
     {0xc0, -1, 0, 1, "libSceAudiodecCpuM4aac", g_libSceAudiodecCpuM4aac_modules, 1},
     {0x8000002d, -1, 0, 2, "libSceAudiodecCpuDtsHdMa", g_libSceAudiodecCpuDtsHdMa_modules, 1},
     {0x8000002e, -1, 0, 2, "libSceAudiodecCpuLpcm", g_libSceAudiodecCpuLpcm_modules, 1},
     {0x80000082, -1, 0, 2, "libSceAudiodecCpuTrhd", g_libSceAudiodecCpuTrhd_modules, 1},
     {0x106, -1, 0, 1, "libSceKeyboard", g_libSceKeyboard_modules, 1},
     {0xbc, -1, 0, 1, "libSceM4aacEnc", g_libSceM4aacEnc_modules, 2},
     {0x88, -1, 0, 1, "libSceAudiodec.native", g_libSceAudiodec_native_modules, 3},
     {0xb, -1, 0, 1, "libSceNgs2.native", g_libSceNgs2_native_modules, 2},
     {0xa7, -1, 0, 1, "libSceAudio3d", g_libSceAudio3d_modules, 5},
     {0x80000083, -1, 0, 2, "libSceAudioSystem", g_libSceAudioSystem_modules, 1},
     {0x1a, -1, 0, 1, "libSceVoice", g_libSceVoice_modules, 10},
     {0x1b, -1, 0, 1, "libSceVoiceQos", g_libSceVoiceQos_modules, 20},
     {0x84, -1, 0, 1, "libSceFont.native", g_libSceFont_native_modules, 1},
     {0x98, -1, 0, 1, "libSceFontFt", g_libSceFontFt_modules, 1},
     {0x99, -1, 0, 1, "libSceFreeTypeOt", g_libSceFreeTypeOt_modules, 1},
     {0x9a, -1, 0, 1, "libSceFreeTypeOl", g_libSceFreeTypeOl_modules, 1},
     {0x9b, -1, 0, 1, "libSceFreeTypeOptOl", g_libSceFreeTypeOptOl_modules, 1},
     {0x10b, -1, 0, 1, "libSceAcm", g_libSceAcm_modules, 1},
     {0x10c, -1, 0, 1, "libSceCesCs", g_libSceCesCs_modules, 1},
     {0xa9, -1, 0, 1, "libSceMouse", g_libSceMouse_modules, 1},
     {0xce, -1, 0, 1, "libSceSystemGesture", g_libSceSystemGesture_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000084, -1, 0, 1, "libSceVenc", g_libSceVenc_modules, 4},
     {0xd4, -1, 0, 1, "libSceHmd", g_libSceHmd_modules, 1},
     {0x80000086, -1, 0, 1, "libSceAgcVsh", g_libSceAgcVsh_modules, 1},
     {0x80000087, -1, 0, 1, "libSceAgcVshDebug", g_libSceAgcVshDebug_modules, 1},
     {0x8000008a, -1, 0, 2, "libSceComposite", g_libSceComposite_modules, 1},
     {0x8000008b, -1, 0, 1, "libSceCompositeExt", g_libSceCompositeExt_modules, 1},
     {0x80000090, -1, 0, 1, "libSceNgs2", g_libSceNgs2_modules, 2},
     {0x80000091, -1, 0, 2, "libSceVcodec", g_libSceVcodec_modules, 1},
     {0x8000003b, -1, 0, 2, "libSceSulphaDrv", g_libSceSulphaDrv_modules, 1},
     {0x9f, -1, 0, 9, "libSceSulpha", g_libSceSulpha_modules, 2},
     {0x80000093, -1, 0, 1, "libSceAgcResourceRegistration",
      g_libSceAgcResourceRegistration_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000098, -1, 0, 4096, "libScePosixForWebKit", g_libScePosixForWebKit_modules, 1},
     {0xe7, -1, 0, 1, "libSceJson2", g_libSceJson2_modules, 1},
     {0x11b, -1, 0, 9, "libSceFrontPanelDisplay", g_libSceFrontPanelDisplay_modules, 1},
     {0x80000099, -1, 0, 2, "libSceVoiceCommand", g_libSceVoiceCommand_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x800000a2, -1, 0, 1, "libSceTEEClient", g_libSceTEEClient_modules, 1},
     {0x120, -1, 0, 1, "libSceAudioPropagation", g_libSceAudioPropagation_modules, 1},
     {0xfb, -1, 0, 1, "libSceBluetoothHid", g_libSceBluetoothHid_modules, 1},
     {0x800000af, -1, 0, 1, "libSceVdecSvp9.native", g_libSceVdecSvp9_native_modules, 1},
     {0x8000001a, -1, 0, 1, "libSceCamera", g_libSceCamera_modules, 3},
     {0x38, -1, 0, 4, "libSceFace", g_libSceFace_modules, 1},
     {0xd8, -1, 0, 4, "libSceFaceTracker", g_libSceFaceTracker_modules, 2},
     {0x128, -1, 0, 1, "libSceDepth2", g_libSceDepth2_modules, 1},
     {0x129, -1, 0, 1, "libSceCamera", g_libSceCamera_2_modules, 3},
     {0x12a, -1, 0, 1, "libSceHmd2", g_libSceHmd2_modules, 1},
     {0x12b, -1, 0, 1, "libSceVrTracker2", g_libSceVrTracker2_modules, 1},
     {0x12c, -1, 0, 4, "libScePfs", g_libScePfs_modules, 1},
     {0x800000b8, -1, 0, 1, "libSceLibreSsl3", g_libSceLibreSsl3_modules, 2},
     {0x80000065, -1, 0, 1, "libSceLibreSsl", g_libSceLibreSsl_modules, 2},
     {0x80000017, -1, 0, 1, "libSceHidControl", g_libSceHidControl_modules, 1},
     {0x80000066, -1, 0, 2, "libSceFsInternalForVsh", g_libSceFsInternalForVsh_modules, 1},
     {0xb7, -1, 0, 1, "libSceUsbd", g_libSceUsbd_modules, 1},
     {0x80000012, -1, 0, 2, "libSceVisionManager", g_libSceVisionManager_modules, 1},
     {0x17, -1, 0, 1, "libSceXml", g_libSceXml_modules, 1},
     {0x19, -1, 0, 1, "libSceNpUtility", g_libSceNpUtility_modules, 8},
     {0x1c, -1, 0, 1, "libSceNpMatching2", g_libSceNpMatching2_modules, 7},
     {0x1e, -1, 0, 1, "libSceNpScoreRanking", g_libSceNpScoreRanking_modules, 53},
     {0x21, -1, 0, 1, "libSceRudp", g_libSceRudp_modules, 1},
     {0x2c, -1, 0, 1, "libSceNpTus", g_libSceNpTus_modules, 53},
     {0x81, -1, 0, 1, "libSceGameLiveStreaming", g_libSceGameLiveStreaming_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x83, -1, 0, 1, "libScePlayGo", g_libScePlayGo_modules, 1},
     {0x85, -1, 0, 1, "libSceVideoRecording.native", g_libSceVideoRecording_native_modules, 4},
     {0x95, -1, 0, 1, "libSceIme", g_libSceIme_modules, 2},
     {0x96, -1, 0, 1, "libSceImeDialog", g_libSceImeDialog_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x9c, -1, 0, 1, "libSceScreenShot", g_libSceScreenShot_modules, 3},
     {0x9d, -1, 0, 1, "libSceNpAuth", g_libSceNpAuth_modules, 3},
     {0x80000007, -1, 0, 4096, "libSceCdlgUtilServer", g_libSceCdlgUtilServer_modules, 2},
     {0xa0, -1, 0, 1, "libSceSaveDataDialog.native", g_libSceSaveDataDialog_native_modules, 4},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xa4, -1, 0, 1, "libSceMsgDialog.native", g_libSceMsgDialog_native_modules, 1},
     {0xa6, -1, 0, 1, "libSceContentExport", g_libSceContentExport_modules, 1},
     {0x80000014, -1, 0, 1, "libSceAppInstUtil", g_libSceAppInstUtil_modules, 1},
     {0xa8, -1, 0, 1, "libSceNpCommerce", g_libSceNpCommerce_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xab, -1, 0, 1, "libSceWebBrowserDialog", g_libSceWebBrowserDialog_modules, 1},
     {0xac, -1, 0, 1, "libSceErrorDialog", g_libSceErrorDialog_modules, 1},
     {0xad, -1, 0, 1, "libSceNpTrophy", g_libSceNpTrophy_modules, 1},
     {0xae, -1, 0, 1, "libSceVideoCoreInterface", g_libSceVideoCoreInterface_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x8000001b, -1, 0, 1, "libSceNpSns", g_libSceNpSns_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xb4, -1, 0, 1, "libSceAppContent", g_libSceAppContent_modules, 1},
     {0x80000027, -1, 0, 2, "libSceMarlin", g_libSceMarlin_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xb6, -1, 0, 1, "libSceRemoteplay", g_libSceRemoteplay_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xb9, -1, 0, 1, "libSceNpEulaDialog", g_libSceNpEulaDialog_modules, 1},
     {0x8000002a, -1, 0, 1, "libSceBgft", g_libSceBgft_modules, 1},
     {0xc1, -1, 0, 1, "libSceBemp2sys", g_libSceBemp2sys_modules, 1},
     {0xc2, -1, 0, 1, "libSceBeisobmf", g_libSceBeisobmf_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xc4, -1, 0, 1, "libSceVideoNativeExtEssential", g_libSceVideoNativeExtEssential_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000030, -1, 0, 4096, "libScePsm", g_libScePsm_modules, 1},
     {0xc6, -1, 0, 1, "libSceDtcpIp", g_libSceDtcpIp_modules, 1},
     {0x80000031, -1, 0, 4096, "libSceKbEmulate", g_libSceKbEmulate_modules, 1},
     {0x80000032, -1, 0, 2, "libSceAppChecker", g_libSceAppChecker_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xc7, -1, 0, 1, "libSceContentSearch", g_libSceContentSearch_modules, 1},
     {0xc8, -1, 0, 1, "libSceShareUtility", g_libSceShareUtility_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xcc, -1, 0, 1, "libSceGameUpdate", g_libSceGameUpdate_modules, 2},
     {0xcd, -1, 0, 1, "libSceAutoMounterClient", g_libSceAutoMounterClient_modules, 2},
     {0x80000037, -1, 0, 1, "libSceVshctl", g_libSceVshctl_modules, 1},
     {0xd2, -1, 0, 1, "libSceConvertKeycode", g_libSceConvertKeycode_modules, 1},
     {0xd3, -1, 0, 1, "libSceSharePlay", g_libSceSharePlay_modules, 1},
     {0xd5, -1, 0, 1, "libSceUsbStorage", g_libSceUsbStorage_modules, 2},
     {0xd6, -1, 0, 1, "libSceUsbStorageDialog", g_libSceUsbStorageDialog_modules, 1},
     {0xda, -1, 0, 1, "libSceNpSnsYouTubeDialog", g_libSceNpSnsYouTubeDialog_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x8000003f, -1, 0, 4096, "libSceBackupRestoreUtil", g_libSceBackupRestoreUtil_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xde, -1, 0, 1, "libSceSpSysCallWrapper", g_libSceSpSysCallWrapper_modules, 3},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xe2, -1, 0, 1, "libSceLoginDialog", g_libSceLoginDialog_modules, 2},
     {0xe3, -1, 0, 1, "libSceLoginService", g_libSceLoginService_modules, 2},
     {0xe4, -1, 0, 1, "libSceSigninDialog", g_libSceSigninDialog_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xe9, -1, 0, 1, "libSceWkFontConfig", g_libSceWkFontConfig_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000045, -1, 0, 2, "libSceLoginMgrServer", g_libSceLoginMgrServer_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000046, -1, 0, 1, "libSceVideoOutSecondary", g_libSceVideoOutSecondary_modules, 10},
     {0xee, -1, 0, 1, "libSceContentDelete", g_libSceContentDelete_modules, 1},
     {0xef, -1, 0, 1, "libSceImeBackend", g_libSceImeBackend_modules, 1},
     {0xf0, -1, 0, 1, "libSceNetCtlApDialog", g_libSceNetCtlApDialog_modules, 1},
     {0xf1, -1, 0, 1, "libScePlayGoDialog", g_libScePlayGoDialog_modules, 1},
     {0x800000ae, -1, 0, 1, "libSceSocialScreen", g_libSceSocialScreen_modules, 11},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xfa, -1, 0, 1, "libSceSystemLogger", g_libSceSystemLogger_modules, 2},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0xff, -1, 0, 1, "libSceShareFactoryUtil", g_libSceShareFactoryUtil_modules, 1},
     {0x80000057, -1, 0, 4096, "libSceDataTransfer", g_libSceDataTransfer_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000058, -1, 0, 1, "libSceAbstractStorage", g_libSceAbstractStorage_modules, 1},
     {0x80000059, -1, 0, 1, "libSceImageUtil", g_libSceImageUtil_modules, 1},
     {0x8000005a, -1, 0, 1, "libSceMetadataReaderWriter", g_libSceMetadataReaderWriter_modules, 1},
     {0x8000005b, -1, 0, 1, "libSceJpegParser", g_libSceJpegParser_modules, 1},
     {0x8000005c, -1, 0, 1, "libSceGvMp4Parser", g_libSceGvMp4Parser_modules, 1},
     {0x8000005d, -1, 0, 1, "libScePngParser", g_libScePngParser_modules, 1},
     {0x8000005e, -1, 0, 1, "libSceGifParser", g_libSceGifParser_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x8000005f, -1, 0, 1, "libSceAbstractLocal", g_libSceAbstractLocal_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000061, -1, 0, 1, "libSceAbstractYoutube", g_libSceAbstractYoutube_modules, 1},
     {0x80000062, -1, 0, 1, "libSceAbstractTwitter", g_libSceAbstractTwitter_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x105, -1, 0, 1, "libSceNpUniversalDataSystem", g_libSceNpUniversalDataSystem_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x8000006f, -1, 0, 4096, "libSceJitBridge", g_libSceJitBridge_modules, 4},
     {0x80000070, -1, 0, 4096, "libSceJscCompiler", g_libSceJscCompiler_modules, 1},
     {0x80000071, -1, 0, 4096, "libSceOrbisCompat", g_libSceOrbisCompat_modules, 23},
     {0x80000072, -1, 0, 4096, "libSceWeb", g_libSceWeb_modules, 6},
     {0x80000073, -1, 0, 4096, "libSceWebKit2", g_libSceWebKit2_modules, 25},
     {0x80000074, -1, 0, 4096, "libSceWebKit2Secure", g_libSceWebKit2Secure_modules, 29},
     {0x0, -1, 0, 4096, "libScePrecompiledShaders", g_libScePrecompiledShaders_modules, 1},
     {0x80000076, -1, 0, 1, "libSceRnpsAppMgr", g_libSceRnpsAppMgr_modules, 1},
     {0x80000077, -1, 0, 4096, "libSceAsyncStorageInternal", g_libSceAsyncStorageInternal_modules,
      1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000079, -1, 0, 4096, "libSceNKWeb", g_libSceNKWeb_modules, 1},
     {0x8000007a, -1, 0, 4096, "libSceNKWebKit", g_libSceNKWebKit_modules, 3},
     {0x0, -1, 0, 4096, "libSceNKWebKitRequirements", g_libSceNKWebKitRequirements_modules, 1},
     {0x8000007c, -1, 0, 1, "libSceVnaInternal", g_libSceVnaInternal_modules, 1},
     {0x8000007d, -1, 0, 1, "libSceVnaWebsocket", g_libSceVnaWebsocket_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x80000085, -1, 0, 1, "libSceAvcap2", g_libSceAvcap2_modules, 2},
     {0x80000088, -1, 0, 4096, "libSceSystemLogger2NativeQueueClient",
      g_libSceSystemLogger2NativeQueueClient_modules, 2},
     {0x80000089, -1, 0, 4096, "libSceSystemLogger2Delivery", g_libSceSystemLogger2Delivery_modules,
      13},
     {0x10d, -1, 0, 1, "libScePlayerInvitationDialog", g_libScePlayerInvitationDialog_modules, 1},
     {0x10e, -1, 0, 1, "libScePlayerSelectionDialog", g_libScePlayerSelectionDialog_modules, 1},
     {0x10f, -1, 0, 1, "libSceShare.native", g_libSceShare_native_modules, 1},
     {0x8000008e, -1, 0, 2, "libSceShareInternal.native", g_libSceShareInternal_native_modules, 1},
     {0x110, -1, 0, 1, "libSceNpTrophy2", g_libSceNpTrophy2_modules, 1},
     {0x111, -1, 0, 4096, "libSceVideoStreamingEngine", g_libSceVideoStreamingEngine_modules, 55},
     {0xa5, -1, 0, 1, "libSceAvPlayer.native", g_libSceAvPlayer_native_modules, 6},
     {0x112, -1, 0, 1, "libSceNpSessionSignaling", g_libSceNpSessionSignaling_modules, 171},
     {0x113, -1, 0, 1, "libSceNpEntitlementAccess", g_libSceNpEntitlementAccess_modules, 1},
     {0x80000092, -1, 0, 1, "libSceResourceArbitrator", g_libSceResourceArbitrator_modules, 1},
     {0x114, -1, 0, 1, "libSceVoiceChat", g_libSceVoiceChat_modules, 37},
     {0x115, -1, 0, 4, "libSceNpCppWebApi", g_libSceNpCppWebApi_modules, 90},
     {0x80000095, -1, 0, 1, "libSceMediaFrameworkInterface",
      g_libSceMediaFrameworkInterface_modules, 2},
     {0x117, -1, 0, 1, "libSceMediaAppSharedStorage", g_libSceMediaAppSharedStorage_modules, 2},
     {0x80000097, -1, 0, 4096, "libSceSystemTts", g_libSceSystemTts_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x11c, -1, 0, 1, "libSceNpTextToSpeech", g_libSceNpTextToSpeech_modules, 1},
     {0x11d, -1, 0, 1, "libSceNpSpeechToText", g_libSceNpSpeechToText_modules, 1},
     {0x8000009a, -1, 0, 2, "libSceNpRemotePlaySessionSignaling",
      g_libSceNpRemotePlaySessionSignaling_modules, 172},
     {0x123, -1, 0, 1, "libSceMusicCoreInterface", g_libSceMusicCoreInterface_modules, 1},
     {0x8000009e, -1, 0, 1, "libSceJemspace", g_libSceJemspace_modules, 1},
     {0x8000009f, -1, 0, 1, "libSceSystemLogger2Game", g_libSceSystemLogger2Game_modules, 3},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x11e, -1, 0, 1, "libSceVideoArbitration", g_libSceVideoArbitration_modules, 1},
     {0x11f, -1, 0, 1, "libScePlayReady4", g_libScePlayReady4_modules, 1},
     {0x800000a3, -1, 0, 4096, "libSceBgsStorage", g_libSceBgsStorage_modules, 2},
     {0x121, -1, 0, 1, "libSceCustomMusicSysCallWrapper", g_libSceCustomMusicSysCallWrapper_modules,
      1},
     {0x122, -1, 0, 1, "libSceCustomMusicAudioOut", g_libSceCustomMusicAudioOut_modules, 1},
     {0x800000a4, -1, 0, 1, "libSceWebmParserMdrw", g_libSceWebmParserMdrw_modules, 1},
     {0x800000a6, -1, 0, 1, "libSceIdu", g_libSceIdu_modules, 1},
     {0x124, -1, 0, 1, "libSceConnectAccountDialog", g_libSceConnectAccountDialog_modules, 1},
     {0x800000a7, -1, 0, 2, "libSceAppDbShellCoreClient", g_libSceAppDbShellCoreClient_modules, 1},
     {0x800000a8, -1, 0, 4096, "libSceIcu", g_libSceIcu_modules, 1},
     {0x800000a9, -1, 0, 4096, "libSceGLSlimVSH", g_libSceGLSlimVSH_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x800000ac, -1, 0, 4096, "libcairo", g_libcairo_modules, 11},
     {0x0, -1, 0, 4096, "libfontconfig", g_libfontconfig_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x125, -1, 0, 1, "libSceTextToSpeech2", g_libSceTextToSpeech2_modules, 5},
     {0x800000ad, -1, 0, 4096, "libSceContentListController", g_libSceContentListController_modules,
      1},
     {0x800000b0, -1, 0, 4096, "libSceJsc", g_libSceJsc_modules, 3},
     {0x800000b1, -1, 0, 4096, "libcurl", g_libcurl_modules, 2},
     {0x126, -1, 0, 1, "libSceCdlgG2P", g_libSceCdlgG2P_modules, 1},
     {0x127, -1, 0, 1, "libSceCdlgPlayerReview", g_libSceCdlgPlayerReview_modules, 1},
     {0x800000b2, -1, 0, 1, "libSceVideoStreamingEngine_sys",
      g_libSceVideoStreamingEngine_sys_modules, 54},
     {0x800000b3, -1, 0, 1, "libSceSystemLogger2", g_libSceSystemLogger2_modules, 5},
     {0x800000b4, -1, 0, 1, "libSceJxr", g_libSceJxr_modules, 1},
     {0x800000b5, -1, 0, 1, "libSceJxrParser", g_libSceJxrParser_modules, 1},
     {0x800000b6, -1, 0, 1, "libSceMediaFrameworkUtil", g_libSceMediaFrameworkUtil_modules, 2},
     {0x11a, -1, 0, 1, "libSceNpPartner001", g_libSceNpPartner001_modules, 1},
     {0x116, -1, 0, 1, "libSceHubAppUtil", g_libSceHubAppUtil_modules, 1},
     {0x12d, -1, 0, 1, "libSceMusicFrameworkInterface", g_libSceMusicFrameworkInterface_modules, 4},
     {0x800000b9, -1, 0, 2, "libSceRemotePlayClientIpc", g_libSceRemotePlayClientIpc_modules, 1},
     {0x12e, -1, 0, 1, "libSceEsvm", g_libSceEsvm_modules, 3},
     {0x800000ba, -1, 0, 1, "libSceEsvmEngine", g_libSceEsvmEngine_modules, 23},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x800000bc, -1, 0, 1, "libSceAvcap2mvr", g_libSceAvcap2mvr_modules, 1},
     {0x800000be, -1, 0, 1, "libSceAppDbShellCoreClientForSystemService",
      g_libSceAppDbShellCoreClientForSystemService_modules, 1},
     {0xd0, -1, 0, 1, "libSceVdecwrap", g_libSceVdecwrap_modules, 2},
     {0x12f, -1, 0, 1, "libSceFontGs.native", g_libSceFontGs_native_modules, 1},
     {0x800000bf, -1, 0, 1, "libwvoec", g_libwvoec_modules, 1},
     {0x130, -1, 0, 1, "libSceVrSetupDialog", g_libSceVrSetupDialog_modules, 1},
     {0x0, -1, 0, 0, nullptr, nullptr, 0},
     {0x132, -1, 0, 1, "libSceProprietaryVoiceChatHelper.native",
      g_libSceProprietaryVoiceChatHelper_native_modules, 3},
     {0x133, -1, 0, 1, "libSceCustomMusicDummy", g_libSceCustomMusicDummy_modules, 1},
     {0x800000c0, -1, 0, 4096, "libSceGLSlimClientVSH", g_libSceGLSlimClientVSH_modules, 1},
     {0x800000c1, -1, 0, 4096, "libSceGLSlimServerVSH", g_libSceGLSlimServerVSH_modules, 1},
     {0x800000c3, -1, 0, 4096, "libSceRnpsBundle", g_libSceRnpsBundle_modules, 1},
     {0x134, -1, 0, 1, "libSceVsePlugin", g_libSceVsePlugin_modules, 6},
     {0x800000c4, -1, 0, 4096, "libSceJsi", g_libSceJsi_modules, 1},
     {0x800000c5, -1, 0, 2, "libScePlayAreaEditor", g_libScePlayAreaEditor_modules, 1},
     {0x800000c6, -1, 0, 1, "libSceCloudMessaging", g_libSceCloudMessaging_modules, 1},
     {0x800000c7, -1, 0, 1, "libSceVrTracker2", g_libSceVrTracker2_2_modules, 1},
     {0x800000c8, -1, 0, 4096, "libSceNetworkProfiler", g_libSceNetworkProfiler_modules, 1},
     {0x135, -1, 0, 4, "libSceFontGsm", g_libSceFontGsm_modules, 1},
     {0x136, -1, 0, 1, "libSceFlexContent", g_libSceFlexContent_modules, 1},
     {0x800000cb, -1, 0, 4096, "libhermes", g_libhermes_modules, 1},
     {0x800000cc, -1, 0, 1, "libSceUgcServiceS3", g_libSceUgcServiceS3_modules, 122},
     {0x800000cd, -1, 0, 2, "libSceNpIga", g_libSceNpIga_modules, 1},
     {0x800000ce, -1, 0, 4096, "libSceVshJpeg", g_libSceVshJpeg_modules, 1},
     {0x800000cf, -1, 0, 4096, "libSceVshPng", g_libSceVshPng_modules, 1},
     {0x800000d0, -1, 0, 4096, "libSceVshWebP", g_libSceVshWebP_modules, 1},
     {0x800000d3, -1, 0, 4096, "libScePubSubClientShared", g_libScePubSubClientShared_modules, 1},
     {0x800000d6, -1, 0, 2, "libSceMat2Enc", g_libSceMat2Enc_modules, 1},
     {0x800000d8, -1, 0, 1, "libSceUgcBgUploaderClient", g_libSceUgcBgUploaderClient_modules, 1},
     {0x800000d9, -1, 0, 1, "libSceCffMgr", g_libSceCffMgr_modules, 1},
     {0x138, -1, 0, 1, "libSceNpPartnerSubscription", g_libSceNpPartnerSubscription_modules, 1},
     {0x137, -1, 0, 1, "libScePsml", g_libScePsml_modules, 1},
     {0x800000d1, -1, 0, 1, "libScePsml", g_libScePsml_2_modules, 1},
     {0x800000d2, -1, 0, 1, "libScePsml_debug", g_libScePsml_debug_modules, 1},
     {0x800000d4, -1, 0, 2, "libSceSisrSys", g_libSceSisrSys_modules, 1},
     {0x800000d7, -1, 0, 2, "libScePsmlBcSisr", g_libScePsmlBcSisr_modules, 1},
     {0x139, -1, 0, 1, "libSceNpAuthAuthorizedAppDialog", g_libSceNpAuthAuthorizedAppDialog_modules,
      1},
     {0x800000da, -1, 0, 4096, "libCFWML", g_libCFWML_modules, 1},
     {0x13a, -1, 0, 1, "libSceVrHand", g_libSceVrHand_modules, 1},
     {0x800000db, -1, 0, 4096, "libSceVshBrotli", g_libSceVshBrotli_modules, 1},
     {0x800000dc, -1, 0, 4096, "libSceVshFreeType", g_libSceVshFreeType_modules, 3},
     {0x800000dd, -1, 0, 4096, "libSceVshHarfBuzz", g_libSceVshHarfBuzz_modules, 5},
     {0x13b, -1, 0, 1, "libScePlayReady4L", g_libScePlayReady4L_modules, 1},
     {0x13c, -1, 0, 1, "libSceCdlgAdIdClient", g_libSceCdlgAdIdClient_modules, 1},
     {0x800000de, -1, 0, 1, "libSceVideoStreamingEngineAudioOnly",
      g_libSceVideoStreamingEngineAudioOnly_modules, 54},
     {0x13d, -1, 0, 1, "libSceNpSessionSignalingCrossplay",
      g_libSceNpSessionSignalingCrossplay_modules, 4},
     {0x0, -1, 0, 1, "libSceTtsEngine", g_libSceTtsEngine_modules, 1},
     {0x800000e0, -1, 0, 2, "libSceAudiodecCpuOpus", g_libSceAudiodecCpuOpus_modules, 1},
     {0x800000e1, -1, 0, 1, "libSceWebTransport", g_libSceWebTransport_modules, 1},
     {0x800000e2, -1, 0, 2, "libSceWtIpcClient", g_libSceWtIpcClient_modules, 2}});

} // namespace Libraries::SysModule
