// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "../webview_linux_cef_storage.h"
#include "channel.h"
#include "data_resource.h"
#include "dlopen_cef.h"
#include "native_window.h"
#include "renderer.h"

#include "include/views/cef_browser_view.h"
#include "include/views/cef_window.h"
#include "include/views/cef_window_delegate.h"
#include "include/wrapper/cef_stream_resource_handler.h"
#include "include/cef_devtools_message_observer.h"
#include "include/cef_parser.h"
#include "include/cef_request_context.h"
#include "include/cef_scheme.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <unistd.h>

namespace Webview::CefHelper {
namespace {

using Clock = std::chrono::steady_clock;
using Browser = CefRefPtr<CefBrowser>;
using Frame = CefRefPtr<CefFrame>;
using Request = CefRefPtr<CefRequest>;

Dictionary Fields() {
	return CefDictionaryValue::Create();
}

class Session final {
public:
	explicit Session(Channel &channel) : channel(channel) {
	}

	void event(int id, const char *op, Dictionary args = Fields()) {
		args->SetString("kind", "event");
		args->SetString("op", op);
		args->SetInt("id", id);
		channel.send(args);
	}

	void request(int id, const char *op, Dictionary args, std::function<void(Packet)> done) {
		const auto serial = ++_serial;
		args->SetString("kind", "rpc");
		args->SetString("op", op);
		args->SetInt("id", id);
		args->SetInt("reqId", serial);
		if (channel.send(args)) {
			_pending.emplace(serial, std::move(done));
		} else {
			done({});
		}
	}
	void failPending() {
		auto pending = std::move(_pending);
		_pending.clear();
		for (auto &[reqId, done] : pending) {
			done({});
		}
	}
	void reply(Packet packet) {
		auto node = _pending.extract(packet.json->GetInt("reqId"));
		if (!node.empty()) node.mapped()(std::move(packet));
	}
	Dictionary call(int id, const char *op, Dictionary args) {
		const auto serial = ++_serial;
		args->SetString("kind", "rpc");
		args->SetString("op", op);
		args->SetInt("id", id);
		args->SetInt("reqId", serial);
		channel.send(args);
		const auto deadline = Clock::now() + std::chrono::seconds(15);
		while (channel.connected() && Clock::now() < deadline) {
			if (!channel.readable(1000)) continue;
			auto packet = channel.receive();
			if (!packet.json) {
				break;
			} else if (packet.json->GetString("kind") == "reply") {
				if (packet.json->GetInt("reqId") == serial) {
					return packet.json;
				}
				reply(std::move(packet));
			} else {
				deferred.push_back(std::move(packet));
			}
		}
		return Fields();
	}

