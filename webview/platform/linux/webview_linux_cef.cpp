// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "webview/platform/linux/webview_linux_cef.h"

#include "base/platform/linux/base_linux_xcb_utilities.h"
#include "base/platform/linux/base_linux_xdg_activation_token.h"
#include "base/platform/base_platform_info.h"
#include "base/basic_types.h"
#include "base/event_filter.h"
#include "base/flat_map.h"
#include "base/invoke_queued.h"
#include "base/random.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "ui/gl/gl_detection.h"
#ifdef DESKTOP_APP_CEF_IN_BINARY
#include "webview/platform/linux/cef/dlopen_cef.h"
#endif // DESKTOP_APP_CEF_IN_BINARY
#include "webview/platform/linux/webview_linux_cef_storage.h"
#include "webview/platform/linux/webview_linux_compositor.h"
#include "webview/platform/linux/webview_linux_helper_ipc.h"
#include "webview/webview_data_stream.h"

#include <crl/crl.h>
#include <rpl/variable.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QStandardPaths>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QAccessible>
#include <QtGui/QCursor>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QResizeEvent>
#include <QtGui/QWindow>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>
#include <QtWidgets/QWidget>

#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
#include <QtQuick/QQuickWindow>
#include <QtQuickWidgets/QQuickWidget>
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include <sys/stat.h>

namespace Webview::Cef {
namespace {

constexpr auto kCreateTimeoutMs = 15000;
constexpr auto kIdleShutdownDelayMs = 1500;

[[nodiscard]] QString ResolveRuntimeDirectory() {
	const auto hasRuntime = [](const QString &dir) {
		if (dir.isEmpty()) {
			return false;
		}
		const QDir base(dir);
		return QFileInfo(base.filePath(u"libcef.so"_q)).isFile()
			&& QFileInfo(base.filePath(u"icudtl.dat"_q)).isFile();
	};
	const auto fromEnv = qEnvironmentVariable("TD_CEF_RUNTIME_DIR");
	if (hasRuntime(fromEnv)) {
		return QDir(fromEnv).canonicalPath();
	}
	const auto appDir = QCoreApplication::applicationDirPath();
	const QStringList candidates = {
		appDir + u"/cef-webview"_q,
		appDir + u"/../libexec/cef-webview"_q,
		u"/app/libexec/cef-webview"_q,
		u"/usr/lib/cef"_q,
		u"/usr/lib64/cef"_q,
		u"/opt/cef"_q,
	};
	for (const auto &candidate : candidates) {
		if (hasRuntime(candidate)) {
			return QDir(candidate).canonicalPath();
		}
	}
	return {};
}

[[nodiscard]] QString CefCacheDirectory() {
	return qEnvironmentVariable("TD_CEF_CACHE_ROOT",
		QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
			+ u"/cef-webview/shared"_q);
}

void PrepareHelperEnvironment(
		QProcessEnvironment &env,
		const QString &runtimeDir) {
	if (!env.contains(u"TD_CEF_CACHE_ROOT"_q)) {
		env.insert(u"TD_CEF_CACHE_ROOT"_q, CefCacheDirectory());
	}
	if (!runtimeDir.isEmpty()) {
		env.insert(u"TD_CEF_RUNTIME_DIR"_q, runtimeDir);
		const auto existing = env.value(u"LD_LIBRARY_PATH"_q);
		env.insert(
			u"LD_LIBRARY_PATH"_q,
			existing.isEmpty() ? runtimeDir : (runtimeDir + u':' + existing));
	}
	if (QAccessible::isActive()) {
		env.insert(u"TD_CEF_A11Y_ACTIVE"_q, u"1"_q);
	}
}

[[nodiscard]] QString GenerateTokenHex(int bytesCount) {
	auto bytes = QByteArray(bytesCount, Qt::Uninitialized);
	base::RandomFill(bytes.data(), bytes.size());
	return QString::fromLatin1(bytes.toHex());
}

[[nodiscard]] QString GenerateSocketPath() {
	return QDir::tempPath()
		+ u"/td-webview-%1-%2.sock"_q
			.arg(QCoreApplication::applicationPid())
			.arg(GenerateTokenHex(8));
}

void FocusX11Window(WId window) {
	using namespace base::Platform::XCB::Library;
	static const auto xcb_set_input_focus_checked = LoadSymbol<
		xcb_void_cookie_t(
			xcb_connection_t*,
			uint8_t,
			xcb_window_t,
			xcb_timestamp_t)>("xcb_set_input_focus_checked");
	if (!xcb_set_input_focus_checked) {
		return;
	}
	const base::Platform::XCB::Connection connection;
	if (!connection || xcb_connection_has_error(connection)) {
		return;
	}
	free(
		xcb_request_check(
			connection,
			xcb_set_input_focus_checked(
				connection,
				XCB_INPUT_FOCUS_PARENT,
				window,
				XCB_CURRENT_TIME)));
}

[[nodiscard]] QByteArray ReadAllStreamBytes(DataStream &stream) {
	QByteArray result;
	constexpr auto kChunkSize = std::int64_t(65536);
	char chunk[kChunkSize];
	while (std::int64_t(result.size()) < Ipc::kMaxDataResponseBytes) {
		const auto limit = std::min(
			kChunkSize,
			Ipc::kMaxDataResponseBytes - std::int64_t(result.size()));
		const auto got = stream.read(chunk, limit);
		if (got <= 0) {
			break;
		}
		result.append(chunk, int(got));
	}
	return result;
}

class HelperSession;

class MasterInstance final
	: public Interface
	, public ZoomController
	, public base::has_weak_ptr {
public:
	MasterInstance(
		std::shared_ptr<HelperSession> session,
		quint64 instanceId);
	~MasterInstance();

	bool create(Config config);

	void navigate(std::string url) override;
	void navigateToData(std::string id) override;
	void loadHtml(std::string html, std::string baseUrl) override;
	void reload() override;
	void init(std::string js) override;
	void initAllFrames(std::string js) override;
	void eval(std::string js) override;
	void focus() override;
	void setInteractionHandler(Fn<void()> handler) override;
	void setOpaqueBg(QColor opaqueBg) override;
	void setFullscreen(bool fullscreen) override;
	void setInputBlocked(bool blocked) override;
	void setVisible(bool visible) override;
	QWidget *widget() override;
	PopupAnchor popupAnchor() override;
	void refreshNavigationHistoryState() override;
	rpl::producer<NavigationHistoryState> navigationHistoryState() override;
	ZoomController *zoomController() override;
	rpl::producer<int> zoomValue() override;
	void setZoom(int zoom) override;

	void handlePacket(const QJsonObject &json, const QByteArray &payload);
	void handleSessionLost();

private:
	void sendCmd(const QString &op, QJsonObject args = {});
	void sendReply(quint64 reqId, QJsonObject args, const QByteArray &payload = {});
	void setupX11Container(quint64 winId, QWidget *parent);
	void finishCreateWait(bool ok, quint64 winId);

	std::shared_ptr<HelperSession> _session;
	quint64 _id = 0;
	WindowMode _mode = WindowMode::Embedded;
	bool _isX11 = false;
	bool _isWaylandEmbedded = false;

	base::unique_qptr<QWidget> _widget;
	base::unique_qptr<QObject> _x11FocusReturnFilter;

	QPointer<QEventLoop> _createLoop;
	bool _createResult = false;
	quint64 _createWinId = 0;
	bool _registered = false;
	bool _destroying = false;

	std::optional<QSize> _externalOuterSize;
	Ui::Platform::ForeignParent _externalTransientParent;

	std::function<void(Message)> _messageHandler;
	std::function<bool(std::string,bool)> _navigationPolicyHandler;
	std::function<void()> _navigationStartHandler;
	std::function<void(bool)> _navigationDoneHandler;
	std::function<void()> _externalWindowCloseHandler;
	std::function<void(bool)> _fullscreenChangedHandler;
	std::function<DialogResult(DialogArgs)> _dialogHandler;
	AsyncDialogHandler _asyncDialogHandler;
	PermissionHandler _permissionHandler;
	std::function<DataResult(DataRequest)> _dataRequestHandler;
	Fn<void()> _interactionHandler;

	rpl::variable<NavigationHistoryState> _navigationHistoryState;
	rpl::variable<int> _zoomValue = 100;

};

class HelperSession final : public std::enable_shared_from_this<HelperSession> {
public:
	HelperSession();
	~HelperSession();

