// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "include/cef_browser.h"

#include <functional>
#include <memory>
#include <vector>

namespace Webview::CefHelper {

struct ShellCallbacks {
	std::function<void()> close;
	std::function<void()> resize;
	std::function<void()> interaction;
	std::function<void(bool)> fullscreen;
};

struct ShellMargins {
	int left = 0;
	int top = 0;
	int right = 0;
	int bottom = 0;
};

class NativeWindow {
public:
	virtual ~NativeWindow() = default;

	virtual void dispatch() = 0;
	virtual void paint(const void *pixels, int width, int height) = 0;
	virtual void show(bool visible) = 0;
	virtual void focus() = 0;
	virtual void fullscreen(bool value) = 0;
	virtual void title(const std::string &text) = 0;
	virtual void cursor(cef_cursor_type_t type) = 0;
	virtual void textInput(bool active) = 0;
	virtual void caret(CefRect rect) = 0;
	virtual unsigned long handle() const = 0;

	CefSize size;
	float scale = 1.f;
	double zoom = 1.;
	bool blocked = false;
	bool maximized = false;
	ShellMargins margins;
	std::vector<CefDraggableRegion> regions;
	CefRefPtr<CefBrowserHost> host;
	ShellCallbacks callbacks;

	enum class Hit { Content, Move, Top, Bottom, Left, Right, TopLeft, TopRight, BottomLeft, BottomRight };
	Hit hit(int x, int y) const;
	void key(uint32_t symbol, int nativeCode, int flags, bool down, const std::string &text);

};

std::unique_ptr<NativeWindow> CreateWaylandWindow(CefSize size, ShellMargins margins, ShellCallbacks callbacks);
std::unique_ptr<NativeWindow> CreateX11Window(CefSize size, ShellMargins margins, ShellCallbacks callbacks, float scale);

} // namespace Webview::CefHelper
