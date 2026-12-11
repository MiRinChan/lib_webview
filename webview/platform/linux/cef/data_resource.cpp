// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "data_resource.h"

#include "include/base/cef_callback.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/cef_parser.h"
#include "include/cef_urlrequest.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <limits>

namespace Webview::CefHelper {
namespace {

bool Integer(std::string_view text, int64_t &value) {
	const auto end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, value);
	return result.ec == std::errc() && result.ptr == end && value >= 0;
}

struct Range {
	int64_t first = 0;
	int64_t last = -1;
	bool suffix = false;
	bool partial = false;

	bool parse(std::string_view value) {
		if (value.empty()) return true;
		if (!value.starts_with("bytes=")) return false;
		value.remove_prefix(6);
		const auto dash = value.find('-');
		if (dash == value.npos) return false;
		partial = true;
		suffix = (dash == 0);
		const auto tail = value.substr(dash + 1);
		if (suffix) return Integer(tail, last) && last > 0;
		return Integer(value.substr(0, dash), first)
			&& (tail.empty() || (Integer(tail, last) && last >= first));
	}
};

class RedirectResource final : public CefResourceHandler, public CefURLRequestClient {
public:
	explicit RedirectResource(std::string url) : _url(std::move(url)) {
	}
	bool Open(CefRefPtr<CefRequest> source, bool &handle, CefRefPtr<CefCallback> callback) override {
		handle = false;
		auto outgoing = CefRequest::Create();
		outgoing->SetMethod("GET");
		outgoing->SetReferrer("http://desktop-app-resource/page.html", REFERRER_POLICY_NEVER_CLEAR_REFERRER);
		outgoing->SetFlags(UR_FLAG_STOP_ON_REDIRECT);
		for (const auto name : { "Range", "Accept", "Accept-Language", "User-Agent" }) {
			const auto value = source->GetHeaderByName(name);
			if (!value.empty()) outgoing->SetHeaderByName(name, value, true);
		}
		auto self = CefRefPtr<RedirectResource>(this);
		return CefPostTask(TID_UI, base::BindOnce([](CefRefPtr<RedirectResource> self,
				CefRefPtr<CefRequest> outgoing, CefRefPtr<CefCallback> callback) {
			if (self->_cancelled) return;
			outgoing->SetURL(self->_url);
			self->_file.reset(std::tmpfile());
			self->_callback = callback;
			if (self->_file) self->_active = CefURLRequest::Create(outgoing, self, nullptr);
			if (!self->_active) self->finish();
		}, self, outgoing, callback));
	}
	void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t &length, CefString &) override {
		response->SetStatus(_status);
		response->SetMimeType(_mime);
		response->SetHeaderMap(_headers);
		length = _length;
	}
	bool Read(void *out, int size, int &read, CefRefPtr<CefResourceReadCallback>) override {
		if (!_file || _readPos >= _length) {
			read = 0;
			return false;
		}
		const auto toRead = size_t(std::min<int64_t>(size, _length - _readPos));
		read = int(std::fread(out, 1, toRead, _file.get()));
		_readPos += read;
		return read > 0;
	}
	bool Skip(int64_t amount, int64_t &skipped, CefRefPtr<CefResourceSkipCallback>) override {
		// A partial upstream response already begins at the requested offset.
		skipped = (_status == 206) ? amount : -2;
		return skipped >= 0;
	}
	void Cancel() override {
		_cancelled = true;
		CefPostTask(TID_UI, base::BindOnce([](CefRefPtr<RedirectResource> self) {
			self->_callback = nullptr;
			if (self->_active) self->_active->Cancel();
		}, CefRefPtr<RedirectResource>(this)));
	}
	void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
		_active = nullptr;
		auto response = request->GetResponse();
		if (!response || _cancelled) {
			finish();
			return;
		}
		const auto status = response->GetStatus();
		if (status >= 300 && status < 400 && ++_redirects <= 10) {
			CefString target;
			CefURLParts before, after;
			if (CefResolveURL(_url, response->GetHeaderByName("Location"), target)
				&& CefParseURL(_url, before) && CefParseURL(target, after)
				&& CefString(&before.origin) == CefString(&after.origin)
				&& !after.username.length && !after.password.length) {
				auto next = CefRequest::Create();
				CefRequest::HeaderMap headers;
				request->GetRequest()->GetHeaderMap(headers);
				next->SetHeaderMap(headers);
				next->SetURL(target);
				next->SetReferrer("http://desktop-app-resource/page.html", REFERRER_POLICY_NEVER_CLEAR_REFERRER);
				next->SetFlags(UR_FLAG_STOP_ON_REDIRECT);
				_url = target.ToString();
				_length = 0;
				_readPos = 0;
				_file.reset(std::tmpfile());
				if (_file) _active = CefURLRequest::Create(next, this, nullptr);
				if (_active) return;
			}
		} else if (request->GetRequestStatus() == UR_SUCCESS && (status < 300 || status >= 400)) {
			_status = status;
			_mime = response->GetMimeType();
			for (const auto name : { "Content-Range", "Accept-Ranges" }) {
				const auto value = response->GetHeaderByName(name);
				if (!value.empty()) _headers.emplace(name, value);
			}
			std::rewind(_file.get());
		}
		finish();
	}
	void OnDownloadData(CefRefPtr<CefURLRequest> request, const void *data, size_t length) override {
		if (std::fwrite(data, 1, length, _file.get()) != length) request->Cancel();
		else _length += length;
	}
	void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
	void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
	bool GetAuthCredentials(bool, const CefString &, int, const CefString &, const CefString &,
			CefRefPtr<CefAuthCallback>) override { return false; }
