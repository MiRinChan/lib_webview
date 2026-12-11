// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "dlopen_cef.h"

#include "include/capi/views/cef_browser_view_capi.h"
#include "include/capi/views/cef_window_capi.h"
#include "include/capi/cef_app_capi.h"
#include "include/capi/cef_browser_capi.h"
#include "include/capi/cef_parser_capi.h"
#include "include/capi/cef_process_message_capi.h"
#include "include/capi/cef_request_capi.h"
#include "include/capi/cef_request_context_capi.h"
#include "include/capi/cef_stream_capi.h"
#include "include/capi/cef_task_capi.h"
#include "include/capi/cef_urlrequest_capi.h"
#include "include/capi/cef_v8_capi.h"
#include "include/capi/cef_values_capi.h"
#include "include/internal/cef_logging_internal.h"
#include "include/internal/cef_string_list.h"
#include "include/internal/cef_string_map.h"
#include "include/internal/cef_string_multimap.h"
#include "include/internal/cef_string_types.h"
#include "include/cef_api_hash.h"

#include <dlfcn.h>

#include <cstdlib>

namespace Webview::CefHelper {
namespace {

void *gLibCef = nullptr;

template <typename Fn>
Fn Resolve(const char *name) {
	if (!gLibCef) {
		std::abort();
	}
	const auto sym = dlsym(gLibCef, name);
	if (!sym) {
		std::abort();
	}
	return reinterpret_cast<Fn>(sym);
}

} // namespace

bool LoadLibCef(const std::filesystem::path &runtimeDir) {
	if (gLibCef) {
		return true;
	}
	const auto libPath = runtimeDir / "libcef.so";
	gLibCef = dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
	return gLibCef != nullptr;
}

} // namespace Webview::CefHelper

#define CEF_FORWARD(Ret, Name, Params, Args) \
	extern "C" Ret Name Params { \
		using Fn = Ret(*) Params; \
		static const auto fn = Webview::CefHelper::Resolve<Fn>(#Name); \
		return fn Args; \
	}

#define CEF_FORWARD_VOID(Name, Params, Args) \
	extern "C" void Name Params { \
		using Fn = void(*) Params; \
		static const auto fn = Webview::CefHelper::Resolve<Fn>(#Name); \
		fn Args; \
	}

CEF_FORWARD(const char*, cef_api_hash, (int version, int entry), (version, entry))
CEF_FORWARD(int, cef_execute_process, (const cef_main_args_t *args, cef_app_t *application, void *windows_sandbox_info), (args, application, windows_sandbox_info))
CEF_FORWARD(int, cef_initialize, (const cef_main_args_t *args, const cef_settings_t *settings, cef_app_t *application, void *windows_sandbox_info), (args, settings, application, windows_sandbox_info))
CEF_FORWARD_VOID(cef_do_message_loop_work, (), ())
CEF_FORWARD_VOID(cef_shutdown, (), ())

CEF_FORWARD(int, cef_browser_host_create_browser, (const cef_window_info_t *windowInfo, cef_client_t *client, const cef_string_t *url, const cef_browser_settings_t *settings, cef_dictionary_value_t *extra_info, cef_request_context_t *request_context), (windowInfo, client, url, settings, extra_info, request_context))
CEF_FORWARD(cef_browser_view_t*, cef_browser_view_create, (cef_client_t *client, const cef_string_t *url, const cef_browser_settings_t *settings, cef_dictionary_value_t *extra_info, cef_request_context_t *request_context, cef_browser_view_delegate_t *delegate), (client, url, settings, extra_info, request_context, delegate))
CEF_FORWARD(cef_window_t*, cef_window_create_top_level, (cef_window_delegate_t *delegate), (delegate))
CEF_FORWARD(cef_request_context_t*, cef_request_context_create_context, (const cef_request_context_settings_t *settings, cef_request_context_handler_t *handler), (settings, handler))

CEF_FORWARD(cef_dictionary_value_t*, cef_dictionary_value_create, (), ())
CEF_FORWARD(cef_list_value_t*, cef_list_value_create, (), ())
CEF_FORWARD(cef_value_t*, cef_value_create, (), ())
CEF_FORWARD(cef_process_message_t*, cef_process_message_create, (const cef_string_t *name), (name))
CEF_FORWARD(cef_request_t*, cef_request_create, (), ())
CEF_FORWARD(cef_urlrequest_t*, cef_urlrequest_create, (cef_request_t *request, cef_urlrequest_client_t *client, cef_request_context_t *request_context), (request, client, request_context))
CEF_FORWARD(cef_stream_reader_t*, cef_stream_reader_create_for_data, (void *data, size_t size), (data, size))

CEF_FORWARD(int, cef_parse_url, (const cef_string_t *url, cef_urlparts_t *parts), (url, parts))
CEF_FORWARD(int, cef_resolve_url, (const cef_string_t *base_url, const cef_string_t *relative_url, cef_string_t *resolved_url), (base_url, relative_url, resolved_url))
CEF_FORWARD(cef_value_t*, cef_parse_json, (const cef_string_t *json_string, cef_json_parser_options_t options), (json_string, options))
CEF_FORWARD(cef_string_userfree_t, cef_write_json, (cef_value_t *node, cef_json_writer_options_t options), (node, options))
CEF_FORWARD(int, cef_post_task, (cef_thread_id_t threadId, cef_task_t *task), (threadId, task))

CEF_FORWARD(cef_v8_context_t*, cef_v8_context_get_current_context, (), ())
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_bool, (int value), (value))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_object, (cef_v8_accessor_t *accessor, cef_v8_interceptor_t *interceptor), (accessor, interceptor))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_function, (const cef_string_t *name, cef_v8_handler_t *handler), (name, handler))