	bool start(const QProcessEnvironment &env);
	void stop();

	[[nodiscard]] quint64 nextRequestId();

	void registerInstance(quint64 id, MasterInstance *instance);
	void unregisterInstance(quint64 id);

	void sendPacket(const QJsonObject &json, const QByteArray &payload = {});
	[[nodiscard]] bool isAlive() const;

#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	void registerWidget(quint64 id, QQuickWidget *widget);
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	void scheduleIdleShutdownIfEmpty();
	void cancelIdleShutdown();

private:
	void acceptConnection();
	void readSocket();
	void handleSocketDisconnected();
	void handleProcessFinished();
	void notifyAllLost();

#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	base::unique_qptr<QQuickWidget> _outputWidget;
	base::unique_qptr<Compositor> _wayland;
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	QString _socketPath;
	std::unique_ptr<QLocalServer> _server;
	QPointer<QLocalSocket> _socket;
	std::unique_ptr<QProcess> _process;
	std::unique_ptr<QTimer> _idleTimer;
	Ipc::PacketReader _reader;
	std::vector<QByteArray> _pendingWrites;
	base::flat_map<quint64, MasterInstance*> _instances;
	quint64 _nextReqId = 0;
	bool _stopping = false;

};

class A11yObserver;

struct MasterStorageRegistry {
	std::shared_ptr<HelperSession> sharedSession;
	std::vector<std::weak_ptr<HelperSession>> sessions;
	std::unique_ptr<A11yObserver> a11yObserver;
	quint64 nextInstanceId = 0;
	bool aboutToQuitBound = false;
};

[[nodiscard]] MasterStorageRegistry &Registry();

class A11yObserver final : public QAccessible::ActivationObserver {
public:
	void accessibilityActiveChanged(bool active) override;

};

void A11yObserver::accessibilityActiveChanged(bool active) {
	auto &sessions = Registry().sessions;
	std::erase_if(sessions, [](const std::weak_ptr<HelperSession> &w) {
		return w.expired();
	});
	for (const auto &weak : sessions) {
		if (const auto session = weak.lock(); session && session->isAlive()) {
			session->sendPacket({
				{ u"kind"_q, u"sys"_q },
				{ u"op"_q, u"a11y"_q },
				{ u"active"_q, active },
			});
		}
	}
}

[[nodiscard]] MasterStorageRegistry &Registry() {
	static MasterStorageRegistry registry;
	if (!registry.aboutToQuitBound && QCoreApplication::instance()) {
		registry.aboutToQuitBound = true;
		registry.a11yObserver = std::make_unique<A11yObserver>();
		QAccessible::installActivationObserver(registry.a11yObserver.get());
		QObject::connect(
			QCoreApplication::instance(),
			&QCoreApplication::aboutToQuit,
			QCoreApplication::instance(),
			[] {
				auto &reg = Registry();
				if (const auto observer = base::take(reg.a11yObserver)) {
					QAccessible::removeActivationObserver(observer.get());
				}
				if (const auto session = base::take(reg.sharedSession)) {
					session->stop();
				}
				reg.sessions.clear();
			});
	}
	return registry;
}

[[nodiscard]] std::shared_ptr<HelperSession> AcquireSharedSession() {
	auto &reg = Registry();
	if (reg.sharedSession && reg.sharedSession->isAlive()) {
		reg.sharedSession->cancelIdleShutdown();
		return reg.sharedSession;
	}
	auto created = std::make_shared<HelperSession>();
	if (!created->start(QProcessEnvironment::systemEnvironment())) {
		return nullptr;
	}
	reg.sharedSession = created;
	return created;
}

HelperSession::HelperSession() {
	_idleTimer = std::make_unique<QTimer>();
	_idleTimer->setSingleShot(true);
	_idleTimer->setInterval(kIdleShutdownDelayMs);
	QObject::connect(_idleTimer.get(), &QTimer::timeout, _idleTimer.get(), [this] {
		if (!_instances.empty()) {
			return;
		}
		auto &reg = Registry();
		if (reg.sharedSession.get() == this) {
			if (const auto self = base::take(reg.sharedSession)) {
				self->stop();
			}
		} else {
			stop();
		}
	});
}

HelperSession::~HelperSession() {
	stop();
}

bool HelperSession::start([[maybe_unused]] const QProcessEnvironment &env) {
#ifndef DESKTOP_APP_CEF_IN_BINARY
	return false;
#else
	const auto selfExe = QCoreApplication::applicationFilePath();
	const auto runtimeDir = ResolveRuntimeDirectory();
	if (selfExe.isEmpty() || runtimeDir.isEmpty()) {
		return false;
	}

	_socketPath = GenerateSocketPath();
	QFile::remove(_socketPath);

	_server = std::make_unique<QLocalServer>();
	_server->setSocketOptions(QLocalServer::UserAccessOption);
	if (!_server->listen(_socketPath)) {
		_server.reset();
		_socketPath.clear();
		return false;
	}
	if (::chmod(QFile::encodeName(_socketPath).constData(), 0600) != 0) {
		_server->close();
		_server.reset();
		return false;
	}

	QObject::connect(
		_server.get(),
		&QLocalServer::newConnection,
		_server.get(),
		[this] { acceptConnection(); });

	auto helperEnv = env;
#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	if (::Platform::IsWayland()) {
		const auto glBackend = Ui::GL::ChooseBackendDefault(
			Ui::GL::CheckCapabilities());
		const auto rhiOpenGL = (glBackend == Ui::GL::Backend::QRhi)
			&& !Ui::GL::WidgetsRhiVulkan();
		const auto gpu = (glBackend == Ui::GL::Backend::OpenGL) || rhiOpenGL;
		[[maybe_unused]] static const auto Inited = [&] {
			QQuickWindow::setGraphicsApi(gpu
				? QSGRendererInterface::OpenGL
				: QSGRendererInterface::Software);
			return true;
		}();
		const auto socketName = QByteArray("td-webview-wl-")
			+ QByteArray::number(QCoreApplication::applicationPid())
			+ '-'
			+ GenerateTokenHex(6).toLatin1();
		_outputWidget = base::make_unique_q<QQuickWidget>();
		_wayland = base::make_unique_q<Compositor>(socketName, gpu, true);
		_wayland->setWidget(_outputWidget.get());
		const auto desktopDisplay = env.value(u"WAYLAND_DISPLAY"_q, u"wayland-0"_q);
		helperEnv.insert(u"TD_CEF_DESKTOP_DISPLAY"_q, desktopDisplay);
		helperEnv.insert(u"WAYLAND_DISPLAY"_q, QString::fromUtf8(socketName));
	}
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	PrepareHelperEnvironment(helperEnv, runtimeDir);

