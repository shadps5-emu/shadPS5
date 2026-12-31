// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  The FPS counter, the console language, the cursor and circle-as-enter input
//               settings, and Vulkan host markers, as shadPS4 has them, for the devtools.
//   2026-12-18  Debug log_exceptions and GPU dump_shaders, as shadPS4 has dump_shaders.
//   2026-12-18  Debug shader_collect, for the shader list.
//   2026-12-18  shadPS4's GPU direct_memory_access_enabled and inline_fetch_shader, which its
//               shader recompiler reads.
//   2026-12-22  shadPS4's volume_slider, and an Audio group with the
//               backend, its output devices, and OpenAL's HRTF and output mode.
//   2026-12-18  shadPS4's GPU readbacks_mode, readback_linear_images_enabled, userfaultfd and
//               submit_draw_interval, and Vulkan vkguest_markers, which its renderer reads.
//   2026-12-22  Debug aslr and aslr_seed, for the guest's address randomization.
//   2026-12-23  shadPS4's trophy_popup_disabled, trophy_notification_duration and
//               trophy_notification_side.
//   2026-12-28  date_format, time_format, time_zone and summertime_auto.
//   2026-12-28  shadPS4's redzone_patches, but on by default.
//   2026-12-29  The games' own settings, as shadPS4's custom_configs, but only the values that a
//               game has are in its file.
//   2026-12-29  shadPS4's vkcrash_diagnostic_enabled.
//   2026-12-30  sys_fw_dir, the PS5's root folder, and addon_install_dir, the DLC folder.
//   2026-12-30  shadPS4's pipeline_cache_enabled, but on by default.
//   2026-12-30  shadPS4's sdl_mic_device and openal_mic_device, by name.
//   2026-12-31  ray_tracing_enabled.

#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>
#include <nlohmann/json.hpp>

#include "common/types.h"

#define EmulatorSettings (*EmulatorSettingsImpl::GetInstance())

enum AudioBackend : int {
    SDL,
    OpenAL,
};

enum OpenALHrtfMode : int {
    HrtfAuto, // OpenAL Soft decides: on for headphones
    HrtfOn,
    HrtfOff,
};

enum OpenALOutputMode : int {
    OutputAuto, // OpenAL Soft decides, from the device
    OutputStereo,
    OutputQuad,
    OutputSurround51,
    OutputSurround71,
};

enum HideCursorState : int {
    Never,
    Idle,
    Always,
};

// Which layer of a setting is read.
enum class ConfigMode {
    Default, // The game's own value if it has one, otherwise the global one
    Global,  // The global value, ignoring the game's own
    Clean,   // The built-in default, ignoring config.json
};

template <typename T>
struct Setting {
    T default_value{};
    T value{};
    std::optional<T> game_specific_value{};

    Setting() = default;
    // Sets both the default and the value, so Clean mode can always get the default back.
    /*implicit*/ Setting(T init) : default_value(std::move(init)), value(default_value) {}

    // The value in effect under the given mode.
    T get(ConfigMode mode = ConfigMode::Default) const {
        switch (mode) {
        case ConfigMode::Default:
            return game_specific_value.value_or(value);
        case ConfigMode::Global:
            return value;
        case ConfigMode::Clean:
            return default_value;
        }
        return value;
    }

    // Sets the global value, or the game's own value.
    void set(const T& v, bool game_specific = false) {
        if (game_specific) {
            game_specific_value = v;
        } else {
            value = v;
        }
    }

    // Drops the game's own value; get() falls back to the global one.
    void reset_game_specific() {
        game_specific_value = std::nullopt;
    }
};

// Only the global value is stored in config.json.
template <typename T>
void to_json(nlohmann::json& j, const Setting<T>& s) {
    j = s.value;
}

template <typename T>
void from_json(const nlohmann::json& j, Setting<T>& s) {
    s.value = j.get<T>();
}

// A setting that a game can have its own value of, by its key in the settings files.
template <typename Group, typename T>
struct GameSetting {
    const char* key;
    Setting<T> Group::* member;
};
#define GAME_SETTING(Group, field)                                                                 \
    GameSetting<Group, decltype(Group::field.value)> {                                             \
        #field, &Group::field                                                                      \
    }

