#include "Rpc.h"

#include <QJsonArray>

#include <QRegularExpression>

#include "Daemon.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTimer>

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

// The process at the other end of a connected local socket.
pid_t peerPid(qintptr fd) {
#if defined(Q_OS_MACOS)
	pid_t pid = 0;
	socklen_t size = sizeof(pid);
	if (getsockopt(static_cast<int>(fd), SOL_LOCAL, LOCAL_PEEREPID, &pid, &size) != 0) return -1;
	return pid;
#else
	struct ucred credentials {};
	socklen_t size = sizeof(credentials);
	if (getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0) return -1;
	return credentials.pid;
#endif
}

// Send `request` and hand back the one line answering it.
void send(Daemon *daemon, const QJsonDocument &request, int timeoutMs,
		  std::function<void(const QByteArray &answer, const QString &error)> done) {
	auto *socket = new QLocalSocket(daemon);
	auto *timer = new QTimer(socket);
	auto buffer = std::make_shared<QByteArray>();
	auto finished = std::make_shared<bool>(false);
	auto finish = [socket, finished, done](const QByteArray &answer, const QString &error) {
		if (*finished) return;
		*finished = true;
		socket->abort();
		socket->deleteLater();
		done(answer, error);
	};
	timer->setSingleShot(true);
	QObject::connect(timer, &QTimer::timeout, socket, [finish] { finish({}, QObject::tr("The daemon didn't answer")); });
	QObject::connect(socket, &QLocalSocket::connected, socket, [socket, daemon, request, finish] {
		if (!Rpc::servedByDaemon(socket, daemon)) {
			finish({}, QObject::tr("Something other than PrivateDrive's daemon answers on its socket"));
			return;
		}
		const QJsonDocument auth(QJsonObject{{"auth", QString::fromLatin1(daemon->secret())}});
		socket->write(auth.toJson(QJsonDocument::Compact) + "\n" + request.toJson(QJsonDocument::Compact) + "\n");
	});
	QObject::connect(socket, &QLocalSocket::readyRead, socket, [socket, buffer, finish] {
		buffer->append(socket->readAll());
		const qsizetype end = buffer->indexOf('\n');
		if (end < 0) return;
		finish(buffer->left(end), {});
	});
	QObject::connect(socket, &QLocalSocket::errorOccurred, socket, [socket, buffer, finish](QLocalSocket::LocalSocketError) {
		// The answer may have arrived just before the daemon closed.
		if (socket->isOpen()) buffer->append(socket->readAll());
		const qsizetype end = buffer->indexOf('\n');
		if (end >= 0) return finish(buffer->left(end), {});
		finish({}, socket->errorString());
	});
	timer->start(timeoutMs);
	socket->connectToServer(daemon->socketPath());
}

void call(Daemon *daemon, const char *kind, const QString &method, const QString &libraryId,
		  const QJsonValue &payload, Rpc::Answer answer, int timeoutMs = 120000) {
	const QJsonObject body{
		{"method", method},
		{"library_id", libraryId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(libraryId)},
		{"payload", payload},
	};
	const QJsonDocument request(QJsonObject{{QString::fromLatin1(kind), body}});
	send(daemon, request, timeoutMs, [answer](const QByteArray &line, const QString &error) {
		if (!error.isEmpty()) {
			answer({}, error);
			return;
		}
		QJsonParseError parse{};
		const QJsonObject object = QJsonDocument::fromJson(line, &parse).object();
		if (parse.error != QJsonParseError::NoError) {
			answer({}, parse.errorString());
			return;
		}
		if (object.contains("JsonOk")) {
			answer(object.value("JsonOk"), {});
		} else if (object.contains("Error")) {
			answer({}, QString::fromUtf8(QJsonDocument(object.value("Error").toObject()).toJson(QJsonDocument::Compact)));
		} else {
			answer({}, QObject::tr("Unexpected answer from the daemon"));
		}
	});
}

} // namespace

bool Rpc::servedByDaemon(QLocalSocket *socket, Daemon *daemon) {
	return peerPid(socket->socketDescriptor()) == daemon->pid();
}

void Rpc::query(Daemon *daemon, const QString &method, const QString &libraryId, const QJsonValue &payload, Answer answer) {
	call(daemon, "Query", "query:" + method, libraryId, payload, std::move(answer));
}

void Rpc::action(Daemon *daemon, const QString &method, const QString &libraryId, const QJsonValue &payload, Answer answer,
				 int timeoutMs) {
	call(daemon, "Action", "action:" + method + ".input", libraryId, payload, std::move(answer), timeoutMs);
}

void Rpc::ping(Daemon *daemon, std::function<void(bool)> answered) {
	send(daemon, QJsonDocument(QJsonObject{{"Ping", QJsonValue::Null}}), 2000,
		 [answered](const QByteArray &line, const QString &error) {
			 answered(error.isEmpty() && line.trimmed() == "\"Pong\"");
		 });
}

namespace {

QString firstText(const QJsonValue &value) {
	if (value.isString()) return value.toString();
	if (value.isObject())
		for (const QJsonValue &inner : value.toObject())
			if (const QString found = firstText(inner); !found.isEmpty()) return found;
	if (value.isArray())
		for (const QJsonValue &inner : value.toArray())
			if (const QString found = firstText(inner); !found.isEmpty()) return found;
	return {};
}
} // namespace

QString Rpc::readable(const QString &error) {
	const QJsonDocument document = QJsonDocument::fromJson(error.toUtf8());
	QString found = document.isNull() ? error
				  : firstText(document.isObject() ? QJsonValue(document.object()) : QJsonValue(document.array()));
	// Rust's wrappers around the message, such as OperationFailed("…").
	static const QRegularExpression wrapper(R"re(^\w+\("(.*)"\)$)re");
	const QRegularExpressionMatch match = wrapper.match(found);
	if (match.hasMatch()) found = match.captured(1);
	// The daemon's category, which says nothing to the person reading.
	static const QRegularExpression category(
		R"re(^((Invalid input|Internal error|Operation failed|Validation error|Action execution failed|Query execution failed): )+)re",
		QRegularExpression::CaseInsensitiveOption);
	found.remove(category);
	// A sentence starts with a capital.
	if (!found.isEmpty()) found[0] = found.at(0).toUpper();
	return found.isEmpty() ? error : found;
}
