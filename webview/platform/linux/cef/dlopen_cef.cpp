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

#include "include/capi/cef_command_line_capi.h"
#include "include/capi/cef_component_updater_capi.h"
#include "include/capi/cef_cookie_capi.h"
#include "include/capi/cef_crash_util_capi.h"
#include "include/capi/cef_drag_data_capi.h"
#include "include/capi/cef_file_util_capi.h"
#include "include/capi/cef_i18n_util_capi.h"
#include "include/capi/cef_image_capi.h"
#include "include/capi/cef_media_router_capi.h"
#include "include/capi/cef_menu_model_capi.h"
#include "include/capi/cef_origin_whitelist_capi.h"
#include "include/capi/cef_path_util_capi.h"
#include "include/capi/cef_preference_capi.h"
#include "include/capi/cef_print_settings_capi.h"
#include "include/capi/cef_process_util_capi.h"
#include "include/capi/cef_resource_bundle_capi.h"
#include "include/capi/cef_response_capi.h"
#include "include/capi/cef_scheme_capi.h"
#include "include/capi/cef_server_capi.h"
#include "include/capi/cef_shared_process_message_builder_capi.h"
#include "include/capi/cef_ssl_info_capi.h"
#include "include/capi/cef_task_manager_capi.h"
#include "include/capi/cef_thread_capi.h"
#include "include/capi/cef_trace_capi.h"
#include "include/capi/cef_waitable_event_capi.h"
#include "include/capi/cef_xml_reader_capi.h"
#include "include/capi/cef_zip_reader_capi.h"
#define UNIT_TEST
#include "include/capi/test/cef_api_version_test_capi.h"
#include "include/capi/test/cef_test_helpers_capi.h"
#include "include/capi/test/cef_test_server_capi.h"
#include "include/capi/test/cef_translator_test_capi.h"
#undef UNIT_TEST
#include "include/capi/views/cef_display_capi.h"
#include "include/capi/views/cef_label_button_capi.h"
#include "include/capi/views/cef_menu_button_capi.h"
#include "include/capi/views/cef_panel_capi.h"
#include "include/capi/views/cef_scroll_view_capi.h"
#include "include/capi/views/cef_textfield_capi.h"
#include "include/internal/cef_dump_without_crashing_internal.h"
#include "include/internal/cef_thread_internal.h"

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

