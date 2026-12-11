// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "channel.h"

#include "../webview_linux_helper_frame.h"
#include "include/cef_parser.h"

#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace Webview::CefHelper {
namespace {

bool Transfer(int fd, char *data, size_t size, bool write) {
	while (size) {
		const auto count = write
			? ::send(fd, data, size, MSG_NOSIGNAL)
			: ::recv(fd, data, size, 0);
		if (count < 0 && errno == EINTR) {
			continue;
		} else if (count <= 0) {
			return false;
		}
		data += count;
		size -= count;
	}
	return true;
}

} // namespace

Channel::Channel(const char *path) {
	sockaddr_un addr{};
	if (strlen(path) >= sizeof(addr.sun_path)) {
		return;
	}
	addr.sun_family = AF_UNIX;
	strcpy(addr.sun_path, path);
	_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (_fd < 0 || connect(_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) {
		disconnect();
		return;
	}
	timeval timeout{ 15, 0 };
	setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	setsockopt(_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

Channel::~Channel() {
	disconnect();
}

void Channel::disconnect() {
	if (_fd >= 0) {
		close(_fd);
		_fd = -1;
	}
}

bool Channel::connected() const {
	return _fd >= 0;
}

bool Channel::readable(int timeoutMs) {
	pollfd descriptor{ _fd, POLLIN, 0 };
	const auto result = poll(&descriptor, 1, timeoutMs);
	if (result < 0 && errno != EINTR) {
		disconnect();
	}
	return result > 0;
}

Packet Channel::receive() {
	uint32_t body = 0;
	uint32_t json = 0;
	if (!Transfer(_fd, reinterpret_cast<char*>(&body), sizeof(body), false)
		|| !HelperIpc::ValidBodyLength(body)
		|| !Transfer(_fd, reinterpret_cast<char*>(&json), sizeof(json), false)
		|| !HelperIpc::ValidJsonLength(body, json)) {
		disconnect();
		return {};
	}
	std::string text(json, '\0');
	std::string payload(body - sizeof(json) - json, '\0');
	if (Transfer(_fd, text.data(), text.size(), false)
		&& Transfer(_fd, payload.data(), payload.size(), false)) {
		const auto value = CefParseJSON(text, JSON_PARSER_RFC);
		if (value && value->GetType() == VTYPE_DICTIONARY) {
			return { value->GetDictionary(), std::move(payload) };
		}
	}
	disconnect();
	return {};
}

bool Channel::send(Dictionary json) {
	const auto value = CefValue::Create();
	value->SetDictionary(json);
	auto text = CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString();
	auto body = HelperIpc::BodyLength(text.size(), 0);
	auto size = uint32_t(text.size());
	if (body && Transfer(_fd, reinterpret_cast<char*>(&*body), sizeof(*body), true)
		&& Transfer(_fd, reinterpret_cast<char*>(&size), sizeof(size), true)
		&& Transfer(_fd, text.data(), text.size(), true)) {
		return true;
	}
	disconnect();
	return false;
}

} // namespace Webview::CefHelper