// -------------------------------
// Support types
// -------------------------------
struct GameInstallDir {
    std::filesystem::path path;
    bool enabled;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(GameInstallDir, path, enabled)

// -------------------------------
// General settings
// -------------------------------
struct GeneralSettings {
    Setting<std::vector<GameInstallDir>> install_dirs;
    // The PS5's root folder: its system modules, and the users with their save data and trophies.
    // Empty is the user folder's sys_fw.
    Setting<std::filesystem::path> addon_install_dir;
    Setting<std::filesystem::path> sys_fw_dir;
    Setting<bool> show_fps_counter{false};
    // The system language, as sceSystemServiceParamGetInt gives it: 1 is English (US).
    Setting<int> console_language{1};
    // How games write dates and times, as sceSystemServiceParamGetInt gives them. The date: 0 is
    // YYYY/MM/DD, 1 is DD/MM/YYYY and 2 is MM/DD/YYYY. The time: 0 is 12 hours and 1 is 24.
    Setting<int> date_format{1};
    Setting<int> time_format{1};
    // The console's time zone, as a city's name such as "Europe/Athens". Empty is the host's.
    Setting<std::string> time_zone{""};
    // Whether daylight saving time is used when the time zone has it.
    Setting<bool> summertime_auto{true};
    // The game's sound volume, in percent.
    Setting<int> volume_slider{100};
    // The notice of a trophy: its time in seconds, and where it comes from: "right", "left",
    // "top" or "bottom".
    Setting<bool> trophy_popup_disabled{false};
    Setting<double> trophy_notification_duration{6.0};
    Setting<std::string> trophy_notification_side{"right"};
    // Only for Windows: keeps the data that games have below their stack pointers from being
    // overwritten when the GPU's memory is accessed. Loading takes longer with it.
    Setting<bool> redzone_patches{true}; // specific

    // Not install_dirs and addon_install_dir, where games and DLC are found, and sys_fw_dir, which
    // is the console's.
    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(GeneralSettings, show_fps_counter),
            GAME_SETTING(GeneralSettings, console_language),
            GAME_SETTING(GeneralSettings, date_format),
            GAME_SETTING(GeneralSettings, time_format),
            GAME_SETTING(GeneralSettings, time_zone),
            GAME_SETTING(GeneralSettings, summertime_auto),
            GAME_SETTING(GeneralSettings, volume_slider),
            GAME_SETTING(GeneralSettings, trophy_popup_disabled),
            GAME_SETTING(GeneralSettings, trophy_notification_duration),
            GAME_SETTING(GeneralSettings, trophy_notification_side),
            GAME_SETTING(GeneralSettings, redzone_patches),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(GeneralSettings, install_dirs, addon_install_dir, sys_fw_dir,
                                   show_fps_counter, console_language, date_format, time_format,
                                   time_zone, summertime_auto, volume_slider, trophy_popup_disabled,
                                   trophy_notification_duration, trophy_notification_side,
                                   redzone_patches)

// -------------------------------
// Log settings
// -------------------------------
struct LogSettings {
    Setting<bool> append{false}; // specific
    Setting<bool> enable{true};  // specific
    Setting<std::string> filter{""};
    Setting<std::string> flush_level{""};
    Setting<u32> max_skip_duration{5'000};
    Setting<bool> separate{false}; // specific
    Setting<unsigned long long> size_limit{100ULL * 1024 * 1024};
    Setting<bool> skip_duplicate{true};
    Setting<bool> sync{true};
#ifdef _WIN32
    // "wincolor" for the console, anything else for the debugger output.
    Setting<std::string> type{"wincolor"};
#endif

    static constexpr auto GameSettings() {
        return std::tuple{
#ifdef _WIN32
            GAME_SETTING(LogSettings, type),
#endif
            GAME_SETTING(LogSettings, append),
            GAME_SETTING(LogSettings, enable),
            GAME_SETTING(LogSettings, filter),
            GAME_SETTING(LogSettings, flush_level),
            GAME_SETTING(LogSettings, max_skip_duration),
            GAME_SETTING(LogSettings, separate),
            GAME_SETTING(LogSettings, size_limit),
            GAME_SETTING(LogSettings, skip_duplicate),
            GAME_SETTING(LogSettings, sync),
        };
    }
};
#ifdef _WIN32
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LogSettings, append, enable, filter, flush_level,
                                   max_skip_duration, separate, size_limit, skip_duplicate, sync,
                                   type)
#else
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LogSettings, append, enable, filter, flush_level,
                                   max_skip_duration, separate, size_limit, skip_duplicate, sync)
#endif

// -------------------------------
// Debug settings
// -------------------------------
struct DebugSettings {
    // The shadPS5 revision that last wrote config.json.
    Setting<std::string> config_version{""}; // specific
    // Logs what the game throws, with its type and where from (core/exception_log.h).
    Setting<bool> log_exceptions{false};
    // Keeps the shaders the game creates for the devtools' shader list.
    Setting<bool> shader_collect{false}; // specific
    // Randomizes the guest's addresses, as the PS5 does. Off, they are the same in every run.
    Setting<bool> aslr{false}; // specific
    // Not 0: the seed to use, such as an earlier run's from its log, for that run's addresses.
    Setting<u32> aslr_seed{0}; // specific

