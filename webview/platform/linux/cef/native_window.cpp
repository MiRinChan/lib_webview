// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "native_window.h"

#include <xkbcommon/xkbcommon-keysyms.h>

namespace Webview::CefHelper {

NativeWindow::Hit NativeWindow::hit(int x, int y) const {
	if (maximized) return Hit::Content;
	const auto left = x < margins.left * zoom;
	const auto right = x >= size.width - margins.right * zoom;
	const auto top = y < margins.top * zoom;
	const auto bottom = y >= size.height - margins.bottom * zoom;
	if (top) return left ? Hit::TopLeft : right ? Hit::TopRight : Hit::Top;
	if (bottom) return left ? Hit::BottomLeft : right ? Hit::BottomRight : Hit::Bottom;
	if (left) return Hit::Left;
	if (right) return Hit::Right;
	auto move = false;
	for (const auto &region : regions) {
		if (CefRect(region.bounds).Contains(int(x / zoom), int(y / zoom))) move = region.draggable;
	}
	return move ? Hit::Move : Hit::Content;
}

void NativeWindow::key(uint32_t symbol, int nativeCode, int flags, bool down, const std::string &text) {
	if (!host || blocked) return;
	CefKeyEvent event;
	event.type = down ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
	event.native_key_code = nativeCode;
	event.modifiers = flags;
	if (symbol >= 'a' && symbol <= 'z') {
		event.windows_key_code = int(symbol - 'a' + 'A');
	} else if (symbol >= XKB_KEY_F1 && symbol <= XKB_KEY_F24) {
		event.windows_key_code = int(symbol - XKB_KEY_F1 + 0x70);
	} else {
		switch (symbol) {
		case XKB_KEY_Return: case XKB_KEY_KP_Enter: event.windows_key_code = 13; break;
		case XKB_KEY_BackSpace: event.windows_key_code = 8; break;
		case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: event.windows_key_code = 9; break;
		case XKB_KEY_Escape: event.windows_key_code = 27; break;
		case XKB_KEY_Delete: event.windows_key_code = 46; break;
		case XKB_KEY_Home: event.windows_key_code = 36; break;
		case XKB_KEY_End: event.windows_key_code = 35; break;
		case XKB_KEY_Page_Up: event.windows_key_code = 33; break;
		case XKB_KEY_Page_Down: event.windows_key_code = 34; break;
		case XKB_KEY_Left: case XKB_KEY_Up: case XKB_KEY_Right: case XKB_KEY_Down:
			event.windows_key_code = 37 + int(symbol - XKB_KEY_Left);
			break;
		default: event.windows_key_code = symbol < 128 ? int(symbol) : 0;
		}
	}
	host->SendKeyEvent(event);
	if (down && !text.empty()) {
		const auto value = CefString(text).ToString16();
		for (const auto c : value) {
			event.type = KEYEVENT_CHAR;
			event.character = event.unmodified_character = c;
			host->SendKeyEvent(event);
		}
	}
}

} // namespace Webview::CefHelper
