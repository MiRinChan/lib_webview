// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "native_window.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xrender.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Webview::CefHelper {
namespace {

int Modifiers(unsigned state) {
	return ((state & ShiftMask) ? EVENTFLAG_SHIFT_DOWN : 0)
		| ((state & ControlMask) ? EVENTFLAG_CONTROL_DOWN : 0)
		| ((state & Mod1Mask) ? EVENTFLAG_ALT_DOWN : 0)
		| ((state & Button1Mask) ? EVENTFLAG_LEFT_MOUSE_BUTTON : 0)
		| ((state & Button2Mask) ? EVENTFLAG_MIDDLE_MOUSE_BUTTON : 0)
		| ((state & Button3Mask) ? EVENTFLAG_RIGHT_MOUSE_BUTTON : 0);
}

class X11Window final : public NativeWindow {
public:
	~X11Window() override {
		if (_ic) XDestroyIC(_ic);
		if (_im) XCloseIM(_im);
		if (_display) XCloseDisplay(_display);
	}
	bool open() {
		_display = XOpenDisplay(nullptr);
		if (!_display) return false;
		const auto screen = DefaultScreen(_display);
		XVisualInfo info{};
		if (!XMatchVisualInfo(_display, screen, 32, TrueColor, &info)) return false;
		const auto format = XRenderFindVisualFormat(_display, info.visual);
		if (!format || !format->direct.alphaMask) return false;
		_visual = info.visual;
		_root = RootWindow(_display, screen);
		XSetWindowAttributes attr{};
		attr.colormap = XCreateColormap(_display, _root, _visual, AllocNone);
		attr.event_mask = StructureNotifyMask | ExposureMask | KeyPressMask | KeyReleaseMask
			| PointerMotionMask | ButtonPressMask | ButtonReleaseMask | FocusChangeMask | LeaveWindowMask;
		_window = XCreateWindow(_display, _root, 0, 0, std::lround(size.width * scale), std::lround(size.height * scale), 0, 32, InputOutput,
			_visual, CWColormap | CWBorderPixel | CWBackPixel | CWEventMask, &attr);
		if (!_window) return false;
		_gc = XCreateGC(_display, _window, 0, nullptr);
		const long hints[] = { 2, 0, 0, 0, 0 };
		const auto motif = atom("_MOTIF_WM_HINTS");
		XChangeProperty(_display, _window, motif, motif, 32, PropModeReplace,
			reinterpret_cast<const unsigned char*>(hints), 5);
		_delete = atom("WM_DELETE_WINDOW");
		XSetWMProtocols(_display, _window, &_delete, 1);
		_im = XOpenIM(_display, nullptr, nullptr, nullptr);
		if (_im) {
			_ic = XCreateIC(_im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
				XNClientWindow, _window, XNFocusWindow, _window, nullptr);
		}
		show(true);
		return true;
	}
	void dispatch() override {
		while (XPending(_display)) {
			XEvent e = {};
			XNextEvent(_display, &e);
			if (XFilterEvent(&e, _window)) continue;
			switch (e.type) {
			case ClientMessage:
				if (e.xclient.message_type == atom("WM_PROTOCOLS")
					&& Atom(e.xclient.data.l[0]) == _delete) callbacks.close();
				break;
			case ConfigureNotify: {
				const auto logical = CefSize(std::lround(e.xconfigure.width / scale),
					std::lround(e.xconfigure.height / scale));
				if (size != logical) {
					size = logical;
					callbacks.resize();
				}
				break;
			}
			case Expose:
				if (host) host->Invalidate(PET_VIEW);
				break;
			case FocusIn: case FocusOut:
				if (_ic && e.type == FocusIn) XSetICFocus(_ic);
				if (_ic && e.type == FocusOut) XUnsetICFocus(_ic);
				if (host) host->SetFocus(!blocked && e.type == FocusIn);
				break;
			case KeyPress: case KeyRelease:
				if (host && !blocked) keyboard(e.xkey);
				break;
			case MotionNotify: case LeaveNotify:
				if (host && !blocked) {
					CefMouseEvent event;
					event.x = int(std::lround(e.xmotion.x / scale));
					event.y = int(std::lround(e.xmotion.y / scale));
					event.modifiers = Modifiers(e.xmotion.state);
					host->SendMouseMoveEvent(event, e.type == LeaveNotify);
				}
				break;
			case ButtonPress: case ButtonRelease:
				if (!blocked) button(e.xbutton);
				break;
			}
		}
	}
	void paint(const void *pixels, int w, int h) override {
		auto image = XCreateImage(_display, _visual, 32, ZPixmap, 0,
			static_cast<char*>(const_cast<void*>(pixels)), w, h, 32, w * 4);
		if (!image) return;
		XPutImage(_display, _window, _gc, image, 0, 0, 0, 0, w, h);
		image->data = nullptr;
		XDestroyImage(image);
		XFlush(_display);
	}
	void show(bool visible) override {
		if (visible) XMapRaised(_display, _window);
		else XUnmapWindow(_display, _window);
		XFlush(_display);
	}
	void focus() override { message("_NET_ACTIVE_WINDOW", 1, CurrentTime); }
	void fullscreen(bool value) override {
		message("_NET_WM_STATE", value ? 1 : 0, atom("_NET_WM_STATE_FULLSCREEN"));
		maximized = value;
		callbacks.fullscreen(value);
	}
	void title(const std::string &text) override {
		XChangeProperty(_display, _window, atom("_NET_WM_NAME"), atom("UTF8_STRING"), 8,
			PropModeReplace, reinterpret_cast<const unsigned char*>(text.data()), text.size());
	}
	void cursor(cef_cursor_type_t type) override {
		const auto shape = type == CT_HAND ? XC_hand2 : type == CT_IBEAM ? XC_xterm : XC_left_ptr;
		const auto cursor = XCreateFontCursor(_display, shape);
		XDefineCursor(_display, _window, cursor);
		XFreeCursor(_display, cursor);
	}
	void textInput(bool) override {}
	void caret(CefRect) override {}
	unsigned long handle() const override { return _window; }
private:
	Atom atom(const char *name) { return XInternAtom(_display, name, False); }
	void message(const char *name, long a, long b, long c = 0, long d = 0) {
		XEvent event{};
		event.xclient.type = ClientMessage;
		event.xclient.window = _window;
		event.xclient.message_type = atom(name);
		event.xclient.format = 32;
		event.xclient.data.l[0] = a;
		event.xclient.data.l[1] = b;
		event.xclient.data.l[2] = c;
		event.xclient.data.l[3] = d;
		XSendEvent(_display, _root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
		XFlush(_display);
	}
	void keyboard(XKeyEvent &e) {
		KeySym sym = XLookupKeysym(&e, 0);
		std::string text(64, '\0');
		int length = 0;
		if (e.type == KeyPress) {
			callbacks.interaction();
			if (_ic) {
				Status status = 0;
				length = Xutf8LookupString(_ic, &e, text.data(), text.size(), &sym, &status);
				if (status == XBufferOverflow) {
					text.resize(length);
					length = Xutf8LookupString(_ic, &e, text.data(), text.size(), &sym, &status);
				}
			} else {
				length = XLookupString(&e, text.data(), text.size(), &sym, nullptr);
			}
		}
		text.resize(std::clamp(length, 0, int(text.size())));
		key(sym, e.keycode, Modifiers(e.state), e.type == KeyPress, text);
	}
	void button(const XButtonEvent &e) {
		const auto down = e.type == ButtonPress;
		if (down) callbacks.interaction();
		const auto region = hit(int(std::lround(e.x / scale)), int(std::lround(e.y / scale)));
		if (down && e.button == Button1 && region != Hit::Content) {
			const int direction[] = { -1, 8, 1, 5, 7, 3, 0, 2, 6, 4 };
			XUngrabPointer(_display, e.time);
			message("_NET_WM_MOVERESIZE", e.x_root, e.y_root, direction[int(region)], 1);
			return;
		}
		if (!host) return;
		CefMouseEvent event;
		event.x = int(std::lround(e.x / scale));
		event.y = int(std::lround(e.y / scale));
		event.modifiers = Modifiers(e.state);
		if (e.button >= 4 && e.button <= 7) {
			if (down) host->SendMouseWheelEvent(event,
				e.button == 6 ? 120 : e.button == 7 ? -120 : 0,
				e.button == 4 ? 120 : e.button == 5 ? -120 : 0);
		} else if (e.button <= 3) {
			host->SendMouseClickEvent(event, e.button == 1 ? MBT_LEFT
				: e.button == 2 ? MBT_MIDDLE : MBT_RIGHT, !down, 1);
		}
	}
	Display *_display = nullptr;
	Visual *_visual = nullptr;
	Window _root = 0;
	Window _window = 0;
	GC _gc = nullptr;
	Atom _delete = 0;
	XIM _im = nullptr;
	XIC _ic = nullptr;

};

} // namespace

std::unique_ptr<NativeWindow> CreateX11Window(CefSize size, ShellMargins margins, ShellCallbacks callbacks, float scale) {
	auto result = std::make_unique<X11Window>();
	result->scale = scale;
	result->size = size;
	result->margins = margins;
	result->callbacks = std::move(callbacks);
	return result->open() ? std::move(result) : nullptr;
}

} // namespace Webview::CefHelper
