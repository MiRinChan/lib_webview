// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include <cstdint>
#include <cstring>
#include <optional>

namespace Webview::HelperIpc {

inline constexpr auto kMaxDataResponseBytes = std::int64_t(128 * 1024 * 1024);
inline constexpr auto kMaxPacketBytes = std::uint32_t(kMaxDataResponseBytes + 1024 * 1024);
inline constexpr auto kLengthBytes = sizeof(std::uint32_t);

[[nodiscard]] inline std::optional<std::uint32_t> BodyLength(
		std::size_t json,
		std::size_t data) {
	if (json > kMaxPacketBytes - kLengthBytes
		|| data > kMaxPacketBytes - kLengthBytes - json) {
		return std::nullopt;
	}
	return std::uint32_t(kLengthBytes + json + data);
}

[[nodiscard]] inline std::uint32_t ReadLength(const char *bytes) {
	auto result = std::uint32_t(0);
	std::memcpy(&result, bytes, sizeof(result));
	return result;
}

[[nodiscard]] constexpr bool ValidBodyLength(std::uint32_t length) {
	return length >= kLengthBytes && length <= kMaxPacketBytes;
}

[[nodiscard]] constexpr bool ValidJsonLength(
		std::uint32_t body,
		std::uint32_t json) {
	return ValidBodyLength(body) && json <= body - kLengthBytes;
}

} // namespace Webview::HelperIpc
