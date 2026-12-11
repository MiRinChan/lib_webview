// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "include/cef_values.h"

#include <string>

namespace Webview::CefHelper {

using Dictionary = CefRefPtr<CefDictionaryValue>;

struct Packet {
	Dictionary json;
	std::string payload;
};

class Channel final {
public:
	explicit Channel(const char *path);
	~Channel();
	Channel(const Channel&) = delete;
	Channel &operator=(const Channel&) = delete;

	bool connected() const;
	bool readable(int timeoutMs);
	Packet receive();
	bool send(Dictionary json);

private:
	void disconnect();
	int _fd = -1;

};

} // namespace Webview::CefHelper