	Channel &channel;
	std::deque<Packet> deferred;
private:
	int _serial = 0;
	std::map<int, std::function<void(Packet)>> _pending;

};

bool IsForwardableScheme(const CefString &scheme) {
	return scheme == "http"
		|| scheme == "https"
		|| scheme == "tg"
		|| scheme == "ton"
		|| scheme == "tonsite"
		|| scheme == "mailto";
}

class ContextHandler final : public CefRequestContextHandler {
public:
	ContextHandler(bool restricted, bool thirdParty) : _restricted(restricted), _thirdParty(thirdParty) {
	}
	void OnRequestContextInitialized(CefRefPtr<CefRequestContext> context) override {
		if (_restricted) {
			context->SetContentSetting({}, {}, CEF_CONTENT_SETTING_TYPE_COOKIES, CEF_CONTENT_SETTING_VALUE_BLOCK);
		}
		auto mode = CefValue::Create();
		mode->SetInt(_thirdParty && !_restricted ? 0 : 1);
		CefString error;
		context->SetPreference("profile.cookie_controls_mode", mode, error);
	}
private:
	bool _restricted = false;
	bool _thirdParty = false;
	IMPLEMENT_REFCOUNTING(ContextHandler);

};

class Instance final
: public CefClient
, public CefLifeSpanHandler
, public CefRenderHandler
, public CefRequestHandler
, public CefResourceRequestHandler
, public CefDisplayHandler
, public CefLoadHandler
, public CefJSDialogHandler
, public CefDevToolsMessageObserver
, public CefPermissionHandler
, public CefSchemeHandlerFactory
, public CefDialogHandler
, public CefDownloadHandler
, public CefContextMenuHandler
, public CefWindowDelegate {
public:
	Instance(Session &session, int id, Dictionary config)
	: _session(session), _id(id), _config(config->Copy(false)), _dataHost("view-" + std::to_string(id)) {
	}

	bool create(CefRefPtr<CefRequestContext> context) {
		_context = context;
		auto ok = false;
		if (_config->GetInt("mode") == 1 && _config->GetInt("windowStyle") == 1) {
			const auto size = initialSize();
			const ShellMargins margins{ _config->GetInt("marginLeft"), _config->GetInt("marginTop"),
				_config->GetInt("marginRight"), _config->GetInt("marginBottom") };
			ShellCallbacks callbacks{
				.close = [this] { command("destroy", Fields()); },
				.resize = [this] {
					if (!_native) return;
					if (_browser) {
						_browser->GetHost()->NotifyScreenInfoChanged();
						_browser->GetHost()->WasResized();
						_browser->GetHost()->Invalidate(PET_VIEW);
					}
					windowState(_native->size, _native->handle());
				},
				.interaction = [this] { if (_interaction) event("interaction"); },
				.fullscreen = [this](bool value) { fullscreenChanged(value); },
			};
			_native = std::getenv("WAYLAND_DISPLAY")
				? CreateWaylandWindow(size, margins, callbacks)
				: CreateX11Window(size, margins, callbacks, std::max(1., _config->GetDouble("deviceScale")));
			if (_native) {
				created(_native->handle());
				windowState(size, _native->handle());
				ok = true;
			}
		} else if (_config->GetInt("mode") == 2) {
			created(0);
			ok = true;
		} else {
			ok = bool(CefWindow::CreateTopLevelWindow(this));
		}
		if (!ok) {
			_context = nullptr;
			return false;
		}
		_context->RegisterSchemeHandlerFactory("desktopappresource", _dataHost, this);
		return true;
	}

	void created(unsigned long handle) {
		auto args = Fields();
		args->SetBool("ok", true);
		args->SetDouble("winId", double(handle));
		event("created", args);
	}

	bool startBrowser() {
		_starting = true;
		auto extra = Fields();
		extra->SetList("scripts", _scripts);
		extra->SetBool("transparent", bool(_native));
		CefBrowserSettings settings;
		settings.background_color = _native ? 0 : color();
		settings.windowless_frame_rate = 60;
		if (restricted()) {
			settings.local_storage = STATE_DISABLED;
			settings.image_loading = STATE_DISABLED;
			settings.webgl = STATE_DISABLED;
			settings.javascript_access_clipboard = STATE_DISABLED;
			settings.javascript_dom_paste = STATE_DISABLED;
		}
		if (!_window) {
			CefWindowInfo info;
			info.SetAsWindowless(_native ? _native->handle() : 0);
			return CefBrowserHost::CreateBrowser(info, this, "about:blank",
				settings, extra, _context);
		}
		_view = CefBrowserView::CreateBrowserView(this, "about:blank", settings,
			extra, _context, nullptr);
		if (!_view) return false;
		_view->SetBackgroundColor(color());
		_window->AddChildView(_view);
		return true;
	}

	cef_color_t color() const {
		return CefColorSetARGB(255, _config->GetInt("r"),
			_config->GetInt("g"), _config->GetInt("b"));
	}

	void command(const CefString &op, Dictionary args) {
		if ((_scriptPending || (_browser && !_initialDocumentReady)) && op != "destroy") {
			_commands.emplace_back(op, args);
			return;
		}
		if (!_browser) {
			if (op == "destroy") {
				_closing = true;
				if (!_starting) {
					if (_window) _window->Close();
					close();
				}
			} else if (!_starting && (op == "init" || op == "initAllFrames")) {
				auto script = Fields();
				script->SetString("source", args->GetString("js"));
				script->SetBool("allFrames", op == "initAllFrames");
				_scripts->SetDictionary(_scripts->GetSize(), script);
			} else {
				_commands.emplace_back(op, args);
				if (!_starting && (op == "navigate" || op == "loadHtml" || op == "eval"
					|| op == "navigateToData" || op == "reload") && !startBrowser()) close();
			}
			return;
		}
		const auto frame = _browser->GetMainFrame();
		const auto host = _browser->GetHost();
		if (op == "destroy") {
			host->CloseBrowser(true);
		} else if (op == "navigate") {
			const auto url = args->GetString("url");
			CefURLParts parts;
			if (!CefParseURL(url, parts)) return;
			const auto scheme = CefString(&parts.scheme);
			if (scheme == "http" || scheme == "https") {
				frame->LoadURL(url);
			} else if (!restricted() && IsForwardableScheme(scheme)) {
				navigation(url, false);
			}
		} else if (op == "navigateToData") {
			frame->LoadURL("desktopappresource://" + _dataHost + "/" + args->GetString("dataId").ToString());
		} else if (op == "loadHtml") {
			const auto url = args->GetString("baseUrl");
			CefURLParts parts;
			if (!CefParseURL(url, parts)
				|| (CefString(&parts.scheme) != "http" && CefString(&parts.scheme) != "https")
				|| (restricted() && !sameOrigin(url))) {
				return;
			}
			{
				std::lock_guard lock(_mutex);
				_htmlUrl = CefString(&parts.spec).ToString();
				_html = args->GetString("html").ToString();
			}
			frame->LoadURL(url);
		} else if (op == "reload") {
			_browser->Reload();
		} else if (op == "eval") {
			frame->ExecuteJavaScript(args->GetString("js"), frame->GetURL(), 1);
		} else if (op == "init" || op == "initAllFrames") {
			auto script = args->GetString("js").ToString();
			if (op == "init") {
				script = "if (window === top) {\n" + script + "\n}";
			}
			auto params = Fields();
			params->SetString("source", script);
			_scriptPending = host->ExecuteDevToolsMethod(0, "Page.addScriptToEvaluateOnNewDocument", params);
		} else if (op == "setInteraction") {
			_interaction = args->GetBool("enabled");
		} else if (op == "setVisible" && _native) {
			const auto visible = args->GetBool("visible");
			_native->show(visible);
			host->WasHidden(!visible);
		} else if (op == "setFullscreen" && _native) {
			_native->fullscreen(args->GetBool("fullscreen"));
		} else if (op == "setInputBlocked" && _native) {
			_native->blocked = args->GetBool("blocked");
			host->SetFocus(!_native->blocked);
		} else if (op == "focus") {
			if (_native) _native->focus();
			host->SetFocus(true);
			if (_window) _window->Activate();
		} else if (op == "setVisible" && _window) {
			if (args->GetBool("visible")) _window->Show();
			else _window->Hide();
		} else if (op == "setFullscreen" && _window) {
			_window->SetFullscreen(args->GetBool("fullscreen"));
		} else if (op == "setInputBlocked" && _view) {
			_view->SetEnabled(!args->GetBool("blocked"));
		} else if (op == "resize" && _window) {
			_window->SetSize({ args->GetInt("w"), args->GetInt("h") });
		} else if (op == "setOpaqueBg") {
			auto color = Fields();
			for (const auto component : { "r", "g", "b" }) {
				color->SetInt(component, args->GetInt(component));
				_config->SetInt(component, args->GetInt(component));
			}
			color->SetDouble("a", _native ? 0. : 1.);
			auto params = Fields();
			params->SetDictionary("color", color);
			host->ExecuteDevToolsMethod(0, "Emulation.setDefaultBackgroundColorOverride", params);
			if (_view && _window) {
				_view->SetBackgroundColor(this->color());
				_window->SetBackgroundColor(this->color());
			}
		} else if (op == "refreshHistory") {
			history();
		} else if (op == "a11y") {
			host->SetAccessibilityState(args->GetBool("active") ? STATE_ENABLED : STATE_DISABLED);
		} else if (op == "setZoom") {
			const auto zoom = std::max(1, args->GetInt("zoom"));
			if (_native) _native->zoom = zoom / 100.;
			host->SetZoomLevel(std::log(zoom / 100.) / std::log(1.2));
			updateZoom();
		}
	}

	CefRefPtr<CefResourceHandler> Create(Browser browser, Frame,
			const CefString &, Request request) override {
		CefURLParts parts;
		if (!browser || browser->GetIdentifier() != _browserId || !CefParseURL(request->GetURL(), parts)
			|| CefString(&parts.host) != _dataHost) {
			return nullptr;
		}
		auto path = CefString(&parts.path).ToString();
		if (path.starts_with('/')) path.erase(0, 1);
		if (parts.query.length) path += "?" + CefString(&parts.query).ToString();
		if (!restricted()) {
			if (auto resource = RedirectToHost(_config->GetString("dataRequestRedirectHost"), path)) return resource;
		}
		if (!_config->GetBool("hasDataRequest")) return nullptr;
		return DataResource(path, [self = CefRefPtr<Instance>(this)](
				Dictionary args, std::function<void(Packet)> reply) {
			if (self->_closed) reply({});
			else self->_session.request(self->_id, "dataRequest", args, std::move(reply));
		});
	}
	bool matches(const CefStorage::Owner &owner) const {
		return (owner.path.empty() || _config->GetString("userDataPath") == owner.path)
			&& (owner.token.empty() || _config->GetString("userDataToken") == owner.token);
	}
	bool closed() const { return _closed; }
	CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
	CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
	CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
	CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
	CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
	CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }

	CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
	CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
	CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }
	CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
	bool OnRequestMediaAccessPermission(Browser, Frame, const CefString &,
			uint32_t flags, CefRefPtr<CefMediaAccessCallback> callback) override {
		constexpr auto audio = CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE;
		constexpr auto video = CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE;
		if (!flags || (flags & ~(audio | video))) {
			callback->Cancel();
		} else {
			permission(flags == audio ? 0 : flags == video ? 1 : 2, [callback, flags](bool allow) {
				callback->Continue(allow ? flags : 0);
			});
		}
		return true;
	}
	bool OnShowPermissionPrompt(Browser, uint64_t, const CefString &,
			uint32_t flags, CefRefPtr<CefPermissionPromptCallback> callback) override {
		if (flags == CEF_PERMISSION_TYPE_GEOLOCATION) {
			permission(3, [callback](bool allow) {
				callback->Continue(allow ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
			});
		} else {
			callback->Continue(CEF_PERMISSION_RESULT_DENY);
		}
		return true;
	}
	bool OnBeforeDownload(Browser, CefRefPtr<CefDownloadItem>, const CefString &,
			CefRefPtr<CefBeforeDownloadCallback> callback) override {
		if (!restricted() && _config->GetInt("mode") != 2) callback->Continue("", true);
		return true;
	}
	bool OnFileDialog(Browser, FileDialogMode, const CefString &, const CefString &,
			const std::vector<CefString> &, const std::vector<CefString> &,
			const std::vector<CefString> &, CefRefPtr<CefFileDialogCallback> callback) override {
		if (!restricted() && _config->GetInt("mode") != 2) return false;
		callback->Cancel();
		return true;
	}
	void OnBeforeContextMenu(Browser, Frame, CefRefPtr<CefContextMenuParams>,
			CefRefPtr<CefMenuModel> menu) override {
		menu->Clear();
		menu->AddItem(MENU_ID_COPY, "Copy");
		if (!restricted() && _config->GetBool("debug")) menu->AddItem(MENU_ID_USER_FIRST, "Inspect");
	}
	bool OnContextMenuCommand(Browser browser, Frame, CefRefPtr<CefContextMenuParams> params,
			int id, EventFlags) override {
		if (id != MENU_ID_USER_FIRST || restricted() || !_config->GetBool("debug")) return false;
		browser->GetHost()->ShowDevTools(CefWindowInfo(), nullptr, CefBrowserSettings(),
			{ params->GetXCoord(), params->GetYCoord() });
		return true;
	}
	void OnWindowCreated(CefRefPtr<CefWindow> window) override {
		_window = window;
		window->SetBackgroundColor(color());
		window->Show();
		created(window->GetWindowHandle());
	}
	void OnWindowDestroyed(CefRefPtr<CefWindow>) override {
		if (!_starting) close();
		_window = nullptr;
		_view = nullptr;
	}
	CefRect GetInitialBounds(CefRefPtr<CefWindow>) override {
		const auto size = initialSize();
		return { 0, 0, size.width, size.height };
	}
	bool GetLinuxWindowProperties(CefRefPtr<CefWindow>, CefLinuxWindowProperties &properties) override {
		CefString(&properties.wayland_app_id) = "desktop-webview-" + std::to_string(_id);
		return true;
	}
	bool IsFrameless(CefRefPtr<CefWindow>) override {
		return _config->GetInt("windowStyle") == 1 || !_config->GetInt("mode");
	}
	void GetViewRect(Browser, CefRect &rect) override {
		const auto size = _native ? _native->size : initialSize();
		rect = { 0, 0, size.width, size.height };
	}
	bool GetScreenInfo(Browser, CefScreenInfo &info) override {
		if (!_native) return false;
		info.device_scale_factor = _native->scale;
		info.rect = info.available_rect = { 0, 0, _native->size.width, _native->size.height };
		return true;
	}
	void OnPopupShow(Browser browser, bool visible) override {
		_popup.clear();
		if (!visible && _native) browser->GetHost()->Invalidate(PET_VIEW);
	}
	void OnPopupSize(Browser, const CefRect &rect) override {
		_popupBounds = rect;
	}
	void OnPaint(Browser browser, PaintElementType type, const RectList &, const void *buffer, int w, int h) override {
		if (!_native || w <= 0 || h <= 0) return;
		const auto pixels = static_cast<const uint32_t*>(buffer);
		if (type == PET_POPUP) {
			_popup.assign(pixels, pixels + size_t(w) * h);
			_popupSize = { w, h };
			browser->GetHost()->Invalidate(PET_VIEW);
			return;
		}
		if (_popup.empty()) {
			_native->paint(buffer, w, h);
			return;
		}
		auto composite = std::vector<uint32_t>(pixels, pixels + size_t(w) * h);
		const auto x = int(std::lround(_popupBounds.x * _native->scale));
		const auto y = int(std::lround(_popupBounds.y * _native->scale));
		const auto start = std::max(0, -x);
		const auto end = std::min(_popupSize.width, w - x);
		if (start < end) {
			for (auto row = std::max(0, -y); row < std::min(_popupSize.height, h - y); ++row) {
				std::copy_n(_popup.data() + size_t(row) * _popupSize.width + start, end - start,
					composite.data() + size_t(y + row) * w + (x + start));
			}
		}
		_native->paint(composite.data(), w, h);
	}
	void OnImeCompositionRangeChanged(Browser, const CefRange &, const RectList &bounds) override {
		if (_native && !bounds.empty()) _native->caret(bounds.back());
	}
	void OnVirtualKeyboardRequested(Browser, TextInputMode mode) override {
		if (_native) _native->textInput(mode != CEF_TEXT_INPUT_MODE_NONE);
	}
	bool OnCursorChange(Browser, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo &) override {
		if (_native) _native->cursor(type);
		auto args = Fields();
		const auto shape = type == CT_HAND ? 13 : type == CT_IBEAM ? 4 : type == CT_CROSS ? 2 : 0;
		args->SetInt("shape", shape);
		event("cursor", args);
		return bool(_native);
	}
	void OnWindowBoundsChanged(CefRefPtr<CefWindow> window, const CefRect &bounds) override {
		windowState({bounds.width, bounds.height}, window->GetWindowHandle());
	}
	void OnAfterCreated(Browser browser) override {
		_browser = browser;
		_browserId = browser->GetIdentifier();
		if (_native) _native->host = browser->GetHost();
		if (_closing) {
			browser->GetHost()->CloseBrowser(true);
			return;
		}
		_observer = browser->GetHost()->AddDevToolsMessageObserver(this);
		browser->GetHost()->ExecuteDevToolsMethod(0, "Page.enable", nullptr);

		if (std::getenv("TD_CEF_A11Y_ACTIVE")) {
			browser->GetHost()->SetAccessibilityState(STATE_ENABLED);
		}
	}
	void OnDevToolsMethodResult(Browser browser, int id, bool success, const void*, size_t) override {
		if (id != _scriptPending) return;
		_scriptPending = 0;
		if (!success) {
			browser->GetHost()->CloseBrowser(true);
			return;
		}
	}
	void drain() {
		if (_native && !_closing && !_closed) _native->dispatch();
		while (_initialDocumentReady && _browser && !_closing && !_commands.empty() && !_scriptPending) {
			auto [op, args] = std::move(_commands.front());
			_commands.pop_front();
			command(op, args);
		}
	}
	void OnBeforeClose(Browser) override {
		close();
	}
	void close() {
		if (_closed) return;
		_browserId = -1;
		if (_native) _native->host = nullptr;
		_native.reset();
		_observer = nullptr;
		_closed = true;
		if (_context) {
			_context->RegisterSchemeHandlerFactory("desktopappresource", _dataHost, nullptr);
			_context = nullptr;
		}
		_browser = nullptr;
		_view = nullptr;
		_window = nullptr;
		event("extClose");
	}
	bool OnBeforeBrowse(Browser, Frame frame, Request request, bool, bool) override {
		const auto url = request->GetURL();
		if (url == "about:blank") return restricted() && !frame->IsMain();
		CefURLParts parts;
		if (!CefParseURL(url, parts)) return true;
		const auto scheme = CefString(&parts.scheme);
		const auto web = scheme == "http" || scheme == "https";
		const auto local = scheme == "desktopappresource" && CefString(&parts.host) == _dataHost;
		if (restricted()) {
			std::lock_guard lock(_mutex);
			return !frame->IsMain() || !(local || (sameOrigin(url) && url == _htmlUrl));
		}
		if (local) return false;
		if (!frame->IsMain()) {
			return !(web || scheme == "blob" || scheme == "data"
				|| url == "about:blank");
		}
		if (!IsForwardableScheme(scheme)) return true;
		return !navigation(url, false) || !web;
	}
	bool OnBeforePopup(Browser, Frame, int, const CefString &url,
			const CefString &, cef_window_open_disposition_t, bool, const CefPopupFeatures &,
			CefWindowInfo &, CefRefPtr<CefClient> &, CefBrowserSettings &,
			Dictionary &, bool*) override {
		if (!restricted()) {
			CefURLParts parts;
			if (CefParseURL(url, parts) && IsForwardableScheme(CefString(&parts.scheme))) {
				navigation(url, true);
			}
		}
		return true;
	}
	CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
			Browser, Frame, Request, bool, bool, const CefString &, bool &) override {
		return this;
	}
	cef_return_value_t OnBeforeResourceLoad(Browser, Frame, Request request,
			CefRefPtr<CefCallback>) override {
		if (!restricted()) return RV_CONTINUE;
		CefURLParts parts;
		if (CefParseURL(request->GetURL(), parts)
			&& CefString(&parts.scheme) == "desktopappresource"
			&& CefString(&parts.host) == _dataHost) return RV_CONTINUE;
		return sameOrigin(request->GetURL()) ? RV_CONTINUE : RV_CANCEL;
	}
	CefRefPtr<CefResourceHandler> GetResourceHandler(Browser, Frame frame,
			Request request) override {
		std::lock_guard lock(_mutex);
		if (!frame || !frame->IsMain() || request->GetResourceType() != RT_MAIN_FRAME
			|| _htmlUrl.empty() || request->GetURL() != _htmlUrl) return nullptr;
		const auto stream = CefStreamReader::CreateForData(_html.data(), _html.size());
		CefResponse::HeaderMap headers;
		headers.emplace("Content-Type", "text/html; charset=utf-8");
		if (restricted()) headers.emplace("Content-Security-Policy", _config->GetString("restrictedContentSecurityPolicy"));
		return new CefStreamResourceHandler(200, "OK", "text/html", headers, stream);
	}
	void OnProtocolExecution(Browser, Frame, Request, bool &allow) override {
		allow = false;
	}
	bool OnProcessMessageReceived(Browser, Frame frame, CefProcessId source,
			CefRefPtr<CefProcessMessage> message) override {
		if (!frame->IsMain() || source != PID_RENDERER || message->GetName() != "notify") return false;
		const auto text = message->GetArgumentList()->GetString(0);
		if (shellRegions(text, frame->GetURL())) return true;
		auto args = Fields();
		args->SetString("text", text);
		args->SetString("sourceUrl", frame->GetURL());
		event("message", args);
		return true;
	}
	bool OnJSDialog(Browser, const CefString &url, JSDialogType type,
			const CefString &text, const CefString &value,
			CefRefPtr<CefJSDialogCallback> callback, bool &) override {
		auto args = Fields();
		args->SetInt("type", type);
		args->SetString("text", text);
		args->SetString("value", value);
		args->SetString("url", url);
		if (restricted()) {
			callback->Continue(false, "");
		} else {
			_session.request(_id, "dialog", args, [callback](Packet reply) {
				callback->Continue(reply.json && reply.json->GetBool("accepted"),
					reply.json ? reply.json->GetString("text") : CefString());
			});
		}
		return true;
	}
	void OnLoadStart(Browser, Frame frame, TransitionType) override {
		if (_initialDocumentReady && frame->IsMain()) {
			_loadFailed = false;
			event("navStart");
		}
	}
	void OnLoadEnd(Browser, Frame frame, int status) override {
		if (!frame->IsMain()) return;
		if (!_initialDocumentReady) {
			_initialDocumentReady = true;
			return;
		}
		auto args = Fields();
		if (_loadFailed) return;
		args->SetBool("success", status < 400);
		event("navDone", args);
		history();
	}
	void OnLoadError(Browser, Frame frame, ErrorCode error, const CefString &, const CefString &) override {
		if (!_initialDocumentReady || !frame->IsMain() || error == ERR_ABORTED) return;
		_loadFailed = true;
		auto args = Fields();
		args->SetBool("success", false);
		event("navDone", args);
		history();
	}
	void OnTitleChange(Browser, const CefString &title) override {
		_title = title;
		if (_window) _window->SetTitle(title);
		if (_native) _native->title(title.ToString());
		history();
	}
	void OnFullscreenModeChange(Browser, bool fullscreen) override {
		if (_native) _native->fullscreen(fullscreen);
		else if (_window) _window->SetFullscreen(fullscreen);
		fullscreenChanged(fullscreen);
	}
	void fullscreenChanged(bool fullscreen) {
		auto args = Fields();
		args->SetBool("fullscreen", fullscreen);
		event("fullscreenChanged", args);
	}
	void OnRenderProcessTerminated(Browser browser, TerminationStatus, int,
			const CefString &) override {
		const auto now = Clock::now();
		while (!_crashes.empty() && _crashes.front() + std::chrono::seconds(30) < now) {
			_crashes.pop_front();
		}
		if (_crashes.size() < 3) {
			_crashes.push_back(now);
			browser->Reload();
		}
	}

private:
	CefSize initialSize() const {
		const auto w = _config->GetInt("initialWidth"), h = _config->GetInt("initialHeight");
		return { w > 0 ? w : 800, h > 0 ? h : 600 };
	}
	void windowState(CefSize size, unsigned long handle) {
		auto args = Fields();
		args->SetInt("w", size.width);
		args->SetInt("h", size.height);
		args->SetDouble("x11WinId", double(handle));
		event("extWindowState", args);
	}
	bool shellRegions(const CefString &text, const CefString &url) {
		if (!_native) return false;
		auto value = CefParseJSON(text, JSON_PARSER_RFC);
		if (!value || value->GetType() != VTYPE_DICTIONARY) return false;
		auto args = value->GetDictionary();
		if (args->GetString("eventType") != "shell_set_drag_regions") return false;
		CefURLParts parts;
		if (!CefParseURL(url, parts) || CefString(&parts.origin) != "https://web.telegram.org/"
			|| args->GetString("source") != "shell" || args->GetString("origin") != "https://web.telegram.org"
			|| args->GetString("type") != "tdesktop_external_bot_webapp"
			|| _config->GetString("shellMessageToken").empty()
			|| args->GetString("token") != _config->GetString("shellMessageToken")) return true;
		const auto data = args->GetDictionary("eventData");
		if (!data) return true;
		std::vector<CefDraggableRegion> regions;
		for (const auto key : { "drag", "noDrag" }) {
			const auto list = data->GetList(key);
			if (!list || list->GetSize() > 4096) return true;
			for (size_t i = 0; i < list->GetSize(); ++i) {
				const auto row = list->GetList(i);
				if (!row || row->GetSize() != 4) return true;
				int coords[4] = {};
				for (size_t j = 0; j != 4; ++j) {
					const auto type = row->GetType(j);
					if (type != VTYPE_INT && type != VTYPE_DOUBLE) return true;
					const auto v = type == VTYPE_INT ? row->GetInt(j) : row->GetDouble(j);
					if (std::abs(v) > 1000000) return true;
					coords[j] = int(std::round(v));
				}
				CefDraggableRegion region;
				region.draggable = std::string_view(key) == "drag";
				region.bounds = {coords[0], coords[1], coords[2], coords[3]};
				regions.push_back(region);
			}
		}
		_native->regions = std::move(regions);
		return true;
	}
	bool restricted() const {
		return !_config->GetString("restrictedOrigin").empty();
	}
	bool sameOrigin(const CefString &url) const {
		CefURLParts expected, actual;
		return CefParseURL(_config->GetString("restrictedOrigin"), expected)
			&& CefParseURL(url, actual)
			&& CefString(&actual.scheme) == "https"
			&& CefString(&actual.origin) == CefString(&expected.origin);
	}
	void permission(int type, std::function<void(bool)> done) {
		if (restricted() || !_config->GetBool("hasPermission")) {
			done(false);
			return;
		}
		auto args = Fields();
		args->SetInt("type", type);
		_session.request(_id, "permission", args, [done](Packet reply) {
			done(reply.json && reply.json->GetBool("allowed"));
		});
	}
	void event(const char *op, Dictionary args = Fields()) {
		_session.event(_id, op, args);
	}
	bool navigation(const CefString &url, bool popup) {
		if (!_config->GetBool("hasNavPolicy")) return true;
		auto args = Fields();
		args->SetString("url", url);
		args->SetBool("newWindow", popup);
		return _session.call(_id, "navPolicy", args)->GetBool("allowed");
	}
	void updateZoom() {
		const auto zoom = int(std::lround(100. * std::pow(1.2, _browser->GetHost()->GetZoomLevel())));
		if (zoom == _lastZoom) return;
		_lastZoom = zoom;
		if (_native) _native->zoom = zoom / 100.;
		auto args = Fields();
		args->SetInt("value", zoom);
		event("zoom", args);
	}
	void history() {
		if (!_browser) return;
		updateZoom();
		auto args = Fields();
		args->SetString("url", _browser->GetMainFrame()->GetURL());
		args->SetString("title", _title);
		args->SetBool("canGoBack", _browser->CanGoBack());
		args->SetBool("canGoForward", _browser->CanGoForward());
		event("historyState", args);
	}