    // Not config_version, which is config.json's.
    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(DebugSettings, log_exceptions),
            GAME_SETTING(DebugSettings, shader_collect),
            GAME_SETTING(DebugSettings, aslr),
            GAME_SETTING(DebugSettings, aslr_seed),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DebugSettings, config_version, log_exceptions, shader_collect,
                                   aslr, aslr_seed)

// -------------------------------
// Input settings
// -------------------------------
struct InputSettings {
    Setting<int> cursor_state{HideCursorState::Idle}; // specific
    // Seconds without moving before the cursor is hidden, when cursor_state is Idle.
    Setting<int> cursor_hide_timeout{5}; // specific
    // Circle confirms and cross cancels, as on Japanese consoles.
    Setting<bool> is_circle_enter{false}; // specific

    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(InputSettings, cursor_state),
            GAME_SETTING(InputSettings, cursor_hide_timeout),
            GAME_SETTING(InputSettings, is_circle_enter),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(InputSettings, cursor_state, cursor_hide_timeout,
                                   is_circle_enter)

// -------------------------------
// Audio settings
// -------------------------------
struct AudioSettings {
    // AudioBackend: 0 is SDL, 1 is OpenAL. Read when the game starts its audio.
    Setting<u32> audio_backend{AudioBackend::SDL};
    // An SDL playback device's name, "Default Device" or "None".
    Setting<std::string> sdl_main_output_device{"Default Device"};
    Setting<std::string> sdl_padSpk_output_device{"Default Device"};
    // An SDL recording device's name, "Default Device" or "None".
    Setting<std::string> sdl_mic_device{"Default Device"};
    // An OpenAL device's name, "Default Device" or "None".
    Setting<std::string> openal_main_output_device{"Default Device"};
    Setting<std::string> openal_padSpk_output_device{"Default Device"};
    // An OpenAL recording device's name, "Default Device" or "None".
    Setting<std::string> openal_mic_device{"Default Device"};
    // OpenALHrtfMode and OpenALOutputMode.
    Setting<u32> openal_hrtf{OpenALHrtfMode::HrtfAuto};
    Setting<u32> openal_output_mode{OpenALOutputMode::OutputAuto};

    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(AudioSettings, audio_backend),
            GAME_SETTING(AudioSettings, sdl_main_output_device),
            GAME_SETTING(AudioSettings, sdl_padSpk_output_device),
            GAME_SETTING(AudioSettings, sdl_mic_device),
            GAME_SETTING(AudioSettings, openal_main_output_device),
            GAME_SETTING(AudioSettings, openal_padSpk_output_device),
            GAME_SETTING(AudioSettings, openal_mic_device),
            GAME_SETTING(AudioSettings, openal_hrtf),
            GAME_SETTING(AudioSettings, openal_output_mode),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AudioSettings, audio_backend, sdl_main_output_device,
                                   sdl_padSpk_output_device, sdl_mic_device,
                                   openal_main_output_device, openal_padSpk_output_device,
                                   openal_mic_device, openal_hrtf, openal_output_mode)

// -------------------------------
// GPU settings
// -------------------------------
enum GpuReadbacksMode : int {
    Disabled,
    Relaxed,
    Precise,
};

struct GPUSettings {
    Setting<u32> window_width{1280};
    Setting<u32> window_height{720};
    Setting<bool> null_gpu{false};
    Setting<bool> full_screen{false};
    // "Windowed" for a borderless window over the display, "Fullscreen" for exclusive.
    Setting<std::string> full_screen_mode{"Windowed"};
    // "Mailbox", "Fifo" or "Immediate".
    Setting<std::string> present_mode{"Mailbox"};
    // Writes the shaders the game creates to the user directory's shader dump folder.
    Setting<bool> dump_shaders{false};
    // Shaders read buffers through their addresses, where the device can.
    Setting<bool> direct_memory_access_enabled{false};
    // The PS4's fetch shaders are inlined; read only.
    Setting<bool> inline_fetch_shader{false};
    // Whether memory the GPU wrote is read back for the CPU: GpuReadbacksMode.
    Setting<u32> readbacks_mode{GpuReadbacksMode::Disabled};
    // Linear images the GPU wrote are read back for the CPU.
    Setting<bool> readback_linear_images_enabled{false};
    // Linux: the GPU caches track the guest's writes with userfaultfd instead of signals.
    Setting<bool> userfaultfd{false};
    // The draws after which the rasterizer submits its work; 0 submits it only at the end.
    Setting<u32> submit_draw_interval{0};
    // The shaders that build the trees of ray tracing run. Rays also need
    // direct_memory_access_enabled to hit anything.
    Setting<bool> ray_tracing_enabled{false};

    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(GPUSettings, window_width),
            GAME_SETTING(GPUSettings, window_height),
            GAME_SETTING(GPUSettings, null_gpu),
            GAME_SETTING(GPUSettings, full_screen),
            GAME_SETTING(GPUSettings, full_screen_mode),
            GAME_SETTING(GPUSettings, present_mode),
            GAME_SETTING(GPUSettings, dump_shaders),
            GAME_SETTING(GPUSettings, direct_memory_access_enabled),
            GAME_SETTING(GPUSettings, inline_fetch_shader),
            GAME_SETTING(GPUSettings, readbacks_mode),
            GAME_SETTING(GPUSettings, readback_linear_images_enabled),
            GAME_SETTING(GPUSettings, userfaultfd),
            GAME_SETTING(GPUSettings, submit_draw_interval),
            GAME_SETTING(GPUSettings, ray_tracing_enabled),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(GPUSettings, window_width, window_height, null_gpu, full_screen,
                                   full_screen_mode, present_mode, dump_shaders,
                                   direct_memory_access_enabled, inline_fetch_shader,
                                   readbacks_mode, readback_linear_images_enabled, userfaultfd,
                                   submit_draw_interval, ray_tracing_enabled)

// -------------------------------
// Vulkan settings
// -------------------------------
struct VulkanSettings {
    // The physical device's index; -1 picks the best one.
    Setting<s32> gpu_id{-1};
    Setting<bool> vkvalidation_enabled{false};
    // Labels the host's command buffers for graphics debuggers.
    Setting<bool> vkhost_markers{false};
    // Labels the guest's command buffers for graphics debuggers.
    Setting<bool> vkguest_markers{false};
    // Marks each draw and dispatch for the driver, so that the log has them if the device is lost.
    Setting<bool> vkcrash_diagnostic_enabled{false};
    // Keeps the shaders and pipelines of each game in the user folder's cache, for its next start.
    Setting<bool> pipeline_cache_enabled{true};

