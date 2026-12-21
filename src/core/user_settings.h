// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17 - Copied from shadPS4 Emulator Project

#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "common/logging/log.h"
#include "common/types.h"
#include "core/user_manager.h"

#define UserSettings (*UserSettingsImpl::GetInstance())

#define UserManagement UserSettings.GetUserManager()

// -------------------------------
// User settings
// -------------------------------

class UserSettingsImpl {
public:
    UserSettingsImpl();
    ~UserSettingsImpl();

    UserManager& GetUserManager() {
        return m_userManager;
    }

    bool Save() const;
    bool Load();
    // False when users.json is there but Load couldn't read it. Save then leaves it alone.
    bool IsReadable() const {
        return m_readable;
    }

    static std::shared_ptr<UserSettingsImpl> GetInstance();
    static void SetInstance(std::shared_ptr<UserSettingsImpl> instance);

private:
    UserManager m_userManager;
    bool m_readable = true;
    static std::shared_ptr<UserSettingsImpl> s_instance;
    static std::mutex s_mutex;
};