private:
	void finish() {
		if (_status == 502) _length = 0;
		if (auto callback = std::exchange(_callback, nullptr)) callback->Continue();
	}
	struct FileCloser {
		void operator()(std::FILE *file) const {
			std::fclose(file);
		}
	};
	std::string _url;
	std::unique_ptr<std::FILE, FileCloser> _file;
	CefRefPtr<CefCallback> _callback;
	CefRefPtr<CefURLRequest> _active;
	CefString _mime;
	CefResponse::HeaderMap _headers;
	std::atomic<bool> _cancelled = false;
	int _redirects = 0;
	int _status = 502;
	int64_t _length = 0;
	int64_t _readPos = 0;
	IMPLEMENT_REFCOUNTING(RedirectResource);

};

class Resource final : public CefResourceHandler {
public:
	Resource(std::string id, RequestData request)
	: _id(std::move(id)), _request(std::move(request)) {
	}
	bool Open(CefRefPtr<CefRequest> request, bool &handle, CefRefPtr<CefCallback> done) override {
		if (!_range.parse(request->GetHeaderByName("Range").ToString())) {
			_status = 416;
			handle = true;
			return true;
		}
		handle = false;
		fetch(_range.first, [this, done](Packet packet) {
			if (accept(std::move(packet), _range.first, true) && _range.suffix) {
				_position = _total - std::min(_total, _range.last);
				_first = _position;
			}
			done->Continue();
		});
		return true;
	}
	void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t &length, CefString &) override {
		response->SetStatus(_status);
		response->SetMimeType(_mime);
		response->SetHeaderByName("Accept-Ranges", "bytes", true);
		length = (_status == 200 || _status == 206) ? _end - _first : 0;
		response->SetHeaderByName("Content-Length", std::to_string(length), true);
		if (_status == 206) {
			response->SetHeaderByName("Content-Range", "bytes " + std::to_string(_first)
				+ "-" + std::to_string(_end - 1) + "/" + std::to_string(_total), true);
		} else if (_status == 416 && _total >= 0) {
			response->SetHeaderByName("Content-Range", "bytes */" + std::to_string(_total), true);
		}
	}
	bool Skip(int64_t amount, int64_t &skipped, CefRefPtr<CefResourceSkipCallback>) override {
		// Chromium skips the prefix of a byte range before its first read.
		skipped = (_position == _first && amount == _first) ? amount : -2;
		return skipped >= 0;
	}
	bool Read(void *out, int size, int &read, CefRefPtr<CefResourceReadCallback> done) override {
		read = copy(out, size);
		if (read || _position >= _end) return read > 0;
		fetch(_position, [=, this](Packet packet) {
			const auto count = accept(std::move(packet), _position, false)
				? copy(out, size) : 0;
			done->Continue(count ? count : -2);
		});
		return true;
	}
	void Cancel() override {
		_cancelled = true;
	}
