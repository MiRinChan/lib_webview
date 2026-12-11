// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "webview_linux_helper_frame.h"

#include <QtCore/QByteArray>
#include <QtCore/QIODevice>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Webview::Ipc {

using HelperIpc::kMaxDataResponseBytes;

[[nodiscard]] inline QByteArray SerializePacket(
		const QJsonObject &json,
		const QByteArray &payload = {}) {
	const auto jsonBytes = QJsonDocument(json).toJson(QJsonDocument::Compact);
	const auto body = HelperIpc::BodyLength(jsonBytes.size(), payload.size());
	if (!body) {
		return {};
	}
	const auto jsonLen = std::uint32_t(jsonBytes.size());
	QByteArray out;
	out.reserve(int(sizeof(jsonLen) + *body));
	out.append(reinterpret_cast<const char*>(&*body), sizeof(*body));
	out.append(reinterpret_cast<const char*>(&jsonLen), sizeof(jsonLen));
	out.append(jsonBytes);
	if (!payload.isEmpty()) {
		out.append(payload);
	}
	return out;
}

class PacketReader final {
public:
	template <typename Handler>
	bool consume(QIODevice *device, Handler &&handler) {
		if (!device) {
			return false;
		}
		_buffer.append(device->readAll());
		while (_buffer.size() >= int(sizeof(quint32))) {
			const auto totalLen = HelperIpc::ReadLength(_buffer.constData());
			if (!HelperIpc::ValidBodyLength(totalLen)) {
				_buffer.clear();
				return false;
			}
			const auto frameBytes = int(sizeof(quint32) + totalLen);
			if (_buffer.size() < frameBytes) {
				break;
			}
			const auto jsonLen = HelperIpc::ReadLength(
				_buffer.constData() + sizeof(quint32));
			if (!HelperIpc::ValidJsonLength(totalLen, jsonLen)) {
				_buffer.clear();
				return false;
			}
			const auto jsonOffset = int(sizeof(quint32) * 2);
			const auto jsonData = QByteArray::fromRawData(
				_buffer.constData() + jsonOffset,
				int(jsonLen));
			const auto doc = QJsonDocument::fromJson(jsonData);
			const auto payloadOffset = jsonOffset + int(jsonLen);
			const auto payloadLen = frameBytes - payloadOffset;
			const auto payload = (payloadLen > 0)
				? QByteArray(_buffer.constData() + payloadOffset, payloadLen)
				: QByteArray();
			_buffer.remove(0, frameBytes);
			if (doc.isObject()) {
				handler(doc.object(), payload);
			}
		}
		return true;
	}

	void clear() {
		_buffer.clear();
	}

private:
	QByteArray _buffer;

};

} // namespace Webview::Ipc