CEF_FORWARD(int, cef_get_min_log_level, (), ())
CEF_FORWARD(int, cef_get_vlog_level, (const char *file_start, size_t N), (file_start, N))
CEF_FORWARD_VOID(cef_log, (const char *file, int line, int severity, const char *message), (file, line, severity, message))

CEF_FORWARD(cef_string_list_t, cef_string_list_alloc, (), ())
CEF_FORWARD(size_t, cef_string_list_size, (cef_string_list_t list), (list))
CEF_FORWARD(int, cef_string_list_value, (cef_string_list_t list, size_t index, cef_string_t *value), (list, index, value))
CEF_FORWARD_VOID(cef_string_list_append, (cef_string_list_t list, const cef_string_t *value), (list, value))
CEF_FORWARD_VOID(cef_string_list_free, (cef_string_list_t list), (list))

CEF_FORWARD(cef_string_map_t, cef_string_map_alloc, (), ())
CEF_FORWARD(size_t, cef_string_map_size, (cef_string_map_t map), (map))
CEF_FORWARD(int, cef_string_map_key, (cef_string_map_t map, size_t index, cef_string_t *key), (map, index, key))
CEF_FORWARD(int, cef_string_map_value, (cef_string_map_t map, size_t index, cef_string_t *value), (map, index, value))
CEF_FORWARD(int, cef_string_map_append, (cef_string_map_t map, const cef_string_t *key, const cef_string_t *value), (map, key, value))
CEF_FORWARD_VOID(cef_string_map_free, (cef_string_map_t map), (map))

CEF_FORWARD(cef_string_multimap_t, cef_string_multimap_alloc, (), ())
CEF_FORWARD(size_t, cef_string_multimap_size, (cef_string_multimap_t map), (map))
CEF_FORWARD(int, cef_string_multimap_key, (cef_string_multimap_t map, size_t index, cef_string_t *key), (map, index, key))
CEF_FORWARD(int, cef_string_multimap_value, (cef_string_multimap_t map, size_t index, cef_string_t *value), (map, index, value))
CEF_FORWARD(int, cef_string_multimap_append, (cef_string_multimap_t map, const cef_string_t *key, const cef_string_t *value), (map, key, value))
CEF_FORWARD_VOID(cef_string_multimap_free, (cef_string_multimap_t map), (map))

CEF_FORWARD_VOID(cef_string_userfree_utf16_free, (cef_string_userfree_utf16_t str), (str))
CEF_FORWARD_VOID(cef_string_utf16_clear, (cef_string_utf16_t *str), (str))
CEF_FORWARD(int, cef_string_utf16_cmp, (const cef_string_utf16_t *str1, const cef_string_utf16_t *str2), (str1, str2))
CEF_FORWARD(int, cef_string_utf16_set, (const char16_t *src, size_t src_len, cef_string_utf16_t *output, int copy), (src, src_len, output, copy))
CEF_FORWARD(int, cef_string_utf16_to_utf8, (const char16_t *src, size_t src_len, cef_string_utf8_t *output), (src, src_len, output))
CEF_FORWARD_VOID(cef_string_utf8_clear, (cef_string_utf8_t *str), (str))
CEF_FORWARD(int, cef_string_utf8_to_utf16, (const char *src, size_t src_len, cef_string_utf16_t *output), (src, src_len, output))

#undef CEF_FORWARD
#undef CEF_FORWARD_VOID
