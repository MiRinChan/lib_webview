# This file is part of Desktop App Toolkit,
# a set of libraries for developing nice desktop applications.
#
# For license and copyright information please follow this link:
# https://github.com/desktop-app/legal/blob/master/LEGAL

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The CEF webview backend requires Linux.")
endif()

if (NOT CEF_ROOT)
    set(CEF_ROOT "$ENV{CEF_ROOT}")
endif()
list(PREPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
find_package(CEF REQUIRED)

set(CEF_API_VERSION "" CACHE STRING "Pin CEF versioned C API level")

if (NOT TARGET libcef_dll_wrapper)
    add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" libcef_dll_wrapper)
endif()
if (CEF_API_VERSION)
    target_compile_definitions(libcef_dll_wrapper PUBLIC CEF_API_VERSION=${CEF_API_VERSION})
endif()
target_compile_options(libcef_dll_wrapper PRIVATE -ffunction-sections -fdata-sections)

find_package(PkgConfig REQUIRED)
pkg_check_modules(NATIVE_WINDOW REQUIRED IMPORTED_TARGET
    wayland-client wayland-cursor xkbcommon x11 xrender)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
pkg_get_variable(protocols_dir wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(_cef_sources
    main.cpp
    renderer.cpp
    channel.cpp
    data_resource.cpp
    dlopen_cef.cpp
    native_window.cpp
    wayland_window.cpp
    x11_window.cpp
)
set(_cef_protocols)
function(cef_wayland_protocol name path)
    set(xml "${protocols_dir}/${path}.xml")
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${name}-client.h")
    set(code "${CMAKE_CURRENT_BINARY_DIR}/${name}-protocol.c")
    add_custom_command(OUTPUT "${header}" "${code}"
        COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" "${header}"
        COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${code}"
        DEPENDS "${xml}" VERBATIM)
    list(APPEND _cef_protocols "${header}" "${code}")
    set(_cef_protocols "${_cef_protocols}" PARENT_SCOPE)
endfunction()
cef_wayland_protocol(xdg-shell stable/xdg-shell/xdg-shell)
cef_wayland_protocol(viewporter stable/viewporter/viewporter)
cef_wayland_protocol(fractional-scale staging/fractional-scale/fractional-scale-v1)
cef_wayland_protocol(text-input unstable/text-input/text-input-unstable-v3)

add_library(lib_webview_cef_runtime STATIC ${_cef_sources} ${_cef_protocols})
target_compile_features(lib_webview_cef_runtime PRIVATE cxx_std_20)
target_compile_options(lib_webview_cef_runtime PRIVATE -ffunction-sections -fdata-sections)
target_include_directories(lib_webview_cef_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${CEF_ROOT}")
target_link_libraries(lib_webview_cef_runtime
    PRIVATE libcef_dll_wrapper PkgConfig::NATIVE_WINDOW ${CMAKE_DL_LIBS}
)
target_link_options(lib_webview_cef_runtime INTERFACE -Wl,--gc-sections)
set_target_properties(lib_webview_cef_runtime PROPERTIES AUTOMOC OFF)