	_process = std::make_unique<QProcess>();
	_process->setProcessEnvironment(helperEnv);
	_process->setProcessChannelMode(QProcess::ForwardedChannels);
	QObject::connect(
		_process.get(),
		qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
		_process.get(),
		[this](int, QProcess::ExitStatus) { handleProcessFinished(); });
	QObject::connect(
		_process.get(),
		&QProcess::errorOccurred,
		_process.get(),
		[this](QProcess::ProcessError) { handleProcessFinished(); });

	_process->start(selfExe, { u"-cefwebviewhelper"_q, _socketPath });
	if (!_process->waitForStarted(5000)) {
		stop();
		return false;
	}
	auto &sessions = Registry().sessions;
	std::erase_if(sessions, [](const std::weak_ptr<HelperSession> &w) {
		return w.expired();
	});
	sessions.push_back(weak_from_this());
	return true;
#endif // DESKTOP_APP_CEF_IN_BINARY
}

void HelperSession::stop() {
	if (_stopping) {
		return;
	}
	_stopping = true;
	if (_idleTimer) {
		_idleTimer->stop();
	}
	if (_socket && _socket->isOpen()) {
		const auto bytes = Ipc::SerializePacket({
			{ u"kind"_q, u"sys"_q },
			{ u"op"_q, u"shutdown"_q },
		});
		if (!bytes.isEmpty()) {
			_socket->write(bytes);
			_socket->flush();
		}
		_socket->disconnectFromServer();
		delete base::take(_socket).data();
	}
	_pendingWrites.clear();
	_reader.clear();
	if (_server) {
		_server->close();
		_server.reset();
	}
	if (_process) {
		if (_process->state() != QProcess::NotRunning) {
			if (!_process->waitForFinished(5000)) {
				_process->terminate();
				if (!_process->waitForFinished(400)) {
					_process->kill();
					_process->waitForFinished(300);
				}
			}
		}
		_process.reset();
	}
	if (!_socketPath.isEmpty()) {
		QFile::remove(_socketPath);
		_socketPath.clear();
	}
	notifyAllLost();
}

quint64 HelperSession::nextRequestId() {
	return ++_nextReqId;
}

#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
void HelperSession::registerWidget(quint64 id, QQuickWidget *widget) {
	_wayland->registerWidget(u"desktop-webview-%1"_q.arg(id), widget);
}
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR

void HelperSession::registerInstance(quint64 id, MasterInstance *instance) {
	_instances.emplace(id, instance);
	cancelIdleShutdown();
}

void HelperSession::unregisterInstance(quint64 id) {
	_instances.remove(id);
	if (_instances.empty()) {
		scheduleIdleShutdownIfEmpty();
	}
}

void HelperSession::sendPacket(
		const QJsonObject &json,
		const QByteArray &payload) {
	if (_stopping) {
		return;
	}
	const auto packet = Ipc::SerializePacket(json, payload);
	if (packet.isEmpty()) {
		return;
	}
	if (_socket && _socket->state() == QLocalSocket::ConnectedState) {
		_socket->write(packet);
		_socket->flush();
	} else {
		_pendingWrites.push_back(packet);
	}
}

bool HelperSession::isAlive() const {
	return !_stopping
		&& _process
		&& _process->state() != QProcess::NotRunning;
}

void HelperSession::scheduleIdleShutdownIfEmpty() {
	if (_idleTimer && !_stopping && _instances.empty()) {
		_idleTimer->start();
	}
}

void HelperSession::cancelIdleShutdown() {
	if (_idleTimer) {
		_idleTimer->stop();
	}
}

void HelperSession::acceptConnection() {
	if (!_server || _stopping) {
		return;
	}
	auto *conn = _server->nextPendingConnection();
	if (!conn) {
		return;
	}
	if (_socket) {
		conn->close();
		conn->deleteLater();
		return;
	}
	_socket = conn;
	QObject::connect(conn, &QLocalSocket::readyRead, conn, [this] {
		readSocket();
	});
	QObject::connect(conn, &QLocalSocket::disconnected, conn, [this] {
		handleSocketDisconnected();
	});
	for (const auto &packet : _pendingWrites) {
		_socket->write(packet);
	}
	_pendingWrites.clear();
	_socket->flush();
}

void HelperSession::readSocket() {
	if (!_socket || _stopping) {
		return;
	}
	const auto guard = shared_from_this();
	const auto ok = _reader.consume(
		_socket.data(),
		[&](const QJsonObject &json, const QByteArray &payload) {
			const auto instanceId = quint64(json.value(u"id"_q).toInteger());
			if (const auto it = _instances.find(instanceId);
					it != _instances.end()) {
				it->second->handlePacket(json, payload);
			}
		});
	if (!ok) {
		handleSocketDisconnected();
	}
}

void HelperSession::handleSocketDisconnected() {
	if (const auto socket = base::take(_socket)) {
		socket->deleteLater();
	}
	if (!_stopping) {
		notifyAllLost();
	}
}

void HelperSession::handleProcessFinished() {
	if (_stopping) {
		return;
	}
	const auto guard = shared_from_this();
	auto &reg = Registry();
	if (reg.sharedSession.get() == this) {
		reg.sharedSession.reset();
	}
	notifyAllLost();
}

void HelperSession::notifyAllLost() {
	auto copy = _instances;
	_instances.clear();
	for (const auto &[id, instance] : copy) {
		if (instance) {
			instance->handleSessionLost();
		}
	}
}

MasterInstance::MasterInstance(
	std::shared_ptr<HelperSession> session,
	quint64 instanceId)
: _session(std::move(session))
, _id(instanceId) {
}

MasterInstance::~MasterInstance() {
	_destroying = true;
	if (_registered && _session) {
		if (_session->isAlive()) {
			sendCmd(u"destroy"_q);
		}
		_session->unregisterInstance(_id);
		_registered = false;
	}
	_x11FocusReturnFilter.reset();
	_widget.reset();
	if (_createLoop && _createLoop->isRunning()) {
		_createLoop->quit();
	}
}

bool MasterInstance::create(Config config) {
	if (!_session) {
		return false;
	}
	_mode = config.mode;
	_isX11 = ::Platform::IsX11();
	_isWaylandEmbedded = !_isX11
		&& ::Platform::IsWayland()
		&& (_mode == WindowMode::Embedded);

	if (!config.restrictedOrigin.empty()
		&& config.restrictedContentSecurityPolicy.empty()) {
		return false;
	}

	_messageHandler = std::move(config.messageHandler);
	_navigationPolicyHandler = std::move(config.navigationPolicyHandler);
	_navigationStartHandler = std::move(config.navigationStartHandler);
	_navigationDoneHandler = std::move(config.navigationDoneHandler);
	_externalWindowCloseHandler = std::move(config.externalWindowCloseHandler);
	_fullscreenChangedHandler = std::move(config.fullscreenChangedHandler);
	_dialogHandler = std::move(config.dialogHandler);
	_asyncDialogHandler = std::move(config.asyncDialogHandler);
	_permissionHandler = std::move(config.permissionHandler);
	_dataRequestHandler = std::move(config.dataRequestHandler);

#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	if (_isWaylandEmbedded) {
		auto quick = base::make_unique_q<QQuickWidget>(config.parent);
		quick->setClearColor(config.opaqueBg);
		quick->setFocusPolicy(Qt::StrongFocus);
		_session->registerWidget(_id, quick.get());
		_widget = std::move(quick);

		base::install_event_filter(_widget.get(), [=](not_null<QEvent*> e) {
			const auto type = e->type();
			if (type == QEvent::Resize) {
				const auto size = static_cast<QResizeEvent*>(e.get())->size();
				sendCmd(u"resize"_q, {
					{ u"w"_q, size.width() },
					{ u"h"_q, size.height() },
				});
			} else if (type == QEvent::Show || type == QEvent::Hide) {
				sendCmd(u"setVisible"_q, {
					{ u"visible"_q, type == QEvent::Show },
				});
			}
			return base::EventFilterResult::Continue;
		});
	}
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR

