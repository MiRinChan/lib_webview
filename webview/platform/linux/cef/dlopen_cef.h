// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include <filesystem>

namespace Webview::CefHelper {

bool LoadLibCef(const std::filesystem::path &runtimeDir);
int Run(int argc, char **argv);

} // namespace Webview::CefHelper
