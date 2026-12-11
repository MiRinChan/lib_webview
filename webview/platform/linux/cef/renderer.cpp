// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "renderer.h"

#include "include/cef_scheme.h"
#include "include/cef_v8.h"

#include <map>
#include <set>

namespace Webview::CefHelper {
namespace {

class Notify final : public CefV8Handler {
public:
	bool Execute(const CefString &, CefRefPtr<CefV8Value>,
			const CefV8ValueList &args, CefRefPtr<CefV8Value> &,
			CefString &) override {
		if (args.size() == 1 && args[0]->IsString()) {
			const auto context = CefV8Context::GetCurrentContext();
			const auto message = CefProcessMessage::Create("notify");
			message->GetArgumentList()->SetString(0, args[0]->GetStringValue());
			context->GetFrame()->SendProcessMessage(PID_BROWSER, message);
		}
		return true;
	}

private:
	IMPLEMENT_REFCOUNTING(Notify);

};

class App final : public CefApp, public CefRenderProcessHandler {
public:
	void OnBeforeCommandLineProcessing(const CefString &, CefRefPtr<CefCommandLine> command) override {
		if (std::getenv("WAYLAND_DISPLAY") && !command->HasSwitch("ozone-platform")) {
			command->AppendSwitchWithValue("ozone-platform", "wayland");
			command->AppendSwitch("enable-wayland-ime");
		}
		command->AppendSwitch("enable-smooth-scrolling");
		command->AppendSwitch("disable-popup-blocking");
	}
	CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override {
		return this;
	}
	void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) override {
		registrar->AddCustomScheme("desktopappresource",
			CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE
			| CEF_SCHEME_OPTION_FETCH_ENABLED | CEF_SCHEME_OPTION_CORS_ENABLED);
	}
	void OnBrowserCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDictionaryValue> info) override {
		if (info && info->GetBool("transparent")) _transparent.insert(browser->GetIdentifier());
		if (info && info->HasKey("scripts")) {
			_scripts.emplace(browser->GetIdentifier(), info->GetList("scripts")->Copy());
		}
	}
	void OnBrowserDestroyed(CefRefPtr<CefBrowser> browser) override {
		_scripts.erase(browser->GetIdentifier());
		_transparent.erase(browser->GetIdentifier());
	}
	void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
			CefRefPtr<CefV8Context> context) override {
		if (frame->IsMain()) {
			installBridge(context);
			if (_transparent.contains(browser->GetIdentifier())) {
				context->GetGlobal()->SetValue("TelegramDesktopWindowAlphaSupported",
					CefV8Value::CreateBool(true), V8_PROPERTY_ATTRIBUTE_READONLY);
			}
		}
		const auto it = _scripts.find(browser->GetIdentifier());
		if (it == _scripts.end()) return;
		for (size_t i = 0; i < it->second->GetSize(); ++i) {
			const auto script = it->second->GetDictionary(i);
			if (!frame->IsMain() && !script->GetBool("allFrames")) continue;
			CefRefPtr<CefV8Value> value;
			CefRefPtr<CefV8Exception> exception;
			context->Eval(script->GetString("source"), frame->GetURL(), 1, value, exception);
		}
	}
private:
	void installBridge(CefRefPtr<CefV8Context> context) {
		const auto global = context->GetGlobal();
		auto external = global->GetValue("external");
		if (!external || !external->IsObject()) {
			external = CefV8Value::CreateObject(nullptr, nullptr);
			global->SetValue("external", external, V8_PROPERTY_ATTRIBUTE_NONE);
		}
		const auto notify = CefV8Value::CreateFunction("notify", new Notify);
		external->SetValue("invoke", notify, V8_PROPERTY_ATTRIBUTE_READONLY);
		external->SetValue("notify", notify,
			V8_PROPERTY_ATTRIBUTE_READONLY);
	}
	std::map<int, CefRefPtr<CefListValue>> _scripts;
	std::set<int> _transparent;
	IMPLEMENT_REFCOUNTING(App);

};

} // namespace

CefRefPtr<CefApp> CreateApp() {
	return new App;
}

} // namespace Webview::CefHelper