    static constexpr auto GameSettings() {
        return std::tuple{
            GAME_SETTING(VulkanSettings, gpu_id),
            GAME_SETTING(VulkanSettings, vkvalidation_enabled),
            GAME_SETTING(VulkanSettings, vkhost_markers),
            GAME_SETTING(VulkanSettings, vkguest_markers),
            GAME_SETTING(VulkanSettings, vkcrash_diagnostic_enabled),
            GAME_SETTING(VulkanSettings, pipeline_cache_enabled),
        };
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(VulkanSettings, gpu_id, vkvalidation_enabled, vkhost_markers,
                                   vkguest_markers, vkcrash_diagnostic_enabled,
                                   pipeline_cache_enabled)

#undef GAME_SETTING

// -------------------------------
// Main manager
// -------------------------------
class EmulatorSettingsImpl {
public:
    EmulatorSettingsImpl();
    ~EmulatorSettingsImpl();

    static std::shared_ptr<EmulatorSettingsImpl> GetInstance();
    static void SetInstance(std::shared_ptr<EmulatorSettingsImpl> instance);

    // Reads <user folder>/config.json. A missing file is created with the default values.
    bool Load();
    // Writes <user folder>/config.json, keeping keys it doesn't know about.
    bool Save();
    void SetDefaultValues();

    // The game's own settings, in <user folder>/custom_configs/<title ID>.json. It has the groups
    // and keys of config.json, but only those that the game has its own value of.

    // Replaces the last game's own values with this one's. False if it has no settings file, or one
    // that can't be read: then the game has the global values.
    bool LoadGameSettings(std::string_view title_id);
    // Writes the game's own values, keeping keys it doesn't know about. Without any left, the file
    // is removed.
    bool SaveGameSettings(std::string_view title_id) const;

    // Config mode
    ConfigMode GetConfigMode() const {
        return m_configMode;
    }
    void SetConfigMode(ConfigMode mode) {
        m_configMode = mode;
    }

    // Drops every game's own value, going back to the global settings.
    void ClearGameSpecificOverrides();

    // Game folders, searched when a game is given by ID
    bool AddGameInstallDir(const std::filesystem::path& dir, bool enabled = true);
    std::vector<std::filesystem::path> GetGameInstallDirs() const; // Enabled ones only
    const std::vector<GameInstallDir>& GetAllGameInstallDirs() const;
    void SetAllGameInstallDirs(const std::vector<GameInstallDir>& dirs);
    void SetGameInstallDirs(const std::vector<std::filesystem::path>& dirs); // All enabled
    void RemoveGameInstallDir(const std::filesystem::path& dir);
    void SetGameInstallDirEnabled(const std::filesystem::path& dir, bool enabled);

    // The DLC folder, with one for each title ID: addon_install_dir, or the user folder's addcont.
    std::filesystem::path GetAddonInstallDir() const;
    void SetAddonInstallDir(const std::filesystem::path& dir);

    // The PS5's root folder: sys_fw_dir, or the user folder's sys_fw when it's empty or not there.
    std::filesystem::path GetSysFwDir() const;
    void SetSysFwDir(const std::filesystem::path& dir);

private:
    GeneralSettings m_general{};
    LogSettings m_log{};
    DebugSettings m_debug{};
    InputSettings m_input{};
    AudioSettings m_audio{};
    GPUSettings m_gpu{};
    VulkanSettings m_vulkan{};
    ConfigMode m_configMode{ConfigMode::Default};

    static std::shared_ptr<EmulatorSettingsImpl> s_instance;
    static std::mutex s_mutex;

public:
#define SETTING_FORWARD(group, Name, field)                                                        \
    auto Get##Name() const {                                                                       \
        return (group).field.get(m_configMode);                                                    \
    }                                                                                              \
    void Set##Name(const decltype((group).field.value)& v, bool specific = false) {                \
        (group).field.set(v, specific);                                                            \
    }
#define SETTING_FORWARD_BOOL(group, Name, field)                                                   \
    bool Is##Name() const {                                                                        \
        return (group).field.get(m_configMode);                                                    \
    }                                                                                              \
    void Set##Name(bool v, bool specific = false) {                                                \
        (group).field.set(v, specific);                                                            \
    }
#define SETTING_FORWARD_BOOL_READONLY(group, Name, field)                                          \
    bool Is##Name() const {                                                                        \
        return (group).field.get(m_configMode);                                                    \
    }

