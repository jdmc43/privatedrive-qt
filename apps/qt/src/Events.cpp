#include "Events.h"

#include "Daemon.h"
#include "Rpc.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>

Events::Events(Daemon *daemon, QObject *parent) : QObject(parent), m_daemon(daemon) {
	connect(&m_socket, &QLocalSocket::connected, this, [this] {
		if (!Rpc::servedByDaemon(&m_socket, m_daemon)) {
			m_socket.abort();
			return;
		}
		const QJsonObject auth{{"auth", QString::fromLatin1(m_daemon->secret())}};
		// Jobs, and files changing in a folder that was opened (its watcher).
		const QJsonArray types{"JobQueued",		  "JobStarted",			  "JobProgress",	  "JobCompleted", "JobFailed",
							   "JobCancelled",	  "ResourceChanged",	  "ResourceChangedBatch", "ResourceDeleted"};
		const QJsonObject subscribe{{"Subscribe", QJsonObject{{"event_types", types}, {"filter", QJsonValue::Null}}}};
		m_socket.write(QJsonDocument(auth).toJson(QJsonDocument::Compact) + "\n" +
					   QJsonDocument(subscribe).toJson(QJsonDocument::Compact) + "\n");
	});
	connect(&m_socket, &QLocalSocket::readyRead, this, &Events::readLines);
	connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
		if (!m_stopping) QTimer::singleShot(1000, this, &Events::connectNow);
	});
	connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
		if (m_socket.state() == QLocalSocket::UnconnectedState && !m_stopping)
			QTimer::singleShot(1000, this, &Events::connectNow);
	});
}

void Events::start() { connectNow(); }

void Events::connectNow() {
	if (m_socket.state() != QLocalSocket::UnconnectedState) return;
	m_buffer.clear();
	m_socket.connectToServer(m_daemon->socketPath());
}

void Events::readLines() {
	m_buffer.append(m_socket.readAll());
	qsizetype end;
	while ((end = m_buffer.indexOf('\n')) >= 0) {
		const QByteArray line = m_buffer.left(end);
		m_buffer.remove(0, end + 1);
		const QJsonObject message = QJsonDocument::fromJson(line).object();
		const QJsonObject event = message.value("Event").toObject();
		for (auto it = event.constBegin(); it != event.constEnd(); ++it) emit this->event(it.key(), it.value().toObject());
	}
}
