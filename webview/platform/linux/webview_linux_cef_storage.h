// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace Webview::CefStorage {

namespace fs = std::filesystem;

class Lock final {
public:
	explicit Lock(const fs::path &root)
	: _fd(open((root / ".webview-lock").c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600)) {
		if (_fd >= 0 && flock(_fd, LOCK_EX | LOCK_NB)) {
			close(_fd);
			_fd = -1;
		}
	}
	~Lock() {
		if (_fd >= 0) {
			close(_fd);
		}
	}
	Lock(const Lock&) = delete;
	Lock &operator=(const Lock&) = delete;
	explicit operator bool() const { return _fd >= 0; }

private:
	int _fd = -1;

};

struct Owner {
	std::string path;
	std::string token;
};

inline std::string Read(const fs::path &path) {
	std::ifstream input(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
}

inline std::vector<fs::path> Profiles(const fs::path &root) {
	std::vector<fs::path> result;
	std::error_code error;
	for (auto it = fs::directory_iterator(root, error); !error && it != fs::directory_iterator(); it.increment(error)) {
		const auto path = it->path();
		if (path.filename().string().starts_with("profile-")
			&& fs::is_directory(it->symlink_status(error))
			&& fs::is_regular_file(fs::symlink_status(path / ".webview-path", error))) {
			result.push_back(path);
		}
		error.clear();
	}
	return result;
}

inline fs::path Acquire(const fs::path &root, const Owner &owner) {
	for (const auto &path : Profiles(root)) {
		std::error_code error;
		if (!fs::exists(fs::symlink_status(path / ".webview-cleared", error))
			&& Read(path / ".webview-path") == owner.path
			&& Read(path / ".webview-token") == owner.token) {
			return path;
		}
	}
	auto pattern = (root / "profile-XXXXXX").string();
	if (!mkdtemp(pattern.data())) {
		return {};
	}
	const auto result = fs::path(pattern);
	if (!(std::ofstream(result / ".webview-path", std::ios::binary) << owner.path)
		|| !(std::ofstream(result / ".webview-token", std::ios::binary) << owner.token)) {
		std::error_code error;
		fs::remove_all(result, error);
		return {};
	}
	return result;
}

inline void Purge(const fs::path &root) {
	for (const auto &path : Profiles(root)) {
		std::error_code error;
		if (fs::is_regular_file(fs::symlink_status(path / ".webview-cleared", error))) {
			fs::remove_all(path, error);
		}
	}
}

inline void Invalidate(const fs::path &root, const Owner &match) {
	for (const auto &path : Profiles(root)) {
		if ((!match.path.empty() && Read(path / ".webview-path") != match.path)
			|| (!match.token.empty() && Read(path / ".webview-token") != match.token)) {
			continue;
		}
		std::ofstream mark(path / ".webview-cleared");
	}
}

} // namespace Webview::CefStorage
