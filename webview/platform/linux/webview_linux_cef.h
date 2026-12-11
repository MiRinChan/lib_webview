// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "webview/platform/linux/webview_linux.h"

#include <memory>
#include <optional>
#include <string>

namespace Webview::Cef {

[[nodiscard]] std::optional<int> TryExec(int argc, char *argv[]);
[[nodiscard]] bool Supported();
[[nodiscard]] Available Availability();
[[nodiscard]] bool HiddenSupported();
[[nodiscard]] std::unique_ptr<Interface> CreateInstance(Config config);

void ClearStorageDataByToken(const std::string &token);
void ClearData(const std::string &userDataPath);
void ClearAll();

} // namespace Webview::Cef