    // General settings
    SETTING_FORWARD_BOOL(m_general, ShowFpsCounter, show_fps_counter)
    SETTING_FORWARD(m_general, ConsoleLanguage, console_language)
    SETTING_FORWARD(m_general, DateFormat, date_format)
    SETTING_FORWARD(m_general, TimeFormat, time_format)
    SETTING_FORWARD(m_general, TimeZone, time_zone)
    SETTING_FORWARD_BOOL(m_general, SummertimeAuto, summertime_auto)
    SETTING_FORWARD(m_general, VolumeSlider, volume_slider)
    SETTING_FORWARD_BOOL(m_general, TrophyPopupDisabled, trophy_popup_disabled)
    SETTING_FORWARD(m_general, TrophyNotificationDuration, trophy_notification_duration)
    SETTING_FORWARD(m_general, TrophyNotificationSide, trophy_notification_side)
    SETTING_FORWARD_BOOL(m_general, RedZonePatchingEnabled, redzone_patches)

    // Log settings
    SETTING_FORWARD_BOOL(m_log, LogAppend, append)
    SETTING_FORWARD_BOOL(m_log, LogEnable, enable)
    SETTING_FORWARD(m_log, LogFilter, filter)
    SETTING_FORWARD(m_log, LogFlushLevel, flush_level)
    SETTING_FORWARD(m_log, LogMaxSkipDuration, max_skip_duration)
    SETTING_FORWARD_BOOL(m_log, LogSeparate, separate)
    SETTING_FORWARD(m_log, LogSizeLimit, size_limit)
    SETTING_FORWARD_BOOL(m_log, LogSkipDuplicate, skip_duplicate)
    SETTING_FORWARD_BOOL(m_log, LogSync, sync)
#ifdef _WIN32
    SETTING_FORWARD(m_log, LogType, type)
#endif