	Session &_session;
	int _id = 0;
	Dictionary _config;
	const std::string _dataHost;
	CefRefPtr<CefRequestContext> _context;
	Browser _browser;
	CefRefPtr<CefRegistration> _observer;
	int _scriptPending = 0;
	int _lastZoom = 100;
	std::deque<std::pair<CefString, Dictionary>> _commands;
	CefRefPtr<CefBrowserView> _view;
	CefRefPtr<CefWindow> _window;
	std::unique_ptr<NativeWindow> _native;
	CefRect _popupBounds;
	CefSize _popupSize;
	std::vector<uint32_t> _popup;
	bool _interaction = false;
	std::atomic<int> _browserId = -1;
	CefString _title;
	std::mutex _mutex;
	std::string _htmlUrl;
	std::string _html;
	std::deque<Clock::time_point> _crashes;
	bool _closed = false;
	bool _closing = false;
	bool _starting = false;
	bool _initialDocumentReady = false;
	bool _loadFailed = false;
	CefRefPtr<CefListValue> _scripts = CefListValue::Create();
	IMPLEMENT_REFCOUNTING(Instance);

};

void Run(Channel &channel, const std::filesystem::path &root) {
	Session session(channel);
	std::map<int, CefRefPtr<Instance>> views;
	std::map<std::string, CefRefPtr<CefRequestContext>> contexts;
	auto idleSince = Clock::time_point();
	bool created = false;
	bool running = true;
	while (running && channel.connected()) {
		CefDoMessageLoopWork();
		for (const auto &[id, view] : views) view->drain();
		std::erase_if(views, [](const auto &entry) { return entry.second->closed(); });
		if (created && views.empty()) {
			if (idleSince == Clock::time_point()) idleSince = Clock::now();
			if (Clock::now() - idleSince >= std::chrono::seconds(2)) break;
		} else {
			idleSince = {};
		}
		Packet packet;
		if (!session.deferred.empty()) {
			packet = std::move(session.deferred.front());
			session.deferred.pop_front();
		} else if (channel.readable(8)) {
			packet = channel.receive();
		}
		if (!packet.json) continue;
		const auto args = packet.json;
		const auto op = args->GetString("op");
		const auto id = args->GetInt("id");
		if (args->GetString("kind") == "reply") {
			session.reply(std::move(packet));
		} else if (op == "shutdown") {
			running = false;
		} else if (op == "a11y") {
			for (const auto &[key, view] : views) view->command(op, args);
		} else if (op == "clearStorage" || op == "clearByPath" || op == "clearByToken" || op == "clearAll") {
			const CefStorage::Owner match{
				args->GetString("path").ToString(), args->GetString("token").ToString()
			};
			if ((op == "clearByPath" && match.path.empty()) || (op == "clearByToken" && match.token.empty())) continue;
			CefStorage::Invalidate(root, match);
			for (const auto &[key, view] : views) {
				if (view->matches(match)) view->command("destroy", Fields());
			}
			std::erase_if(contexts, [](const auto &item) {
				return std::filesystem::exists(std::filesystem::path(item.first) / ".webview-cleared");
			});
		} else if (op == "create") {
			const auto config = args->GetDictionary("config");
			if (!config || views.contains(id)) continue;
			const CefStorage::Owner owner{
				config->GetString("userDataPath").ToString(),
				config->GetString("userDataToken").ToString(),
			};
			auto profile = std::filesystem::path();
			const auto persistent = !owner.path.empty() && config->GetString("restrictedOrigin").empty();
			if (persistent) profile = CefStorage::Acquire(root, owner);
			CefRefPtr<CefRequestContext> context;
			if (!profile.empty()) context = contexts[profile.string()];
			if (!context && (!persistent || !profile.empty())) {
				CefRequestContextSettings settings;
				CefString(&settings.cache_path) = profile.string();
				settings.persist_session_cookies = persistent;
				context = CefRequestContext::CreateContext(settings, new ContextHandler(
					!config->GetString("restrictedOrigin").empty(), config->GetBool("allowThirdPartyCookies")));
				if (!profile.empty()) contexts[profile.string()] = context;
			}
			auto view = CefRefPtr<Instance>(new Instance(session, id, config));
			if (!context || !view->create(context)) {
				auto result = Fields();
				result->SetBool("ok", false);
				session.event(id, "created", result);
			} else {
				views.emplace(id, view);
				created = true;
			}
		} else if (const auto it = views.find(id); it != views.end()) {
			it->second->command(op, args);
		}
	}
	session.failPending();
	for (const auto &[id, view] : views) view->command("destroy", Fields());
	const auto shutdownDeadline = Clock::now() + std::chrono::seconds(5);
	while (!views.empty() && Clock::now() < shutdownDeadline) {
		CefDoMessageLoopWork();
		std::erase_if(views, [](const auto &entry) { return entry.second->closed(); });
		usleep(1000);
	}
	views.clear();
	contexts.clear();
}

} // namespace