	if (!_session->isAlive()) {
		return false;
	}

	_session->registerInstance(_id, this);
	_registered = true;

	const auto reqId = _session->nextRequestId();
	QJsonObject cfg{
		{ u"r"_q, config.opaqueBg.red() },
		{ u"g"_q, config.opaqueBg.green() },
		{ u"b"_q, config.opaqueBg.blue() },
		{ u"a"_q, config.opaqueBg.alpha() },
		{ u"dataProtocolOverride"_q, QString::fromStdString(config.dataProtocolOverride) },
		{ u"dataRequestRedirectHost"_q, QString::fromStdString(config.dataRequestRedirectHost) },
		{ u"userDataPath"_q, QString::fromStdString(config.userDataPath) },
		{ u"userDataToken"_q, QString::fromLatin1(QByteArray::fromStdString(config.userDataToken).toHex()) },
		{ u"debug"_q, config.debug },
		{ u"safe"_q, config.safe },
		{ u"allowThirdPartyCookies"_q, config.allowThirdPartyCookies },
		{ u"mode"_q, int(config.mode) },
		{ u"windowStyle"_q, int(config.windowStyle) },
		{ u"marginLeft"_q, config.windowMargins.left() },
		{ u"marginTop"_q, config.windowMargins.top() },
		{ u"marginRight"_q, config.windowMargins.right() },
		{ u"marginBottom"_q, config.windowMargins.bottom() },
		{ u"initialWidth"_q, config.initialSize.width() },
		{ u"deviceScale"_q, config.parent ? config.parent->devicePixelRatioF() : (qGuiApp ? qGuiApp->devicePixelRatio() : 1.) },
		{ u"initialHeight"_q, config.initialSize.height() },
		{ u"shellMessageToken"_q, QString::fromStdString(config.shellMessageToken) },
		{ u"restrictedOrigin"_q, QString::fromStdString(config.restrictedOrigin) },
		{ u"restrictedContentSecurityPolicy"_q, QString::fromStdString(config.restrictedContentSecurityPolicy) },
		{ u"hasMessage"_q, bool(_messageHandler) },
		{ u"hasNavPolicy"_q, bool(_navigationPolicyHandler) },
		{ u"hasNavStart"_q, bool(_navigationStartHandler) },
		{ u"hasNavDone"_q, bool(_navigationDoneHandler) },
		{ u"hasExtClose"_q, bool(_externalWindowCloseHandler) },
		{ u"hasFullscreen"_q, bool(_fullscreenChangedHandler) },
		{ u"hasDialog"_q, bool(_dialogHandler || _asyncDialogHandler) },
		{ u"hasPermission"_q, bool(_permissionHandler) },
		{ u"hasDataRequest"_q, bool(_dataRequestHandler) },
	};