    // Debug settings
    SETTING_FORWARD(m_debug, ConfigVersion, config_version)
    SETTING_FORWARD_BOOL(m_debug, LogExceptions, log_exceptions)
    SETTING_FORWARD_BOOL(m_debug, ShaderCollect, shader_collect)
    SETTING_FORWARD_BOOL(m_debug, Aslr, aslr)
    SETTING_FORWARD(m_debug, AslrSeed, aslr_seed)

    // Input settings
    SETTING_FORWARD(m_input, CursorState, cursor_state)
    SETTING_FORWARD(m_input, CursorHideTimeout, cursor_hide_timeout)
    SETTING_FORWARD_BOOL(m_input, CircleEnter, is_circle_enter)

    // Audio settings
    SETTING_FORWARD(m_audio, AudioBackend, audio_backend)
    SETTING_FORWARD(m_audio, SDLMainOutputDevice, sdl_main_output_device)
    SETTING_FORWARD(m_audio, SDLPadSpkOutputDevice, sdl_padSpk_output_device)
    SETTING_FORWARD(m_audio, SDLMicDevice, sdl_mic_device)
    SETTING_FORWARD(m_audio, OpenALMainOutputDevice, openal_main_output_device)
    SETTING_FORWARD(m_audio, OpenALPadSpkOutputDevice, openal_padSpk_output_device)
    SETTING_FORWARD(m_audio, OpenALMicDevice, openal_mic_device)
    SETTING_FORWARD(m_audio, OpenALHrtf, openal_hrtf)
    SETTING_FORWARD(m_audio, OpenALOutputMode, openal_output_mode)

    // GPU settings
    SETTING_FORWARD(m_gpu, WindowWidth, window_width)
    SETTING_FORWARD(m_gpu, WindowHeight, window_height)
    SETTING_FORWARD_BOOL(m_gpu, NullGPU, null_gpu)
    SETTING_FORWARD_BOOL(m_gpu, FullScreen, full_screen)
    SETTING_FORWARD(m_gpu, FullScreenMode, full_screen_mode)
    SETTING_FORWARD(m_gpu, PresentMode, present_mode)
    SETTING_FORWARD_BOOL(m_gpu, DumpShaders, dump_shaders)
    SETTING_FORWARD_BOOL(m_gpu, DirectMemoryAccessEnabled, direct_memory_access_enabled)
    SETTING_FORWARD_BOOL_READONLY(m_gpu, InlineFetchShader, inline_fetch_shader)
    SETTING_FORWARD(m_gpu, ReadbacksMode, readbacks_mode)
    SETTING_FORWARD_BOOL(m_gpu, ReadbackLinearImagesEnabled, readback_linear_images_enabled)
    SETTING_FORWARD_BOOL(m_gpu, UserfaultfdTracking, userfaultfd)
    SETTING_FORWARD(m_gpu, SubmitDrawInterval, submit_draw_interval)
    SETTING_FORWARD_BOOL(m_gpu, RayTracingEnabled, ray_tracing_enabled)

    // Vulkan settings
    SETTING_FORWARD(m_vulkan, GpuId, gpu_id)
    SETTING_FORWARD_BOOL(m_vulkan, VkValidationEnabled, vkvalidation_enabled)
    SETTING_FORWARD_BOOL(m_vulkan, VkHostMarkersEnabled, vkhost_markers)
    SETTING_FORWARD_BOOL(m_vulkan, VkGuestMarkersEnabled, vkguest_markers)
    SETTING_FORWARD_BOOL(m_vulkan, VkCrashDiagnosticEnabled, vkcrash_diagnostic_enabled)
    SETTING_FORWARD_BOOL(m_vulkan, PipelineCacheEnabled, pipeline_cache_enabled)

#undef SETTING_FORWARD
#undef SETTING_FORWARD_BOOL
};