int Run(int argc, char **argv) {
	const auto exe = std::filesystem::read_symlink("/proc/self/exe");
	const auto runtimeEnv = std::getenv("TD_CEF_RUNTIME_DIR");
	const auto runtime = (runtimeEnv && *runtimeEnv)
		? std::filesystem::path(runtimeEnv)
		: (exe.parent_path() / "cef-webview");
	if (!LoadLibCef(runtime)) return 1;
	const CefMainArgs args(argc, argv);
	const auto app = CreateApp();
	const auto code = CefExecuteProcess(args, app, nullptr);
	if (code >= 0) return code;
	const char *socketPath = nullptr;
	for (int i = 1; i < argc; ++i) {
		if (std::string_view(argv[i]) == "-cefwebviewhelper" && i + 1 < argc) {
			socketPath = argv[i + 1];
			break;
		}
	}
	if (!socketPath) return 1;
	Channel channel(socketPath);
	if (!channel.connected()) return 1;
	CefSettings settings;
	settings.windowless_rendering_enabled = true;
	const auto sandbox = std::getenv("TD_WEBVIEW_NO_SANDBOX");
	settings.no_sandbox = sandbox ? std::string_view(sandbox) == "1"
		: std::filesystem::exists("/.flatpak-info");
	CefString(&settings.browser_subprocess_path) = exe.string();
	CefString(&settings.resources_dir_path) = runtime.string();
	CefString(&settings.locales_dir_path) = (runtime / "locales").string();
	const auto configured = std::getenv("TD_CEF_CACHE_ROOT");
	auto root = configured ? std::string(configured) : std::string("/tmp/cef-webview-XXXXXX");
	std::error_code error;
	if (configured) {
		if (!std::filesystem::path(root).is_absolute()) return 1;
		std::filesystem::create_directories(root, error);
		if (error) return 1;
		std::filesystem::permissions(root, std::filesystem::perms::owner_all,
			std::filesystem::perm_options::replace, error);
		error.clear();
	} else if (!mkdtemp(root.data())) {
		return 1;
	}
	Webview::CefStorage::Lock lock(root);
	if (!lock) return 1;
	Webview::CefStorage::Purge(root);
	CefString(&settings.root_cache_path) = root;
	if (!CefInitialize(args, settings, app, nullptr)) return 1;
	Run(channel, root);
	CefShutdown();
	Webview::CefStorage::Purge(root);
	if (!configured) std::filesystem::remove_all(root, error);
	return 0;
}

} // namespace Webview::CefHelper