	QEventLoop loop;
	QTimer timeout;
	timeout.setSingleShot(true);
	timeout.setInterval(kCreateTimeoutMs);
	QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
	timeout.start();
	_createLoop = &loop;
	_createResult = false;
	_createWinId = 0;

	_session->sendPacket({
		{ u"kind"_q, u"cmd"_q },
		{ u"op"_q, u"create"_q },
		{ u"id"_q, qint64(_id) },
		{ u"reqId"_q, qint64(reqId) },
		{ u"config"_q, cfg },
	});

	loop.exec();
	_createLoop = nullptr;

	if (!_createResult) {
		return false;
	}

	if (_mode == WindowMode::External) {
		_widget = base::make_unique_q<QWidget>(config.parent);
	} else if (_mode == WindowMode::Embedded && !_widget) {
		if (_isX11 && _createWinId) {
			setupX11Container(_createWinId, config.parent);
		} else if (!_isX11) {
			_widget = base::make_unique_q<QWidget>(config.parent);
			base::install_event_filter(_widget.get(), [=](not_null<QEvent*> e) {
				if (e->type() == QEvent::Resize) {
					const auto size = static_cast<QResizeEvent*>(e.get())->size();
					sendCmd(u"resize"_q, {
						{ u"w"_q, size.width() },
						{ u"h"_q, size.height() },
					});
				}
				return base::EventFilterResult::Continue;
			});
		} else {
			return false;
		}
	}