CEF_FORWARD(int, cef_add_cross_origin_whitelist_entry, (const cef_string_t* source_origin, const cef_string_t* target_protocol, const cef_string_t* target_domain, int allow_target_subdomains), (source_origin, target_protocol, target_domain, allow_target_subdomains))
CEF_FORWARD(cef_api_version_test_t*, cef_api_version_test_create, (void), ())
CEF_FORWARD(cef_api_version_test_ref_ptr_library_child_child_v2_t*, cef_api_version_test_ref_ptr_library_child_child_v2_create, (void), ())
CEF_FORWARD(cef_api_version_test_ref_ptr_library_child_child_v2_t*, cef_api_version_test_ref_ptr_library_child_child_v2_create_with_default, (int value, int other_value, int other_other_value), (value, other_value, other_other_value))
CEF_FORWARD(cef_api_version_test_ref_ptr_library_child_t*, cef_api_version_test_ref_ptr_library_child_create, (void), ())
CEF_FORWARD(cef_api_version_test_ref_ptr_library_child_t*, cef_api_version_test_ref_ptr_library_child_create_with_default, (int value, int other_value), (value, other_value))
CEF_FORWARD(cef_api_version_test_ref_ptr_library_t*, cef_api_version_test_ref_ptr_library_create, (void), ())
CEF_FORWARD(cef_api_version_test_ref_ptr_library_t*, cef_api_version_test_ref_ptr_library_create_with_default, (int value), (value))
CEF_FORWARD(cef_api_version_test_scoped_library_child_child_v2_t*, cef_api_version_test_scoped_library_child_child_v2_create, (void), ())
CEF_FORWARD(cef_api_version_test_scoped_library_child_child_v2_t*, cef_api_version_test_scoped_library_child_child_v2_create_with_default, (int value, int other_value, int other_other_value), (value, other_value, other_other_value))
CEF_FORWARD(cef_api_version_test_scoped_library_child_t*, cef_api_version_test_scoped_library_child_create, (void), ())
CEF_FORWARD(cef_api_version_test_scoped_library_child_t*, cef_api_version_test_scoped_library_child_create_with_default, (int value, int other_value), (value, other_value))
CEF_FORWARD(cef_api_version_test_scoped_library_t*, cef_api_version_test_scoped_library_create, (void), ())
CEF_FORWARD(cef_api_version_test_scoped_library_t*, cef_api_version_test_scoped_library_create_with_default, (int value), (value))
CEF_FORWARD(struct _cef_binary_value_t*, cef_base64_decode, (const cef_string_t* data), (data))
CEF_FORWARD(cef_string_userfree_t, cef_base64_encode, (const void* data, size_t data_size), (data, data_size))
CEF_FORWARD(int, cef_begin_tracing, (const cef_string_t* categories, struct _cef_completion_callback_t* callback), (categories, callback))
CEF_FORWARD(cef_binary_value_t*, cef_binary_value_create, (const void* data, size_t data_size), (data, data_size))
CEF_FORWARD(cef_browser_t*, cef_browser_host_create_browser_sync, (const cef_window_info_t* windowInfo, struct _cef_client_t* client, const cef_string_t* url, const struct _cef_browser_settings_t* settings, struct _cef_dictionary_value_t* extra_info, struct _cef_request_context_t* request_context), (windowInfo, client, url, settings, extra_info, request_context))
CEF_FORWARD(cef_browser_t*, cef_browser_host_get_browser_by_identifier, (int browser_id), (browser_id))
CEF_FORWARD(cef_browser_view_t*, cef_browser_view_get_for_browser, (struct _cef_browser_t* browser), (browser))
CEF_FORWARD(int, cef_clear_cross_origin_whitelist, (void), ())
CEF_FORWARD(int, cef_clear_scheme_handler_factories, (void), ())
CEF_FORWARD(cef_command_line_t*, cef_command_line_create, (void), ())
CEF_FORWARD(cef_command_line_t*, cef_command_line_get_global, (void), ())
CEF_FORWARD(cef_component_updater_t*, cef_component_updater_get, (void), ())
CEF_FORWARD(cef_cookie_manager_t*, cef_cookie_manager_get_global_manager, (struct _cef_completion_callback_t* callback), (callback))
CEF_FORWARD(int, cef_crash_reporting_enabled, (void), ())
CEF_FORWARD(int, cef_create_directory, (const cef_string_t* full_path), (full_path))
CEF_FORWARD(int, cef_create_new_temp_directory, (const cef_string_t* prefix, cef_string_t* new_temp_path), (prefix, new_temp_path))
CEF_FORWARD(int, cef_create_temp_directory_in_directory, (const cef_string_t* base_dir, const cef_string_t* prefix, cef_string_t* new_dir), (base_dir, prefix, new_dir))
CEF_FORWARD(int, cef_create_url, (const struct _cef_urlparts_t* parts, cef_string_t* url), (parts, url))
CEF_FORWARD(int, cef_currently_on, (cef_thread_id_t threadId), (threadId))
CEF_FORWARD(int, cef_delete_file, (const cef_string_t* path, int recursive), (path, recursive))
CEF_FORWARD(int, cef_directory_exists, (const cef_string_t* path), (path))
CEF_FORWARD(cef_point_t, cef_display_convert_screen_point_from_pixels, (const cef_point_t* point), (point))
CEF_FORWARD(cef_point_t, cef_display_convert_screen_point_to_pixels, (const cef_point_t* point), (point))
CEF_FORWARD(cef_rect_t, cef_display_convert_screen_rect_from_pixels, (const cef_rect_t* rect), (rect))
CEF_FORWARD(cef_rect_t, cef_display_convert_screen_rect_to_pixels, (const cef_rect_t* rect), (rect))
CEF_FORWARD_VOID(cef_display_get_alls, (size_t* displaysCount, cef_display_t** displays), (displaysCount, displays))
CEF_FORWARD(size_t, cef_display_get_count, (void), ())
CEF_FORWARD(cef_display_t*, cef_display_get_matching_bounds, (const cef_rect_t* bounds, int input_pixel_coords), (bounds, input_pixel_coords))
CEF_FORWARD(cef_display_t*, cef_display_get_nearest_point, (const cef_point_t* point, int input_pixel_coords), (point, input_pixel_coords))
CEF_FORWARD(cef_display_t*, cef_display_get_primary, (void), ())
CEF_FORWARD(cef_drag_data_t*, cef_drag_data_create, (void), ())
CEF_FORWARD(int, cef_dump_without_crashing, (long long mseconds_between_dumps, const char* function_name, const char* file_name, int line_number), (mseconds_between_dumps, function_name, file_name, line_number))
CEF_FORWARD(int, cef_end_tracing, (const cef_string_t* tracing_file, cef_end_tracing_callback_t* callback), (tracing_file, callback))
CEF_FORWARD_VOID(cef_execute_java_script_with_user_gesture_for_tests, (struct _cef_frame_t* frame, const cef_string_t* javascript), (frame, javascript))
CEF_FORWARD(cef_string_userfree_t, cef_format_url_for_security_display, (const cef_string_t* origin_url), (origin_url))
CEF_FORWARD(cef_platform_thread_handle_t, cef_get_current_platform_thread_handle, (void), ())
CEF_FORWARD(int, cef_get_exit_code, (void), ())
CEF_FORWARD_VOID(cef_get_extensions_for_mime_type, (const cef_string_t* mime_type, cef_string_list_t extensions), (mime_type, extensions))
CEF_FORWARD(cef_string_userfree_t, cef_get_mime_type, (const cef_string_t* extension), (extension))
CEF_FORWARD(int, cef_get_path, (cef_path_key_t key, cef_string_t* path), (key, path))
CEF_FORWARD(int, cef_get_temp_directory, (cef_string_t* temp_dir), (temp_dir))
CEF_FORWARD(cef_image_t*, cef_image_create, (void), ())
CEF_FORWARD(int, cef_is_cert_status_error, (cef_cert_status_t status), (status))
CEF_FORWARD(int, cef_is_feature_enabled_for_tests, (const cef_string_t* feature_name), (feature_name))
CEF_FORWARD(int, cef_is_rtl, (void), ())
CEF_FORWARD(cef_label_button_t*, cef_label_button_create, (struct _cef_button_delegate_t* delegate, const cef_string_t* text), (delegate, text))
CEF_FORWARD(int, cef_launch_process, (struct _cef_command_line_t* command_line), (command_line))
CEF_FORWARD_VOID(cef_load_crlsets_file, (const cef_string_t* path), (path))
CEF_FORWARD(cef_media_router_t*, cef_media_router_get_global, (struct _cef_completion_callback_t* callback), (callback))
CEF_FORWARD(cef_menu_button_t*, cef_menu_button_create, (struct _cef_menu_button_delegate_t* delegate, const cef_string_t* text), (delegate, text))
CEF_FORWARD(cef_menu_model_t*, cef_menu_model_create, (struct _cef_menu_model_delegate_t* delegate), (delegate))
CEF_FORWARD(int64_t, cef_now_from_system_trace_time, (void), ())
CEF_FORWARD(cef_panel_t*, cef_panel_create, (struct _cef_panel_delegate_t* delegate), (delegate))
CEF_FORWARD(struct _cef_value_t*, cef_parse_json_buffer, (const void* json, size_t json_size, cef_json_parser_options_t options), (json, json_size, options))
CEF_FORWARD(struct _cef_value_t*, cef_parse_jsonand_return_error, (const cef_string_t* json_string, cef_json_parser_options_t options, cef_string_t* error_msg_out), (json_string, options, error_msg_out))
CEF_FORWARD(cef_post_data_t*, cef_post_data_create, (void), ())
CEF_FORWARD(cef_post_data_element_t*, cef_post_data_element_create, (void), ())
CEF_FORWARD(int, cef_post_delayed_task, (cef_thread_id_t threadId, cef_task_t* task, int64_t delay_ms), (threadId, task, delay_ms))
CEF_FORWARD_VOID(cef_preference_manager_get_chrome_variations_as_strings, (cef_string_list_t strings), (strings))
CEF_FORWARD_VOID(cef_preference_manager_get_chrome_variations_as_switches, (cef_string_list_t switches), (switches))
CEF_FORWARD(cef_preference_manager_t*, cef_preference_manager_get_global, (void), ())
CEF_FORWARD(cef_print_settings_t*, cef_print_settings_create, (void), ())
CEF_FORWARD_VOID(cef_quit_message_loop, (void), ())
CEF_FORWARD(int, cef_register_extension, (const cef_string_t* extension_name, const cef_string_t* javascript_code, cef_v8_handler_t* handler), (extension_name, javascript_code, handler))
CEF_FORWARD(int, cef_register_scheme_handler_factory, (const cef_string_t* scheme_name, const cef_string_t* domain_name, cef_scheme_handler_factory_t* factory), (scheme_name, domain_name, factory))
CEF_FORWARD(int, cef_remove_cross_origin_whitelist_entry, (const cef_string_t* source_origin, const cef_string_t* target_protocol, const cef_string_t* target_domain, int allow_target_subdomains), (source_origin, target_protocol, target_domain, allow_target_subdomains))
CEF_FORWARD(cef_request_context_t*, cef_request_context_cef_create_context_shared, (cef_request_context_t* other, struct _cef_request_context_handler_t* handler), (other, handler))
CEF_FORWARD(cef_request_context_t*, cef_request_context_get_global_context, (void), ())
CEF_FORWARD(cef_resource_bundle_t*, cef_resource_bundle_get_global, (void), ())
CEF_FORWARD(cef_response_t*, cef_response_create, (void), ())
CEF_FORWARD_VOID(cef_run_message_loop, (void), ())
CEF_FORWARD(cef_scroll_view_t*, cef_scroll_view_create, (struct _cef_view_delegate_t* delegate), (delegate))
CEF_FORWARD_VOID(cef_server_create, (const cef_string_t* address, uint16_t port, int backlog, struct _cef_server_handler_t* handler), (address, port, backlog, handler))
CEF_FORWARD_VOID(cef_set_crash_key_value, (const cef_string_t* key, const cef_string_t* value), (key, value))
CEF_FORWARD_VOID(cef_set_data_directory_for_tests, (const cef_string_t* dir), (dir))
CEF_FORWARD_VOID(cef_set_nestable_tasks_allowed, (int allowed), (allowed))
CEF_FORWARD(cef_shared_process_message_builder_t*, cef_shared_process_message_builder_create, (const cef_string_t* name, size_t byte_size), (name, byte_size))
CEF_FORWARD(cef_stream_reader_t*, cef_stream_reader_create_for_file, (const cef_string_t* fileName), (fileName))
CEF_FORWARD(cef_stream_reader_t*, cef_stream_reader_create_for_handler, (cef_read_handler_t* handler), (handler))
CEF_FORWARD(cef_stream_writer_t*, cef_stream_writer_create_for_file, (const cef_string_t* fileName), (fileName))
CEF_FORWARD(cef_stream_writer_t*, cef_stream_writer_create_for_handler, (cef_write_handler_t* handler), (handler))
CEF_FORWARD(int, cef_string_utf16_to_wide, (const char16_t* src, size_t src_len, cef_string_wide_t* output), (src, src_len, output))
CEF_FORWARD_VOID(cef_string_wide_clear, (cef_string_wide_t* str), (str))
CEF_FORWARD(int, cef_string_wide_to_utf16, (const wchar_t* src, size_t src_len, cef_string_utf16_t* output), (src, src_len, output))
CEF_FORWARD(cef_task_manager_t*, cef_task_manager_get, (void), ())
CEF_FORWARD(cef_task_runner_t*, cef_task_runner_get_for_current_thread, (void), ())
CEF_FORWARD(cef_task_runner_t*, cef_task_runner_get_for_thread, (cef_thread_id_t threadId), (threadId))
CEF_FORWARD(cef_test_server_t*, cef_test_server_create_and_start, (uint16_t port, int https_server, cef_test_cert_type_t https_cert_type, struct _cef_test_server_handler_t* handler), (port, https_server, https_cert_type, handler))
CEF_FORWARD(cef_textfield_t*, cef_textfield_create, (struct _cef_textfield_delegate_t* delegate), (delegate))
CEF_FORWARD(cef_thread_t*, cef_thread_create, (const cef_string_t* display_name, cef_thread_priority_t priority, cef_message_loop_type_t message_loop_type, int stoppable, cef_com_init_mode_t com_init_mode), (display_name, priority, message_loop_type, stoppable, com_init_mode))
CEF_FORWARD(cef_translator_test_t*, cef_translator_test_create, (void), ())
CEF_FORWARD(cef_translator_test_ref_ptr_library_child_child_t*, cef_translator_test_ref_ptr_library_child_child_create, (int value, int other_value, int other_other_value), (value, other_value, other_other_value))
CEF_FORWARD(cef_translator_test_ref_ptr_library_child_t*, cef_translator_test_ref_ptr_library_child_create, (int value, int other_value), (value, other_value))
CEF_FORWARD(cef_translator_test_ref_ptr_library_t*, cef_translator_test_ref_ptr_library_create, (int value), (value))
CEF_FORWARD(cef_translator_test_scoped_library_child_child_t*, cef_translator_test_scoped_library_child_child_create, (int value, int other_value, int other_other_value), (value, other_value, other_other_value))
CEF_FORWARD(cef_translator_test_scoped_library_child_t*, cef_translator_test_scoped_library_child_create, (int value, int other_value), (value, other_value))
CEF_FORWARD(cef_translator_test_scoped_library_t*, cef_translator_test_scoped_library_create, (int value), (value))
CEF_FORWARD(cef_string_userfree_t, cef_uridecode, (const cef_string_t* text, int convert_to_utf8, cef_uri_unescape_rule_t unescape_rule), (text, convert_to_utf8, unescape_rule))
CEF_FORWARD(cef_string_userfree_t, cef_uriencode, (const cef_string_t* text, int use_plus), (text, use_plus))
CEF_FORWARD(cef_v8_backing_store_t*, cef_v8_backing_store_create, (size_t byte_length), (byte_length))
CEF_FORWARD(cef_v8_context_t*, cef_v8_context_get_entered_context, (void), ())
CEF_FORWARD(int, cef_v8_context_in_context, (void), ())
CEF_FORWARD(cef_v8_stack_trace_t*, cef_v8_stack_trace_get_current, (int frame_limit), (frame_limit))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_array, (int length), (length))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_array_buffer, (void* buffer, size_t length, cef_v8_array_buffer_release_callback_t* release_callback), (buffer, length, release_callback))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_array_buffer_from_backing_store, (cef_v8_backing_store_t* backing_store), (backing_store))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_array_buffer_with_copy, (void* buffer, size_t length), (buffer, length))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_date, (cef_basetime_t date), (date))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_double, (double value), (value))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_int, (int32_t value), (value))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_null, (void), ())
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_promise, (void), ())
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_string, (const cef_string_t* value), (value))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_uint, (uint32_t value), (value))
CEF_FORWARD(cef_v8_value_t*, cef_v8_value_create_undefined, (void), ())
CEF_FORWARD(cef_waitable_event_t*, cef_waitable_event_create, (int automatic_reset, int initially_signaled), (automatic_reset, initially_signaled))
CEF_FORWARD(cef_xml_reader_t*, cef_xml_reader_create, (struct _cef_stream_reader_t* stream, cef_xml_encoding_type_t encodingType, const cef_string_t* URI), (stream, encodingType, URI))
CEF_FORWARD(int, cef_zip_directory, (const cef_string_t* src_dir, const cef_string_t* dest_file, int include_hidden_files), (src_dir, dest_file, include_hidden_files))
CEF_FORWARD(cef_zip_reader_t*, cef_zip_reader_create, (struct _cef_stream_reader_t* stream), (stream))

#undef CEF_FORWARD
#undef CEF_FORWARD_VOID
