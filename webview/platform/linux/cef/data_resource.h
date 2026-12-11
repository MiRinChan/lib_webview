// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "channel.h"
#include "include/cef_resource_handler.h"

#include <functional>

namespace Webview::CefHelper {

using RequestData = std::function<void(
	Dictionary, std::function<void(Packet)>)>;

CefRefPtr<CefResourceHandler> RedirectToHost(const std::string &host, const std::string &path);

CefRefPtr<CefResourceHandler> DataResource(
	std::string id,
	RequestData request);

} // namespace Webview::CefHelper