	return true;
}

void MasterInstance::setupX11Container(quint64 winId, QWidget *parent) {
	_widget.reset(
		QWidget::createWindowContainer(
			QWindow::fromWinId(WId(winId)),
			parent,
			Qt::FramelessWindowHint));
	if (!_widget) {
		return;
	}
	base::install_event_filter(_widget.get(), [=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Resize) {
			const auto size = static_cast<QResizeEvent*>(e.get())->size();
			sendCmd(u"resize"_q, {
				{ u"w"_q, size.width() },
				{ u"h"_q, size.height() },
			});
		} else if (type == QEvent::Show || type == QEvent::Hide) {
			sendCmd(u"setVisible"_q, {
				{ u"visible"_q, type == QEvent::Show },
			});
			if (type == QEvent::Show) {
				const auto window = _widget->window()->windowHandle();
				if (window) {
					_x11FocusReturnFilter.reset(base::install_event_filter(
						window,
						[=](not_null<QEvent*> event) {
							if (event->type() == QEvent::MouseButtonPress
									&& !QGuiApplication::focusWindow()) {
								FocusX11Window(window->winId());
							}
							return base::EventFilterResult::Continue;
						}).get());
				}
			}
		}
		return base::EventFilterResult::Continue;
	});
}

void MasterInstance::finishCreateWait(bool ok, quint64 winId) {
	_createResult = ok;
	_createWinId = winId;
	if (_createLoop && _createLoop->isRunning()) {
		_createLoop->quit();
	}
}

void MasterInstance::sendCmd(const QString &op, QJsonObject args) {
	if (!_session || !_session->isAlive()) {
		return;
	}
	args.insert(u"kind"_q, u"cmd"_q);
	args.insert(u"op"_q, op);
	args.insert(u"id"_q, qint64(_id));
	_session->sendPacket(args);
}

void MasterInstance::sendReply(
		quint64 reqId,
		QJsonObject args,
		const QByteArray &payload) {
	if (!_session || !_session->isAlive()) {
		return;
	}
	args.insert(u"kind"_q, u"reply"_q);
	args.insert(u"id"_q, qint64(_id));
	args.insert(u"reqId"_q, qint64(reqId));
	_session->sendPacket(args, payload);
}

void MasterInstance::navigate(std::string url) {
	sendCmd(u"navigate"_q, { { u"url"_q, QString::fromStdString(url) } });
}

void MasterInstance::navigateToData(std::string id) {
	sendCmd(u"navigateToData"_q, { { u"dataId"_q, QString::fromStdString(id) } });
}

void MasterInstance::loadHtml(std::string html, std::string baseUrl) {
	sendCmd(u"loadHtml"_q, {
		{ u"html"_q, QString::fromStdString(html) },
		{ u"baseUrl"_q, QString::fromStdString(baseUrl) },
	});
}

void MasterInstance::reload() {
	sendCmd(u"reload"_q);
}

void MasterInstance::init(std::string js) {
	sendCmd(u"init"_q, { { u"js"_q, QString::fromStdString(js) } });
}

void MasterInstance::initAllFrames(std::string js) {
	sendCmd(u"initAllFrames"_q, { { u"js"_q, QString::fromStdString(js) } });
}

void MasterInstance::eval(std::string js) {
	sendCmd(u"eval"_q, { { u"js"_q, QString::fromStdString(js) } });
}

void MasterInstance::focus() {
	if (_mode != WindowMode::External) {
		if (_widget) {
			_widget->activateWindow();
			_widget->setFocus(Qt::OtherFocusReason);
		}
		sendCmd(u"focus"_q);
		return;
	}
	InvokeQueued(qApp, crl::guard(this, [=] {
		base::Platform::RunWithXdgActivationToken(crl::guard(
			this,
			[=](const QString &token) {
				sendCmd(u"focus"_q, { { u"token"_q, token } });
			}));
	}));
}

void MasterInstance::setInteractionHandler(Fn<void()> handler) {
	_interactionHandler = std::move(handler);
	sendCmd(u"setInteraction"_q, { { u"enabled"_q, bool(_interactionHandler) } });
}

void MasterInstance::setOpaqueBg(QColor opaqueBg) {
#ifdef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	if (_isWaylandEmbedded) {
		if (const auto quick = qobject_cast<QQuickWidget*>(_widget.get())) {
			quick->setClearColor(opaqueBg);
		}
	}
#endif // DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	sendCmd(u"setOpaqueBg"_q, {
		{ u"r"_q, opaqueBg.red() },
		{ u"g"_q, opaqueBg.green() },
		{ u"b"_q, opaqueBg.blue() },
		{ u"a"_q, opaqueBg.alpha() },
	});
}

void MasterInstance::setFullscreen(bool fullscreen) {
	sendCmd(u"setFullscreen"_q, { { u"fullscreen"_q, fullscreen } });
}

void MasterInstance::setInputBlocked(bool blocked) {
	sendCmd(u"setInputBlocked"_q, { { u"blocked"_q, blocked } });
}