private:
	void fetch(int64_t offset, std::function<void(Packet)> complete) {
		auto args = CefDictionaryValue::Create();
		args->SetString("dataId", _id);
		args->SetDouble("offset", double(offset));
		args->SetDouble("limit", 1024 * 1024);
		auto self = CefRefPtr<Resource>(this);
		CefPostTask(TID_UI, base::BindOnce([](CefRefPtr<Resource> self, Dictionary args, std::function<void(Packet)> complete) {
			if (!self->_cancelled) {
				self->_request(args, [self, complete = std::move(complete)](Packet packet) mutable {
					if (self->_cancelled) return;
					CefPostTask(TID_IO, base::BindOnce([](CefRefPtr<Resource> self, Packet packet, std::function<void(Packet)> complete) {
						if (!self->_cancelled) complete(std::move(packet));
					}, self, std::move(packet), std::move(complete)));
				});
			}
		}, self, args, std::move(complete)));
	}
	bool accept(Packet packet, int64_t offset, bool first) {
		if (!packet.json || !packet.json->GetBool("ok")) return false;
		const auto number = [&](const char *key) -> int64_t {
			const auto value = packet.json->GetType(key) == VTYPE_INT
				? double(packet.json->GetInt(key)) : packet.json->GetDouble(key);
			return (value >= 0 && value <= 9007199254740991.) ? int64_t(value) : -1;
		};
		_base = number("streamOffset");
		auto total = number("totalSize");
		if (total == 0) total = _base + int64_t(packet.payload.size());
		if (first) {
			_total = total;
			_first = _position = offset;
			_end = (!_range.suffix && _range.last >= 0 && _range.last < total)
				? _range.last + 1 : total;
			_mime = packet.json->GetString("mime");
			if (_range.partial && offset >= total) {
				_status = 416;
				return false;
			}
		}
		if (_base < 0 || _base > offset || total != _total
			|| (offset < total && offset - _base >= int64_t(packet.payload.size()))) {
			return false;
		}
		_chunk = std::move(packet.payload);
		_status = _range.partial ? 206 : 200;
		return true;
	}
	int copy(void *out, int size) {
		const auto index = _position - _base;
		if (index < 0 || index >= int64_t(_chunk.size())) return 0;
		const auto count = std::min<int64_t>({ size, _end - _position,
			int64_t(_chunk.size()) - index });
		if (count <= 0) return 0;
		std::memcpy(out, _chunk.data() + index, count);
		_position += count;
		return int(count);
	}

	std::string _id;
	RequestData _request;
	Range _range;
	CefString _mime = "application/octet-stream";
	std::string _chunk;
	int64_t _base = 0;
	int64_t _position = 0;
	int64_t _first = 0;
	int64_t _end = 0;
	int64_t _total = -1;
	int _status = 404;
	std::atomic<bool> _cancelled = false;
	IMPLEMENT_REFCOUNTING(Resource);

};

} // namespace

CefRefPtr<CefResourceHandler> RedirectToHost(const std::string &host, const std::string &path) {
	const auto slash = path.find('/');
	if (host.empty() || slash == path.npos || path.substr(0, slash) != host) return nullptr;
	const auto url = "https://" + path;
	CefURLParts parts;
	if (!CefParseURL(url, parts) || CefString(&parts.host) != host
		|| parts.username.length || parts.password.length || parts.port.length) return nullptr;
	return new RedirectResource(url);
}

CefRefPtr<CefResourceHandler> DataResource(std::string id, RequestData request) {
	return new Resource(std::move(id), std::move(request));
}

} // namespace Webview::CefHelper
