// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "native_window.h"

#include "fractional-scale-client.h"
#include "text-input-client.h"
#include "viewporter-client.h"
#include "xdg-shell-client.h"

#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>

namespace Webview::CefHelper {
namespace {

class WaylandWindow final : public NativeWindow {
public:
	~WaylandWindow() override {
		for (auto &slot : _buffers) slot.clear();
		if (_theme) wl_cursor_theme_destroy(_theme);
		if (_xkbState) xkb_state_unref(_xkbState);
		if (_keymap) xkb_keymap_unref(_keymap);
		if (_xkb) xkb_context_unref(_xkb);
		if (_text) zwp_text_input_v3_destroy(_text);
		if (_fractional) wp_fractional_scale_v1_destroy(_fractional);
		if (_viewport) wp_viewport_destroy(_viewport);
		if (_toplevel) xdg_toplevel_destroy(_toplevel);
		if (_shell) xdg_surface_destroy(_shell);
		if (_surface) wl_surface_destroy(_surface);
		if (_cursorSurface) wl_surface_destroy(_cursorSurface);
		if (_keyboard) wl_keyboard_destroy(_keyboard);
		if (_pointer) wl_pointer_destroy(_pointer);
		if (_seat) wl_seat_destroy(_seat);
		if (_inputs) zwp_text_input_manager_v3_destroy(_inputs);
		if (_fractions) wp_fractional_scale_manager_v1_destroy(_fractions);
		if (_viewports) wp_viewporter_destroy(_viewports);
		if (_wm) xdg_wm_base_destroy(_wm);
		if (_shm) wl_shm_destroy(_shm);
		if (_compositor) wl_compositor_destroy(_compositor);
		if (_registry) wl_registry_destroy(_registry);
		if (_display) wl_display_disconnect(_display);
	}
	bool open() {
		for (auto &buffer : _buffers) buffer.owner = this;
		_display = wl_display_connect(std::getenv("TD_CEF_DESKTOP_DISPLAY"));
		if (!_display) return false;
		_registry = wl_display_get_registry(_display);
		static const wl_registry_listener registry = {
			[](void *data, wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
				static_cast<WaylandWindow*>(data)->bind(r, name, iface, version);
			},
			[](void*, wl_registry*, uint32_t) {},
		};
		wl_registry_add_listener(_registry, &registry, this);
		if (wl_display_roundtrip(_display) < 0 || !_wm || !_compositor || !_shm) return false;
		static const xdg_wm_base_listener wm = {
			[](void*, xdg_wm_base *base, uint32_t serial) { xdg_wm_base_pong(base, serial); },
		};
		xdg_wm_base_add_listener(_wm, &wm, this);
		_surface = wl_compositor_create_surface(_compositor);
		_cursorSurface = wl_compositor_create_surface(_compositor);
		_theme = wl_cursor_theme_load(nullptr, 24, _shm);
		_shell = xdg_wm_base_get_xdg_surface(_wm, _surface);
		static const xdg_surface_listener shell = {
			[](void *data, xdg_surface *surface, uint32_t serial) {
				auto &self = *static_cast<WaylandWindow*>(data);
				xdg_surface_ack_configure(surface, serial);
				self._configured = true;
				self.callbacks.resize();
			},
		};
		xdg_surface_add_listener(_shell, &shell, this);
		_toplevel = xdg_surface_get_toplevel(_shell);
		static const xdg_toplevel_listener toplevel = {
			[](void *data, xdg_toplevel*, int32_t w, int32_t h, wl_array *states) {
				auto &self = *static_cast<WaylandWindow*>(data);
				bool fullscreen = false;
				bool maximized = false;
				for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
					const auto state = static_cast<uint32_t*>(states->data)[i];
					fullscreen |= (state == XDG_TOPLEVEL_STATE_FULLSCREEN);
					maximized |= (state == XDG_TOPLEVEL_STATE_MAXIMIZED);
				}
				self.maximized = maximized || fullscreen;
				if (self._fullscreen != fullscreen) {
					self._fullscreen = fullscreen;
					self.callbacks.fullscreen(fullscreen);
				}
				if (w > 0 && h > 0) {
					const auto m = self.geometryMargins();
					self.size = { w + m.left + m.right, h + m.top + m.bottom };
				}
			},
			[](void *data, xdg_toplevel*) { static_cast<WaylandWindow*>(data)->callbacks.close(); },
		};
		xdg_toplevel_add_listener(_toplevel, &toplevel, this);
		xdg_toplevel_set_app_id(_toplevel, "cef-webview-helper");
		if (_viewports && _fractions) {
			_viewport = wp_viewporter_get_viewport(_viewports, _surface);
			_fractional = wp_fractional_scale_manager_v1_get_fractional_scale(_fractions, _surface);
			static const wp_fractional_scale_v1_listener fractional = {
				[](void *data, wp_fractional_scale_v1*, uint32_t n) {
					auto &self = *static_cast<WaylandWindow*>(data);
					self.scale = n / 120.f;
					self.callbacks.resize();
				},
			};
			wp_fractional_scale_v1_add_listener(_fractional, &fractional, this);
		}
		if (_seat) setupSeat();
		if (_seat && _inputs) setupText();
		show(true);
		return true;
	}
	void dispatch() override {
		if (_lost) return;
		if (wl_display_dispatch_pending(_display) < 0) {
			lost();
			return;
		}
		wl_display_flush(_display);
		pollfd fd{ wl_display_get_fd(_display), POLLIN, 0 };
		if (poll(&fd, 1, 0) > 0 && wl_display_dispatch(_display) < 0) lost();
	}
	void paint(const void *pixels, int w, int h) override {
		if (!_visible || !_configured || w < 1 || h < 1 || int64_t(w) * h > INT32_MAX / 4) return;
		for (auto &slot : _buffers) {
			if (slot.busy) continue;
			if (slot.w != w || slot.h != h) {
				slot.clear();
				if (!slot.allocate(_shm, w, h)) return;
			}
			memcpy(slot.data, pixels, slot.bytes);
			slot.busy = true;
			wl_surface_attach(_surface, slot.buffer, 0, 0);
			wl_surface_damage(_surface, 0, 0, INT32_MAX, INT32_MAX);
			if (_viewport) wp_viewport_set_destination(_viewport, size.width, size.height);
			const auto m = geometryMargins();
			xdg_surface_set_window_geometry(_shell, m.left, m.top,
				std::max(1, size.width - m.left - m.right),
				std::max(1, size.height - m.top - m.bottom));
			wl_surface_commit(_surface);
			wl_display_flush(_display);
			return;
		}
		_repaint = true;
	}
	void show(bool visible) override {
		if (_visible == visible) return;
		_visible = visible;
		if (!visible) {
			wl_surface_attach(_surface, nullptr, 0, 0);
			_configured = false;
		}
		wl_surface_commit(_surface);
		wl_display_flush(_display);
	}
	void focus() override { if (host) host->SetFocus(true); }
	void fullscreen(bool value) override {
		if (value) xdg_toplevel_set_fullscreen(_toplevel, nullptr);
		else xdg_toplevel_unset_fullscreen(_toplevel);
	}
	void title(const std::string &text) override { xdg_toplevel_set_title(_toplevel, text.c_str()); }
	void cursor(cef_cursor_type_t type) override {
		_cursor = type;
		if (!_pointer || !_theme || !_pointerSerial) return;
		const auto name = type == CT_HAND ? "pointer" : type == CT_IBEAM ? "text" : "default";
		const auto cursor = wl_cursor_theme_get_cursor(_theme, name);
		if (!cursor || !cursor->image_count) return;
		const auto image = cursor->images[0];
		wl_pointer_set_cursor(_pointer, _pointerSerial, _cursorSurface, image->hotspot_x, image->hotspot_y);
		wl_surface_attach(_cursorSurface, wl_cursor_image_get_buffer(image), 0, 0);
		wl_surface_damage(_cursorSurface, 0, 0, image->width, image->height);
		wl_surface_commit(_cursorSurface);
	}
	void textInput(bool active) override {
		_editable = active;
		if (!_text || !_textFocus) return;
		if (active) zwp_text_input_v3_enable(_text);
		else zwp_text_input_v3_disable(_text);
		zwp_text_input_v3_commit(_text);
	}
	void caret(CefRect rect) override {
		if (!_text || !_editable || !_textFocus) return;
		zwp_text_input_v3_set_cursor_rectangle(_text, rect.x, rect.y, rect.width, rect.height);
		zwp_text_input_v3_commit(_text);
	}
	unsigned long handle() const override { return 0; }
private:
	struct Buffer {
		wl_buffer *buffer = nullptr;
		void *data = MAP_FAILED;
		size_t bytes = 0;
		int w = 0;
		int h = 0;
		bool busy = false;
		WaylandWindow *owner = nullptr;
		void clear() {
			if (buffer) wl_buffer_destroy(buffer);
			if (data != MAP_FAILED) munmap(data, bytes);
			buffer = nullptr;
			data = MAP_FAILED;
			w = h = 0;
		}
		bool allocate(wl_shm *shm, int width, int height) {
			bytes = size_t(width) * height * 4;
			const auto fd = memfd_create("cef-webview-frame", MFD_CLOEXEC);
			if (fd < 0) return false;
			if (ftruncate(fd, bytes) == 0) data = mmap(nullptr, bytes, PROT_WRITE, MAP_SHARED, fd, 0);
			if (data != MAP_FAILED) {
				const auto pool = wl_shm_create_pool(shm, fd, int(bytes));
				buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_ARGB8888);
				wl_shm_pool_destroy(pool);
			}
			close(fd);
			if (!buffer) return false;
			w = width;
			h = height;
			static const wl_buffer_listener listener = {
				[](void *data, wl_buffer*) {
					auto &slot = *static_cast<Buffer*>(data);
					slot.busy = false;
					if (slot.owner->_repaint && slot.owner->host) {
						slot.owner->_repaint = false;
						slot.owner->host->Invalidate(PET_VIEW);
					}
				},
			};
			wl_buffer_add_listener(buffer, &listener, this);
			return true;
		}
	};
	ShellMargins geometryMargins() const {
		if (maximized) return {};
		return { int(margins.left * zoom), int(margins.top * zoom),
			int(margins.right * zoom), int(margins.bottom * zoom) };
	}
	void lost() {
		_lost = true;
		callbacks.close();
	}
	void bind(wl_registry *r, uint32_t name, std::string_view iface, uint32_t version) {
		const auto bind = [&](const wl_interface &i, uint32_t cap) {
			return wl_registry_bind(r, name, &i, std::min(version, cap));
		};
		if (iface == "wl_compositor") _compositor = static_cast<wl_compositor*>(bind(wl_compositor_interface, 4));
		else if (iface == "wl_shm") _shm = static_cast<wl_shm*>(bind(wl_shm_interface, 1));
		else if (iface == "wl_seat" && !_seat) _seat = static_cast<wl_seat*>(bind(wl_seat_interface, 3));
		else if (iface == "xdg_wm_base") _wm = static_cast<xdg_wm_base*>(bind(xdg_wm_base_interface, 1));
		else if (iface == "wp_viewporter") _viewports = static_cast<wp_viewporter*>(bind(wp_viewporter_interface, 1));
		else if (iface == "wp_fractional_scale_manager_v1") _fractions = static_cast<wp_fractional_scale_manager_v1*>(bind(wp_fractional_scale_manager_v1_interface, 1));
		else if (iface == "zwp_text_input_manager_v3") _inputs = static_cast<zwp_text_input_manager_v3*>(bind(zwp_text_input_manager_v3_interface, 1));
	}
	void setupSeat() {
		_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		static const wl_seat_listener listener = {
			[](void *data, wl_seat *seat, uint32_t flags) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if ((flags & WL_SEAT_CAPABILITY_POINTER) && !self._pointer) {
					self._pointer = wl_seat_get_pointer(seat);
					self.setupPointer();
				} else if (!(flags & WL_SEAT_CAPABILITY_POINTER) && self._pointer) {
					wl_pointer_destroy(self._pointer);
					self._pointer = nullptr;
				}
				if ((flags & WL_SEAT_CAPABILITY_KEYBOARD) && !self._keyboard) {
					self._keyboard = wl_seat_get_keyboard(seat);
					self.setupKeyboard();
				} else if (!(flags & WL_SEAT_CAPABILITY_KEYBOARD) && self._keyboard) {
					wl_keyboard_destroy(self._keyboard);
					self._keyboard = nullptr;
				}
			},
			[](void*, wl_seat*, const char*) {},
		};
		wl_seat_add_listener(_seat, &listener, this);
	}
	void setupPointer() {
		static const wl_pointer_listener listener = {
			[](void *data, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
				auto &self = *static_cast<WaylandWindow*>(data);
				self._pointerSerial = serial;
				self.motion(x, y);
				self.cursor(self._cursor);
			},
			[](void *data, wl_pointer*, uint32_t, wl_surface*) {
				auto &self = *static_cast<WaylandWindow*>(data);
				self._pointerSerial = 0;
				if (self.host && !self.blocked) self.host->SendMouseMoveEvent(self._mouse, true);
			},
			[](void *data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
				static_cast<WaylandWindow*>(data)->motion(x, y);
			},
			[](void *data, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
				static_cast<WaylandWindow*>(data)->button(serial, button, state == WL_POINTER_BUTTON_STATE_PRESSED);
			},
			[](void *data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t distance) {
				auto &self = *static_cast<WaylandWindow*>(data);
				const auto amount = int(std::lround(-wl_fixed_to_double(distance) * 8.));
				if (self.host && !self.blocked) self.host->SendMouseWheelEvent(self._mouse,
					axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? amount : 0,
					axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? amount : 0);
			},
		};
		wl_pointer_add_listener(_pointer, &listener, this);
	}
	void motion(wl_fixed_t x, wl_fixed_t y) {
		_mouse.x = wl_fixed_to_int(x);
		_mouse.y = wl_fixed_to_int(y);
		if (host && !blocked) host->SendMouseMoveEvent(_mouse, false);
	}
	void button(uint32_t serial, uint32_t code, bool down) {
		if (blocked || (code != BTN_LEFT && code != BTN_RIGHT && code != BTN_MIDDLE)) return;
		if (down) callbacks.interaction();
		auto target = hit(_mouse.x, _mouse.y);
		if (down && code == BTN_LEFT && target != Hit::Content) {
			if (target == Hit::Move) xdg_toplevel_move(_toplevel, _seat, serial);
			else {
				const uint32_t edges[] = { 0, 0, 1, 2, 4, 8, 5, 9, 6, 10 };
				xdg_toplevel_resize(_toplevel, _seat, serial, edges[int(target)]);
			}
			return;
		}
		const auto flag = code == BTN_LEFT ? EVENTFLAG_LEFT_MOUSE_BUTTON
			: code == BTN_MIDDLE ? EVENTFLAG_MIDDLE_MOUSE_BUTTON : EVENTFLAG_RIGHT_MOUSE_BUTTON;
		if (down) _mouse.modifiers |= flag;
		else _mouse.modifiers &= ~flag;
		if (host) host->SendMouseClickEvent(_mouse, code == BTN_LEFT ? MBT_LEFT
			: code == BTN_MIDDLE ? MBT_MIDDLE : MBT_RIGHT, !down, 1);
	}
	void setupKeyboard() {
		static const wl_keyboard_listener listener = {
			[](void *data, wl_keyboard*, uint32_t format, int fd, uint32_t length) {
				auto &self = *static_cast<WaylandWindow*>(data);
				auto bytes = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, fd, 0);
				if (bytes != MAP_FAILED) {
					if (self._xkb && format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && length) {
						if (self._xkbState) xkb_state_unref(self._xkbState);
						if (self._keymap) xkb_keymap_unref(self._keymap);
						self._keymap = xkb_keymap_new_from_buffer(self._xkb, static_cast<char*>(bytes),
							length - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
						self._xkbState = self._keymap ? xkb_state_new(self._keymap) : nullptr;
					}
					munmap(bytes, length);
				}
				close(fd);
			},
			[](void *data, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if (self.host) self.host->SetFocus(!self.blocked);
			},
			[](void *data, wl_keyboard*, uint32_t, wl_surface*) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if (self.host) self.host->SetFocus(false);
			},
			[](void *data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if (!self._xkbState || self.blocked) return;
				const auto code = key + 8;
				const auto down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
				char text[128] = {};
				xkb_state_key_get_utf8(self._xkbState, code, text, sizeof(text));
				if (down) self.callbacks.interaction();
				self.key(xkb_state_key_get_one_sym(self._xkbState, code), code, self._mouse.modifiers, down, text);
			},
			[](void *data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if (!self._xkbState) return;
				xkb_state_update_mask(self._xkbState, depressed, latched, locked, 0, 0, group);
				const auto mod = [&](const char *name, int flag) {
					if (xkb_state_mod_name_is_active(self._xkbState, name, XKB_STATE_MODS_EFFECTIVE) > 0) self._mouse.modifiers |= flag;
					else self._mouse.modifiers &= ~flag;
				};
				mod(XKB_MOD_NAME_SHIFT, EVENTFLAG_SHIFT_DOWN);
				mod(XKB_MOD_NAME_CTRL, EVENTFLAG_CONTROL_DOWN);
				mod(XKB_MOD_NAME_ALT, EVENTFLAG_ALT_DOWN);
			},
		};
		wl_keyboard_add_listener(_keyboard, &listener, this);
	}
	void setupText() {
		_text = zwp_text_input_manager_v3_get_text_input(_inputs, _seat);
		static const zwp_text_input_v3_listener listener = {
			[](void *data, zwp_text_input_v3*, wl_surface*) {
				auto &self = *static_cast<WaylandWindow*>(data);
				self._textFocus = true;
				self.textInput(self._editable);
			},
			[](void *data, zwp_text_input_v3*, wl_surface*) {
				static_cast<WaylandWindow*>(data)->_textFocus = false;
			},
			[](void *data, zwp_text_input_v3*, const char *text, int32_t, int32_t) {
				static_cast<WaylandWindow*>(data)->_preedit = text ? text : "";
			},
			[](void *data, zwp_text_input_v3*, const char *text) {
				static_cast<WaylandWindow*>(data)->_commit = text ? text : "";
			},
			[](void*, zwp_text_input_v3*, uint32_t, uint32_t) {},
			[](void *data, zwp_text_input_v3*, uint32_t) {
				auto &self = *static_cast<WaylandWindow*>(data);
				if (self.host && !self.blocked) {
					if (!self._commit.empty()) self.host->ImeCommitText(self._commit, CefRange::InvalidRange(), 0);
					if (!self._preedit.empty()) self.host->ImeSetComposition(self._preedit, {},
						CefRange::InvalidRange(), CefRange(0, CefString(self._preedit).length()));
					else self.host->ImeCancelComposition();
				}
				self._preedit.clear();
				self._commit.clear();
			},
		};
		zwp_text_input_v3_add_listener(_text, &listener, this);
	}

	wl_display *_display = nullptr;
	wl_registry *_registry = nullptr;
	wl_compositor *_compositor = nullptr;
	wl_shm *_shm = nullptr;
	wl_surface *_surface = nullptr;
	wl_surface *_cursorSurface = nullptr;
	wl_cursor_theme *_theme = nullptr;
	wl_seat *_seat = nullptr;
	wl_keyboard *_keyboard = nullptr;
	wl_pointer *_pointer = nullptr;
	xdg_wm_base *_wm = nullptr;
	xdg_surface *_shell = nullptr;
	xdg_toplevel *_toplevel = nullptr;
	wp_viewporter *_viewports = nullptr;
	wp_viewport *_viewport = nullptr;
	wp_fractional_scale_manager_v1 *_fractions = nullptr;
	wp_fractional_scale_v1 *_fractional = nullptr;
	zwp_text_input_manager_v3 *_inputs = nullptr;
	zwp_text_input_v3 *_text = nullptr;
	xkb_context *_xkb = nullptr;
	xkb_keymap *_keymap = nullptr;
	xkb_state *_xkbState = nullptr;
	std::array<Buffer, 3> _buffers;
	CefMouseEvent _mouse;
	cef_cursor_type_t _cursor = CT_POINTER;
	uint32_t _pointerSerial = 0;
	bool _lost = false;
	bool _configured = false;
	bool _visible = false;
	bool _fullscreen = false;
	bool _repaint = false;
	bool _editable = false;
	bool _textFocus = false;
	std::string _preedit;
	std::string _commit;

};

} // namespace

std::unique_ptr<NativeWindow> CreateWaylandWindow(CefSize size, ShellMargins margins, ShellCallbacks callbacks) {
	auto result = std::make_unique<WaylandWindow>();
	result->size = size;
	result->margins = margins;
	result->callbacks = std::move(callbacks);
	return result->open() ? std::move(result) : nullptr;
}

} // namespace Webview::CefHelper
