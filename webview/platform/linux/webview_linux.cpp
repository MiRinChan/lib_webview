// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "webview/platform/linux/webview_linux.h"

#include "base/random.h"
#include "webview/platform/linux/webview_linux_cef.h"
#include "webview/platform/linux/webview_linux_webkitgtk.h"

namespace Webview {

Available Availability() {
	if (Cef::Supported()) {
		return Cef::Availability();
	}
	return WebKitGTK::Availability();
}

bool HiddenSupported() {
	return Cef::Supported()
		? Cef::HiddenSupported()
		: WebKitGTK::HiddenSupported();
}

std::unique_ptr<Interface> CreateInstance(Config config) {
	if (Cef::Supported()) {
		if (auto result = Cef::CreateInstance(config)) {
			return result;
		}
	}
	return WebKitGTK::CreateInstance(std::move(config));
}

void ClearStorageDataByToken(const std::string &token) {
	Cef::ClearStorageDataByToken(token);
}

bool SupportsEmbedAfterCreate() {
	return true;
}

bool SeparateStorageIdSupported() {
	return true;
}

std::string GenerateStorageToken() {
	constexpr auto kSize = 16;
	auto result = std::string(kSize, ' ');
	base::RandomFill(result.data(), result.size());
	return result;
}

bool DeferTemporaryStorageRemoval(const QString &path) {
	return false;
}

void ClearStaleTemporaryStorage() {
}

} // namespace Webview
