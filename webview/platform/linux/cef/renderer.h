// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "include/cef_app.h"

namespace Webview::CefHelper {

CefRefPtr<CefApp> CreateApp();

} // namespace Webview::CefHelper