void MasterInstance::setVisible(bool visible) {
	if (_mode == WindowMode::Embedded && _widget) {
		_widget->setVisible(visible);
	}
	sendCmd(u"setVisible"_q, { { u"visible"_q, visible } });
}

QWidget *MasterInstance::widget() {
	return _widget.get();
}

PopupAnchor MasterInstance::popupAnchor() {
	return PopupAnchor{
		.outerSize = _externalOuterSize,
		.transientParent = _externalTransientParent,
	};
}

void MasterInstance::refreshNavigationHistoryState() {
	sendCmd(u"refreshHistory"_q);
}

rpl::producer<NavigationHistoryState> MasterInstance::navigationHistoryState() {
	return _navigationHistoryState.value();
}

ZoomController *MasterInstance::zoomController() {
	return this;
}

rpl::producer<int> MasterInstance::zoomValue() {
	return _zoomValue.value();
}

void MasterInstance::setZoom(int zoom) {
	sendCmd(u"setZoom"_q, { { u"zoom"_q, zoom } });
}

void MasterInstance::handleSessionLost() {
	finishCreateWait(false, 0);
	_registered = false;
	if (!_destroying) {
		_x11FocusReturnFilter.reset();
		_widget.reset();
	}
}

void MasterInstance::handlePacket(
		const QJsonObject &json,
		const QByteArray &payload) {
	const auto kind = json.value(u"kind"_q).toString();
	const auto op = json.value(u"op"_q).toString();

	if (kind == u"event"_q) {
		if (op == u"created"_q) {
			finishCreateWait(
				json.value(u"ok"_q).toBool(),
				quint64(json.value(u"winId"_q).toInteger()));
		} else if (op == u"message"_q) {
			if (_messageHandler) {
				_messageHandler(Message{
					.text = json.value(u"text"_q).toString().toStdString(),
					.sourceUrl = json.value(u"sourceUrl"_q).toString().toStdString(),
				});
			}
		} else if (op == u"navStart"_q) {
			if (_navigationStartHandler) {
				_navigationStartHandler();
			}
		} else if (op == u"navDone"_q) {
			if (_navigationDoneHandler) {
				_navigationDoneHandler(json.value(u"success"_q).toBool());
			}
		} else if (op == u"extClose"_q) {
			if (_externalWindowCloseHandler) {
				_externalWindowCloseHandler();
			}
		} else if (op == u"fullscreenChanged"_q) {
			if (_fullscreenChangedHandler) {
				_fullscreenChangedHandler(json.value(u"fullscreen"_q).toBool());
			}
		} else if (op == u"interaction"_q) {
			if (_interactionHandler) {
				_interactionHandler();
			}
		} else if (op == u"historyState"_q) {
			_navigationHistoryState = NavigationHistoryState{
				.url = json.value(u"url"_q).toString().toStdString(),
				.title = json.value(u"title"_q).toString().toStdString(),
				.canGoBack = json.value(u"canGoBack"_q).toBool(),
				.canGoForward = json.value(u"canGoForward"_q).toBool(),
			};
		} else if (op == u"zoom"_q) {
			_zoomValue = json.value(u"value"_q).toInt(100);
		} else if (op == u"extWindowState"_q) {
			const auto w = json.value(u"w"_q).toInt();
			const auto h = json.value(u"h"_q).toInt();
			_externalOuterSize = (w > 0 && h > 0)
				? std::optional<QSize>(QSize(w, h))
				: std::nullopt;
			const auto x11Id = quint64(json.value(u"x11WinId"_q).toInteger());
			if (x11Id) {
				_externalTransientParent = {
					.type = Ui::Platform::ForeignParent::Type::X11,
					.x11 = x11Id,
				};
			}
		} else if (op == u"cursor"_q) {
			if (_mode == WindowMode::Embedded && _widget) {
				const auto shape = json.value(u"shape"_q).toInt(
					int(Qt::ArrowCursor));
				if (shape >= int(Qt::ArrowCursor)
					&& shape <= int(Qt::DragLinkCursor)) {
					_widget->setCursor(
						QCursor(static_cast<Qt::CursorShape>(shape)));
				} else {
					_widget->unsetCursor();
				}
			}
		}
		return;
	}

	if (kind != u"rpc"_q) {
		return;
	}
	const auto reqId = quint64(json.value(u"reqId"_q).toInteger());

	if (op == u"navPolicy"_q) {
		const auto url = json.value(u"url"_q).toString();
		const auto newWindow = json.value(u"newWindow"_q).toBool();
		const auto allowed = _navigationPolicyHandler
			? _navigationPolicyHandler(url.toStdString(), newWindow)
			: true;
		if (newWindow && allowed) {
			const auto parsed = QUrl::fromEncoded(url.toUtf8());
			const auto scheme = parsed.scheme().toLower();
			if (parsed.isValid() && (scheme == u"http"_q || scheme == u"https"_q)) {
				QDesktopServices::openUrl(parsed);
			}
		}
		sendReply(reqId, { { u"allowed"_q, allowed } });
	} else if (op == u"dialog"_q) {
		DialogArgs args;
		args.parent = _widget.get();
		args.transientParent = _externalTransientParent;
		args.type = static_cast<DialogType>(json.value(u"type"_q).toInt());
		args.value = json.value(u"value"_q).toString().toStdString();
		args.text = json.value(u"text"_q).toString().toStdString();
		args.url = json.value(u"url"_q).toString().toStdString();
		const auto finish = crl::guard(this, [=, this](DialogResult res) {
			sendReply(reqId, {
				{ u"accepted"_q, res.accepted },
				{ u"text"_q, QString::fromStdString(res.text) },
			});
		});
		if (_asyncDialogHandler && _asyncDialogHandler(args, finish)) {
			return;
		}
		auto res = DialogResult();
		if (_dialogHandler) {
			res = _dialogHandler(std::move(args));
		}
		finish(std::move(res));
	} else if (op == u"permission"_q) {
		if (!_permissionHandler) {
			sendReply(reqId, { { u"allowed"_q, false } });
			return;
		}
		const auto type = static_cast<PermissionType>(
			json.value(u"type"_q).toInt());
		_permissionHandler(type, crl::guard(this, [=, this](bool allowed) {
			sendReply(reqId, { { u"allowed"_q, allowed } });
		}));
	} else if (op == u"dataRequest"_q) {
		if (!_dataRequestHandler) {
			sendReply(reqId, { { u"ok"_q, false } });
			return;
		}
		const auto answered = std::make_shared<std::atomic<bool>>(false);
		const auto weak = base::make_weak(this);
		DataRequest req{
			.id = json.value(u"dataId"_q).toString().toStdString(),
			.offset = std::int64_t(json.value(u"offset"_q).toInteger()),
			.limit = std::int64_t(json.value(u"limit"_q).toInteger()),
			.done = [=](DataResponse resolved) {
				if (answered->exchange(true)) {
					return;
				}
				auto fields = QJsonObject{ { u"ok"_q, bool(resolved.stream) } };
				auto bytes = QByteArray();
				if (resolved.stream) {
					bytes = ReadAllStreamBytes(*resolved.stream);
					fields.insert(u"streamOffset"_q, qint64(resolved.streamOffset));
					fields.insert(u"totalSize"_q, qint64(resolved.totalSize));
					fields.insert(u"mime"_q, QString::fromStdString(resolved.stream->mime()));
				}
				crl::on_main([=] {
					if (weak) {
						weak->sendReply(reqId, fields, bytes);
					}
				});
			},
		};
		const auto status = _dataRequestHandler(std::move(req));
		if (status == DataResult::Failed && !answered->exchange(true)) {
			sendReply(reqId, { { u"ok"_q, false } });
		}
	}
}

