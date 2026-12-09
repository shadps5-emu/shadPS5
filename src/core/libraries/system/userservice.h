// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-09  From shadPS4's userservice. Functions use PS5_SYSV_ABI, and only the ones
//               libSceUserService has. Initialize2 takes its priority and affinity; the
//               priorities are the kernel's. Reset, for a game that ends.
//   2026-12-10  As libSceUserService has them: USER_ID_EVERYONE, the age level, intensity and
//               game preset values, the GamePresets struct, and GetUserNumber, GetGamePresets,
//               GetAgeLevel and the accessibility getters taking a user and an out value.
//               IsLoggedIn takes a user.
//   2026-12-10  The range of a user's ID, 0x10000000 to 0x3FFFFFFF, and IsValidUserId.

#pragma once

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::UserService {

// Maximum number of users that can be logged in at once
constexpr int PROSPERO_USER_SERVICE_MAX_LOGIN_USERS = 4;
// Maximum number of users that can be registered in the system
constexpr int PROSPERO_USER_SERVICE_MAX_REGISTER_USERS = 16;
// Maximum user name length
constexpr int PROSPERO_USER_SERVICE_MAX_USER_NAME_LENGTH = 16;

constexpr int PROSPERO_USER_SERVICE_USER_ID_SYSTEM = 0xFF;
constexpr int PROSPERO_USER_SERVICE_USER_ID_EVERYONE = 0xFE;
constexpr int PROSPERO_USER_SERVICE_USER_ID_INVALID = -1;

// The range of a user's ID, which the system libraries check
constexpr s32 PROSPERO_USER_SERVICE_USER_ID_FIRST = 0x10000000;
constexpr s32 PROSPERO_USER_SERVICE_USER_ID_LAST = 0x3FFFFFFF;

// Whether user_id is a user's ID. With allow_global, also the IDs some functions take for no
// particular user: 0, SYSTEM, EVERYONE and INVALID.
constexpr bool IsValidUserId(s32 user_id, bool allow_global = false) {
    if (user_id >= PROSPERO_USER_SERVICE_USER_ID_FIRST &&
        user_id <= PROSPERO_USER_SERVICE_USER_ID_LAST) {
        return true;
    }
    return allow_global && (user_id == 0 || user_id == PROSPERO_USER_SERVICE_USER_ID_SYSTEM ||
                            user_id == PROSPERO_USER_SERVICE_USER_ID_EVERYONE ||
                            user_id == PROSPERO_USER_SERVICE_USER_ID_INVALID);
}

// An age level with no restriction
constexpr u32 PROSPERO_USER_SERVICE_AGE_LEVEL_ANY = 0xFFFFFFFF;

// The intensities the vibration and trigger effect settings give
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_OFF = 0;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_STRONG = 1;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_MEDIUM = 2;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_WEAK = 3;

// A game preset the user hasn't set
constexpr u32 PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET = 0;

using ProsperoUserServiceUserId = s32;

struct ProsperoUserServiceGamePresets {
    std::size_t thisSize;
    u32 difficulty;
    u32 priority;
    u32 invert_flags[4];
    u32 display_subtitles;
    u32 audio_language;
    u32 joinable_user_type;
    u32 invitable_user_type;
};
static_assert(sizeof(ProsperoUserServiceGamePresets) == 48);

struct ProsperoUserServiceInitializeParams {
    s32 priority;
};

struct ProsperoUserServiceLoginUserIdList {
    int user_id[PROSPERO_USER_SERVICE_MAX_LOGIN_USERS];
};

struct ProsperoUserServiceRegisteredUserIdList {
    ProsperoUserServiceUserId userId[PROSPERO_USER_SERVICE_MAX_REGISTER_USERS];
};

enum class ProsperoUserServiceUserColor {
    Blue = 0,
    Red = 1,
    Green = 2,
    Pink = 3,
};

enum class ProsperoUserServiceEventType {
    Login = 0,  // Login event
    Logout = 1, // Logout event
};

struct ProsperoUserServiceEvent {
    ProsperoUserServiceEventType event;
    ProsperoUserServiceUserId userId;
};

using ProsperoUserServiceEventCallback =
    PS5_SYSV_ABI void (*)(const ProsperoUserServiceEvent* event, void* userdata);

void AddUserServiceEvent(const ProsperoUserServiceEvent e);
/// Terminates the service, as a game that ends leaves it.
void Reset();

int PS5_SYSV_ABI sceUserServiceInitializeForShellCore();
int PS5_SYSV_ABI sceUserServiceTerminateForShellCore();
int PS5_SYSV_ABI sceUserServiceDestroyUser();
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityChatTranscription(s32 user_id, s32* value);
int PS5_SYSV_ABI sceUserServiceGetAccessibilityKeyremapData();
int PS5_SYSV_ABI sceUserServiceGetAccessibilityKeyremapEnable();
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityPressAndHoldDelay(s32 user_id, s32* value);
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityTriggerEffect(s32 user_id, s32* value);
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityVibration(s32 user_id, s32* value);
int PS5_SYSV_ABI sceUserServiceGetAccessibilityZoom();
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityZoomEnabled(s32 user_id, s32* value);
s32 PS5_SYSV_ABI sceUserServiceGetAccessibilityZoomFollowFocus(s32 user_id, s32* value);
int PS5_SYSV_ABI sceUserServiceGetAccountRemarks();
s32 PS5_SYSV_ABI sceUserServiceGetAgeLevel(s32 user_id, u32* age_level);
int PS5_SYSV_ABI sceUserServiceGetAgeVerified();
int PS5_SYSV_ABI sceUserServiceGetAppearOfflineSetting();
int PS5_SYSV_ABI sceUserServiceGetAppSortOrder();
int PS5_SYSV_ABI sceUserServiceGetAutoLoginEnabled();
int PS5_SYSV_ABI sceUserServiceGetCreatedVersion();
int PS5_SYSV_ABI sceUserServiceGetCurrentUserGroupIndex();
int PS5_SYSV_ABI sceUserServiceGetDefaultNewUserGroupName();
int PS5_SYSV_ABI sceUserServiceGetDeletedUserInfo();
int PS5_SYSV_ABI sceUserServiceGetDiscPlayerFlag();
int PS5_SYSV_ABI sceUserServiceGetEvent(ProsperoUserServiceEvent* event);
int PS5_SYSV_ABI sceUserServiceGetEventCalendarType();
int PS5_SYSV_ABI sceUserServiceGetEventFilterTeamEvent();
int PS5_SYSV_ABI sceUserServiceGetEventSortEvent();
int PS5_SYSV_ABI sceUserServiceGetEventSortTitle();
int PS5_SYSV_ABI sceUserServiceGetEventUiFlag();
int PS5_SYSV_ABI sceUserServiceGetEventVsh();
int PS5_SYSV_ABI sceUserServiceGetFaceRecognitionDeleteCount();
int PS5_SYSV_ABI sceUserServiceGetFaceRecognitionRegisterCount();
int PS5_SYSV_ABI sceUserServiceGetForegroundUser();
int PS5_SYSV_ABI sceUserServiceGetFriendCustomListLastFocus();
int PS5_SYSV_ABI sceUserServiceGetFriendFlag();
s32 PS5_SYSV_ABI sceUserServiceGetGamePresets(s32 user_id, ProsperoUserServiceGamePresets* presets);
int PS5_SYSV_ABI sceUserServiceGetGlsAccessTokenNiconicoLive();
int PS5_SYSV_ABI sceUserServiceGetGlsAccessTokenTwitch();
int PS5_SYSV_ABI sceUserServiceGetGlsAccessTokenUstream();
int PS5_SYSV_ABI sceUserServiceGetGlsAnonymousUserId();
int PS5_SYSV_ABI sceUserServiceGetGlsBcTags();
int PS5_SYSV_ABI sceUserServiceGetGlsBcTitle();
int PS5_SYSV_ABI sceUserServiceGetGlsBroadcastChannel();
int PS5_SYSV_ABI sceUserServiceGetGlsBroadcastersComment();
int PS5_SYSV_ABI sceUserServiceGetGlsBroadcastersCommentColor();
int PS5_SYSV_ABI sceUserServiceGetGlsBroadcastService();
int PS5_SYSV_ABI sceUserServiceGetGlsBroadcastUiLayout();
int PS5_SYSV_ABI sceUserServiceGetGlsCamCrop();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraBgFilter();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraBrightness();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraChromaKeyLevel();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraContrast();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraDepthLevel();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraEdgeLevel();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraEffect();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraEliminationLevel();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraPosition();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraReflection();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraSize();
int PS5_SYSV_ABI sceUserServiceGetGlsCameraTransparency();
int PS5_SYSV_ABI sceUserServiceGetGlsCommunityId();
int PS5_SYSV_ABI sceUserServiceGetGlsFloatingMessage();
int PS5_SYSV_ABI sceUserServiceGetGlsHintFlag();
int PS5_SYSV_ABI sceUserServiceGetGlsInitSpectating();
int PS5_SYSV_ABI sceUserServiceGetGlsIsCameraHidden();
int PS5_SYSV_ABI sceUserServiceGetGlsIsFacebookEnabled();
int PS5_SYSV_ABI sceUserServiceGetGlsIsMuteEnabled();
int PS5_SYSV_ABI sceUserServiceGetGlsIsRecDisabled();
int PS5_SYSV_ABI sceUserServiceGetGlsIsRecievedMessageHidden();
int PS5_SYSV_ABI sceUserServiceGetGlsIsTwitterEnabled();
int PS5_SYSV_ABI sceUserServiceGetGlsLanguageFilter();
int PS5_SYSV_ABI sceUserServiceGetGlsLfpsSortOrder();
int PS5_SYSV_ABI sceUserServiceGetGlsLiveQuality();
int PS5_SYSV_ABI sceUserServiceGetGlsLiveQuality2();
int PS5_SYSV_ABI sceUserServiceGetGlsLiveQuality3();
int PS5_SYSV_ABI sceUserServiceGetGlsLiveQuality4();
int PS5_SYSV_ABI sceUserServiceGetGlsLiveQuality5();
int PS5_SYSV_ABI sceUserServiceGetGlsMessageFilterLevel();
int PS5_SYSV_ABI sceUserServiceGetGlsTtsFlags();
int PS5_SYSV_ABI sceUserServiceGetGlsTtsPitch();
int PS5_SYSV_ABI sceUserServiceGetGlsTtsSpeed();
int PS5_SYSV_ABI sceUserServiceGetGlsTtsVolume();
int PS5_SYSV_ABI sceUserServiceGetHmuBrightness();
int PS5_SYSV_ABI sceUserServiceGetHmuZoom();
int PS5_SYSV_ABI sceUserServiceGetHoldAudioOutDevice();
int PS5_SYSV_ABI sceUserServiceGetHomeDirectory();
int PS5_SYSV_ABI sceUserServiceGetImeInputType();
int PS5_SYSV_ABI sceUserServiceGetImeLastUnit();
int PS5_SYSV_ABI sceUserServiceGetImePointerMode();
s32 PS5_SYSV_ABI sceUserServiceGetInitialUser(int* user_id);
int PS5_SYSV_ABI sceUserServiceGetIPDLeft();
int PS5_SYSV_ABI sceUserServiceGetIPDRight();
int PS5_SYSV_ABI sceUserServiceGetIsFakePlus();
int PS5_SYSV_ABI sceUserServiceGetIsQuickSignup();
int PS5_SYSV_ABI sceUserServiceGetIsRemotePlayAllowed();
int PS5_SYSV_ABI sceUserServiceGetJapaneseInputType();
int PS5_SYSV_ABI sceUserServiceGetKeyboardType();
int PS5_SYSV_ABI sceUserServiceGetKeyRepeatSpeed();
int PS5_SYSV_ABI sceUserServiceGetKeyRepeatStartingTime();
int PS5_SYSV_ABI sceUserServiceGetKratosPrimaryUser();
int PS5_SYSV_ABI sceUserServiceGetLastLoginOrder();
int PS5_SYSV_ABI sceUserServiceGetLightBarBaseBrightness();
int PS5_SYSV_ABI sceUserServiceGetLoginFlag();
s32 PS5_SYSV_ABI sceUserServiceGetLoginUserIdList(ProsperoUserServiceLoginUserIdList* userIdList);
int PS5_SYSV_ABI sceUserServiceGetMicLevel();
int PS5_SYSV_ABI sceUserServiceGetMouseHandType();
int PS5_SYSV_ABI sceUserServiceGetMousePointerSpeed();
int PS5_SYSV_ABI sceUserServiceGetNotificationBehavior();
int PS5_SYSV_ABI sceUserServiceGetNotificationSettings();
int PS5_SYSV_ABI sceUserServiceGetNpAccountId();
int PS5_SYSV_ABI sceUserServiceGetNpAccountUpgradeFlag();
int PS5_SYSV_ABI sceUserServiceGetNpAge();
int PS5_SYSV_ABI sceUserServiceGetNpAuthErrorFlag();
int PS5_SYSV_ABI sceUserServiceGetNpCountryCode();
int PS5_SYSV_ABI sceUserServiceGetNpDateOfBirth();
int PS5_SYSV_ABI sceUserServiceGetNpEnv();
int PS5_SYSV_ABI sceUserServiceGetNpLanguageCode();
int PS5_SYSV_ABI sceUserServiceGetNpLanguageCode2();
int PS5_SYSV_ABI sceUserServiceGetNpLoginId();
int PS5_SYSV_ABI sceUserServiceGetNpNpId();
int PS5_SYSV_ABI sceUserServiceGetNpOfflineAccountAdult();
int PS5_SYSV_ABI sceUserServiceGetNpOfflineAccountId();
int PS5_SYSV_ABI sceUserServiceGetNpOnlineId();
int PS5_SYSV_ABI sceUserServiceGetNpSubAccount();
int PS5_SYSV_ABI sceUserServiceGetPadSpeakerVolume();
int PS5_SYSV_ABI sceUserServiceGetParentalBdAge();
int PS5_SYSV_ABI sceUserServiceGetParentalBrowser();
int PS5_SYSV_ABI sceUserServiceGetParentalDvd();
int PS5_SYSV_ABI sceUserServiceGetParentalDvdRegion();
int PS5_SYSV_ABI sceUserServiceGetParentalGame();
int PS5_SYSV_ABI sceUserServiceGetParentalGameAgeLevel();
int PS5_SYSV_ABI sceUserServiceGetParentalMorpheus();
int PS5_SYSV_ABI sceUserServiceGetPartyMuteList();
int PS5_SYSV_ABI sceUserServiceGetPartyMuteListA();
int PS5_SYSV_ABI sceUserServiceGetPartySettingFlags();
int PS5_SYSV_ABI sceUserServiceGetPasscode();
int PS5_SYSV_ABI sceUserServiceGetPbtcAdditionalTime();
int PS5_SYSV_ABI sceUserServiceGetPbtcFlag();
int PS5_SYSV_ABI sceUserServiceGetPbtcFridayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcFridayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcFridayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcMode();
int PS5_SYSV_ABI sceUserServiceGetPbtcMondayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcMondayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcMondayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcPlayTime();
int PS5_SYSV_ABI sceUserServiceGetPbtcPlayTimeLastUpdated();
int PS5_SYSV_ABI sceUserServiceGetPbtcSaturdayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcSaturdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcSaturdayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcSundayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcSundayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcSundayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcThursdayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcThursdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcThursdayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcTuesdayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcTuesdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcTuesdayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPbtcTzOffset();
int PS5_SYSV_ABI sceUserServiceGetPbtcWednesdayDuration();
int PS5_SYSV_ABI sceUserServiceGetPbtcWednesdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceGetPbtcWednesdayHoursStart();
int PS5_SYSV_ABI sceUserServiceGetPlayTogetherFlags();
int PS5_SYSV_ABI sceUserServiceGetPsnPasswordForDebug();
int PS5_SYSV_ABI sceUserServiceGetRegisteredHomeUserIdList();
int PS5_SYSV_ABI sceUserServiceGetRegisteredUserIdList();
int PS5_SYSV_ABI sceUserServiceGetSaveDataAutoUpload();
int PS5_SYSV_ABI sceUserServiceGetSaveDataSort();
int PS5_SYSV_ABI sceUserServiceGetSaveDataTutorialFlag();
int PS5_SYSV_ABI sceUserServiceGetSecureHomeDirectory();
int PS5_SYSV_ABI sceUserServiceGetSharePlayFlags();
int PS5_SYSV_ABI sceUserServiceGetSharePlayFramerateHost();
int PS5_SYSV_ABI sceUserServiceGetSharePlayResolutionHost();
int PS5_SYSV_ABI sceUserServiceGetShareStatus();
int PS5_SYSV_ABI sceUserServiceGetShareStatus2();
int PS5_SYSV_ABI sceUserServiceGetSystemLoggerHashedAccountId();
int PS5_SYSV_ABI sceUserServiceGetSystemLoggerHashedAccountIdClockType();
int PS5_SYSV_ABI sceUserServiceGetSystemLoggerHashedAccountIdParam();
int PS5_SYSV_ABI sceUserServiceGetSystemLoggerHashedAccountIdTtl();
int PS5_SYSV_ABI sceUserServiceGetTeamShowAboutTeam();
int PS5_SYSV_ABI sceUserServiceGetTopMenuLimitItem();
int PS5_SYSV_ABI sceUserServiceGetTopMenuNotificationFlag();
int PS5_SYSV_ABI sceUserServiceGetTopMenuTutorialFlag();
int PS5_SYSV_ABI sceUserServiceGetTraditionalChineseInputType();
s32 PS5_SYSV_ABI sceUserServiceGetUserColor(int user_id, ProsperoUserServiceUserColor* color);
int PS5_SYSV_ABI sceUserServiceGetUserGroupName();
int PS5_SYSV_ABI sceUserServiceGetUserGroupNameList();
int PS5_SYSV_ABI sceUserServiceGetUserGroupNum();
s32 PS5_SYSV_ABI sceUserServiceGetUserName(int user_id, char* user_name, std::size_t size);
s32 PS5_SYSV_ABI sceUserServiceGetUserNumber(s32 user_id, s32* number);
int PS5_SYSV_ABI sceUserServiceGetUserStatus();
int PS5_SYSV_ABI sceUserServiceGetVibrationEnabled();
int PS5_SYSV_ABI sceUserServiceGetVoiceRecognitionLastUsedOsk();
int PS5_SYSV_ABI sceUserServiceGetVoiceRecognitionTutorialState();
int PS5_SYSV_ABI sceUserServiceGetVolumeForController();
int PS5_SYSV_ABI sceUserServiceGetVolumeForGenericUSB();
int PS5_SYSV_ABI sceUserServiceGetVolumeForMorpheusSidetone();
int PS5_SYSV_ABI sceUserServiceGetVolumeForSidetone();
s32 PS5_SYSV_ABI sceUserServiceInitialize(const ProsperoUserServiceInitializeParams* initParams);
s32 PS5_SYSV_ABI sceUserServiceInitialize2(s32 priority, u64 affinity);
int PS5_SYSV_ABI sceUserServiceIsGuestUser();
int PS5_SYSV_ABI sceUserServiceIsKratosPrimaryUser();
int PS5_SYSV_ABI sceUserServiceIsKratosUser();
s32 PS5_SYSV_ABI sceUserServiceIsLoggedIn(s32 user_id);
s32 PS5_SYSV_ABI sceUserServiceIsLoggedInWithoutLock(s32 user_id);
int PS5_SYSV_ABI sceUserServiceIsSharePlayClientUser();
int PS5_SYSV_ABI sceUserServiceIsUserStorageAccountBound();
int PS5_SYSV_ABI sceUserServiceLogin();
int PS5_SYSV_ABI sceUserServiceLogout();
int PS5_SYSV_ABI sceUserServiceRegisterEventCallback(ProsperoUserServiceEventCallback callback,
                                                     void* userdata);
int PS5_SYSV_ABI sceUserServiceSetAccessibilityKeyremapData();
int PS5_SYSV_ABI sceUserServiceSetAccessibilityKeyremapEnable();
int PS5_SYSV_ABI sceUserServiceSetAccessibilityZoom();
int PS5_SYSV_ABI sceUserServiceSetAccountRemarks();
int PS5_SYSV_ABI sceUserServiceSetAgeVerified();
int PS5_SYSV_ABI sceUserServiceSetAppearOfflineSetting();
int PS5_SYSV_ABI sceUserServiceSetAppSortOrder();
int PS5_SYSV_ABI sceUserServiceSetAutoLoginEnabled();
int PS5_SYSV_ABI sceUserServiceSetCreatedVersion();
int PS5_SYSV_ABI sceUserServiceSetDiscPlayerFlag();
int PS5_SYSV_ABI sceUserServiceSetEventCalendarType();
int PS5_SYSV_ABI sceUserServiceSetEventFilterTeamEvent();
int PS5_SYSV_ABI sceUserServiceSetEventSortEvent();
int PS5_SYSV_ABI sceUserServiceSetEventSortTitle();
int PS5_SYSV_ABI sceUserServiceSetEventUiFlag();
int PS5_SYSV_ABI sceUserServiceSetFaceRecognitionDeleteCount();
int PS5_SYSV_ABI sceUserServiceSetFaceRecognitionRegisterCount();
int PS5_SYSV_ABI sceUserServiceSetForegroundUser();
int PS5_SYSV_ABI sceUserServiceSetFriendCustomListLastFocus();
int PS5_SYSV_ABI sceUserServiceSetFriendFlag();
int PS5_SYSV_ABI sceUserServiceSetGlsAccessTokenNiconicoLive();
int PS5_SYSV_ABI sceUserServiceSetGlsAccessTokenTwitch();
int PS5_SYSV_ABI sceUserServiceSetGlsAccessTokenUstream();
int PS5_SYSV_ABI sceUserServiceSetGlsAnonymousUserId();
int PS5_SYSV_ABI sceUserServiceSetGlsBcTags();
int PS5_SYSV_ABI sceUserServiceSetGlsBcTitle();
int PS5_SYSV_ABI sceUserServiceSetGlsBroadcastChannel();
int PS5_SYSV_ABI sceUserServiceSetGlsBroadcastersComment();
int PS5_SYSV_ABI sceUserServiceSetGlsBroadcastersCommentColor();
int PS5_SYSV_ABI sceUserServiceSetGlsBroadcastService();
int PS5_SYSV_ABI sceUserServiceSetGlsBroadcastUiLayout();
int PS5_SYSV_ABI sceUserServiceSetGlsCamCrop();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraBgFilter();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraBrightness();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraChromaKeyLevel();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraContrast();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraDepthLevel();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraEdgeLevel();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraEffect();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraEliminationLevel();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraPosition();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraReflection();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraSize();
int PS5_SYSV_ABI sceUserServiceSetGlsCameraTransparency();
int PS5_SYSV_ABI sceUserServiceSetGlsCommunityId();
int PS5_SYSV_ABI sceUserServiceSetGlsFloatingMessage();
int PS5_SYSV_ABI sceUserServiceSetGlsHintFlag();
int PS5_SYSV_ABI sceUserServiceSetGlsInitSpectating();
int PS5_SYSV_ABI sceUserServiceSetGlsIsCameraHidden();
int PS5_SYSV_ABI sceUserServiceSetGlsIsFacebookEnabled();
int PS5_SYSV_ABI sceUserServiceSetGlsIsMuteEnabled();
int PS5_SYSV_ABI sceUserServiceSetGlsIsRecDisabled();
int PS5_SYSV_ABI sceUserServiceSetGlsIsRecievedMessageHidden();
int PS5_SYSV_ABI sceUserServiceSetGlsIsTwitterEnabled();
int PS5_SYSV_ABI sceUserServiceSetGlsLanguageFilter();
int PS5_SYSV_ABI sceUserServiceSetGlsLfpsSortOrder();
int PS5_SYSV_ABI sceUserServiceSetGlsLiveQuality();
int PS5_SYSV_ABI sceUserServiceSetGlsLiveQuality2();
int PS5_SYSV_ABI sceUserServiceSetGlsLiveQuality3();
int PS5_SYSV_ABI sceUserServiceSetGlsLiveQuality4();
int PS5_SYSV_ABI sceUserServiceSetGlsLiveQuality5();
int PS5_SYSV_ABI sceUserServiceSetGlsMessageFilterLevel();
int PS5_SYSV_ABI sceUserServiceSetGlsTtsFlags();
int PS5_SYSV_ABI sceUserServiceSetGlsTtsPitch();
int PS5_SYSV_ABI sceUserServiceSetGlsTtsSpeed();
int PS5_SYSV_ABI sceUserServiceSetGlsTtsVolume();
int PS5_SYSV_ABI sceUserServiceSetHmuBrightness();
int PS5_SYSV_ABI sceUserServiceSetHmuZoom();
int PS5_SYSV_ABI sceUserServiceSetHoldAudioOutDevice();
int PS5_SYSV_ABI sceUserServiceSetImeInputType();
int PS5_SYSV_ABI sceUserServiceSetImeLastUnit();
int PS5_SYSV_ABI sceUserServiceSetImePointerMode();
int PS5_SYSV_ABI sceUserServiceSetIPDLeft();
int PS5_SYSV_ABI sceUserServiceSetIPDRight();
int PS5_SYSV_ABI sceUserServiceSetIsFakePlus();
int PS5_SYSV_ABI sceUserServiceSetIsQuickSignup();
int PS5_SYSV_ABI sceUserServiceSetIsRemotePlayAllowed();
int PS5_SYSV_ABI sceUserServiceSetJapaneseInputType();
int PS5_SYSV_ABI sceUserServiceSetKeyboardType();
int PS5_SYSV_ABI sceUserServiceSetKeyRepeatSpeed();
int PS5_SYSV_ABI sceUserServiceSetKeyRepeatStartingTime();
int PS5_SYSV_ABI sceUserServiceSetLightBarBaseBrightness();
int PS5_SYSV_ABI sceUserServiceSetLoginFlag();
int PS5_SYSV_ABI sceUserServiceSetMicLevel();
int PS5_SYSV_ABI sceUserServiceSetMouseHandType();
int PS5_SYSV_ABI sceUserServiceSetMousePointerSpeed();
int PS5_SYSV_ABI sceUserServiceSetNotificationBehavior();
int PS5_SYSV_ABI sceUserServiceSetNotificationSettings();
int PS5_SYSV_ABI sceUserServiceSetNpAccountUpgradeFlag();
int PS5_SYSV_ABI sceUserServiceSetNpAge();
int PS5_SYSV_ABI sceUserServiceSetNpAuthErrorFlag();
int PS5_SYSV_ABI sceUserServiceSetNpCountryCode();
int PS5_SYSV_ABI sceUserServiceSetNpDateOfBirth();
int PS5_SYSV_ABI sceUserServiceSetNpEnv();
int PS5_SYSV_ABI sceUserServiceSetNpLanguageCode();
int PS5_SYSV_ABI sceUserServiceSetNpLanguageCode2();
int PS5_SYSV_ABI sceUserServiceSetNpLoginId();
int PS5_SYSV_ABI sceUserServiceSetNpNpId();
int PS5_SYSV_ABI sceUserServiceSetNpOfflineAccountAdult();
int PS5_SYSV_ABI sceUserServiceSetNpOnlineId();
int PS5_SYSV_ABI sceUserServiceSetNpSubAccount();
int PS5_SYSV_ABI sceUserServiceSetPadSpeakerVolume();
int PS5_SYSV_ABI sceUserServiceSetParentalBdAge();
int PS5_SYSV_ABI sceUserServiceSetParentalBrowser();
int PS5_SYSV_ABI sceUserServiceSetParentalDvd();
int PS5_SYSV_ABI sceUserServiceSetParentalDvdRegion();
int PS5_SYSV_ABI sceUserServiceSetParentalGame();
int PS5_SYSV_ABI sceUserServiceSetParentalGameAgeLevel();
int PS5_SYSV_ABI sceUserServiceSetParentalMorpheus();
int PS5_SYSV_ABI sceUserServiceSetPartyMuteList();
int PS5_SYSV_ABI sceUserServiceSetPartyMuteListA();
int PS5_SYSV_ABI sceUserServiceSetPartySettingFlags();
int PS5_SYSV_ABI sceUserServiceSetPasscode();
int PS5_SYSV_ABI sceUserServiceSetPbtcAdditionalTime();
int PS5_SYSV_ABI sceUserServiceSetPbtcFlag();
int PS5_SYSV_ABI sceUserServiceSetPbtcFridayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcFridayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcFridayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcMode();
int PS5_SYSV_ABI sceUserServiceSetPbtcMondayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcMondayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcMondayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcPlayTime();
int PS5_SYSV_ABI sceUserServiceSetPbtcPlayTimeLastUpdated();
int PS5_SYSV_ABI sceUserServiceSetPbtcSaturdayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcSaturdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcSaturdayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcSundayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcSundayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcSundayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcThursdayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcThursdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcThursdayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcTuesdayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcTuesdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcTuesdayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPbtcTzOffset();
int PS5_SYSV_ABI sceUserServiceSetPbtcWednesdayDuration();
int PS5_SYSV_ABI sceUserServiceSetPbtcWednesdayHoursEnd();
int PS5_SYSV_ABI sceUserServiceSetPbtcWednesdayHoursStart();
int PS5_SYSV_ABI sceUserServiceSetPlayTogetherFlags();
int PS5_SYSV_ABI sceUserServiceSetPsnPasswordForDebug();
int PS5_SYSV_ABI sceUserServiceSetSaveDataAutoUpload();
int PS5_SYSV_ABI sceUserServiceSetSaveDataSort();
int PS5_SYSV_ABI sceUserServiceSetSaveDataTutorialFlag();
int PS5_SYSV_ABI sceUserServiceSetSharePlayFlags();
int PS5_SYSV_ABI sceUserServiceSetSharePlayFramerateHost();
int PS5_SYSV_ABI sceUserServiceSetSharePlayResolutionHost();
int PS5_SYSV_ABI sceUserServiceSetShareStatus();
int PS5_SYSV_ABI sceUserServiceSetShareStatus2();
int PS5_SYSV_ABI sceUserServiceSetSystemLoggerHashedAccountId();
int PS5_SYSV_ABI sceUserServiceSetSystemLoggerHashedAccountIdClockType();
int PS5_SYSV_ABI sceUserServiceSetSystemLoggerHashedAccountIdParam();
int PS5_SYSV_ABI sceUserServiceSetSystemLoggerHashedAccountIdTtl();
int PS5_SYSV_ABI sceUserServiceSetTeamShowAboutTeam();
int PS5_SYSV_ABI sceUserServiceSetTopMenuLimitItem();
int PS5_SYSV_ABI sceUserServiceSetTopMenuNotificationFlag();
int PS5_SYSV_ABI sceUserServiceSetTopMenuTutorialFlag();
int PS5_SYSV_ABI sceUserServiceSetTraditionalChineseInputType();
int PS5_SYSV_ABI sceUserServiceSetUserGroupIndex();
int PS5_SYSV_ABI sceUserServiceSetUserGroupName();
int PS5_SYSV_ABI sceUserServiceSetUserName();
int PS5_SYSV_ABI sceUserServiceSetUserStatus();
int PS5_SYSV_ABI sceUserServiceSetVibrationEnabled();
int PS5_SYSV_ABI sceUserServiceSetVoiceRecognitionLastUsedOsk();
int PS5_SYSV_ABI sceUserServiceSetVoiceRecognitionTutorialState();
int PS5_SYSV_ABI sceUserServiceSetVolumeForController();
int PS5_SYSV_ABI sceUserServiceSetVolumeForGenericUSB();
int PS5_SYSV_ABI sceUserServiceSetVolumeForMorpheusSidetone();
int PS5_SYSV_ABI sceUserServiceSetVolumeForSidetone();
int PS5_SYSV_ABI sceUserServiceTerminate();
int PS5_SYSV_ABI sceUserServiceUnregisterEventCallback(ProsperoUserServiceEventCallback callback,
                                                       void* userdata = nullptr);
int PS5_SYSV_ABI Func_8AC6DC4168D5FEA5();
int PS5_SYSV_ABI Func_A6BDC9DFDAFD02B4();
int PS5_SYSV_ABI Func_BB9491DFE6B4953C();
int PS5_SYSV_ABI Func_D2B814603E7B4477();

void RegisterLib(Core::Loader::SymbolsResolver* sym);
} // namespace Libraries::UserService