void ClearProfiles(const CefStorage::Owner &match) {
	const auto root = CefCacheDirectory();
	if (QDir(root).isAbsolute() && QDir(root).exists()) {
		const auto path = root.toStdString();
		CefStorage::Lock lock(path);
		CefStorage::Invalidate(path, match);
		if (lock) {
			CefStorage::Purge(path);
		}
	}
	for (const auto &weak : Registry().sessions) {
		if (const auto session = weak.lock(); session && session->isAlive()) {
			session->sendPacket({
				{ u"kind"_q, u"cmd"_q },
				{ u"op"_q, u"clearStorage"_q },
				{ u"path"_q, QString::fromStdString(match.path) },
				{ u"token"_q, QString::fromStdString(match.token) },
			});
		}
	}
}

} // namespace

std::optional<int> TryExec(
		[[maybe_unused]] int argc,
		[[maybe_unused]] char *argv[]) {
#ifdef DESKTOP_APP_CEF_IN_BINARY
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg(argv[i]);
		if (arg == "-cefwebviewhelper" || arg.starts_with("--type=")) {
			return CefHelper::Run(argc, argv);
		}
	}
#endif // DESKTOP_APP_CEF_IN_BINARY
	return std::nullopt;
}

bool Supported() {
#ifdef DESKTOP_APP_CEF_IN_BINARY
	return !ResolveRuntimeDirectory().isEmpty();
#else
	return false;
#endif // DESKTOP_APP_CEF_IN_BINARY
}

Available Availability() {
	if (!Supported()) {
		return Available{
			.error = Available::Error::NoWebKitGTK,
			.details = "The CEF webview helper executable was not found.",
		};
	}
	return Available{
		.error = Available::Error::None,
		.customSchemeRequests = true,
		.customRangeRequests = true,
		.customReferer = true,
	};
}

bool HiddenSupported() {
	return Supported();
}

std::unique_ptr<Interface> CreateInstance(Config config) {
#ifndef DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR
	if (!::Platform::IsX11()
		&& ::Platform::IsWayland()
		&& (config.mode == WindowMode::Embedded)) {
		return nullptr;
	}
#endif // !DESKTOP_APP_WEBVIEW_WAYLAND_COMPOSITOR

	auto session = AcquireSharedSession();
	if (!session) {
		return nullptr;
	}

	auto &reg = Registry();
	auto instance = std::make_unique<MasterInstance>(
		std::move(session),
		++reg.nextInstanceId);
	if (!instance->create(std::move(config))) {
		return nullptr;
	}
	return instance;
}

void ClearStorageDataByToken(const std::string &token) {
	if (!token.empty()) {
		ClearProfiles({ {}, QByteArray::fromStdString(token).toHex().toStdString() });
	}
}

void ClearData(const std::string &userDataPath) {
	if (!userDataPath.empty()) {
		ClearProfiles({ userDataPath, {} });
	}
}

void ClearAll() {
	ClearProfiles({});
}

} // namespace Webview::Cef
