#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>

class Daemon;

// The daemon's events, on one connection that stays open: jobs starting,
// progressing and ending, and files changing in folders being watched.
// Reconnects when the daemon restarts.
class Events : public QObject {
	Q_OBJECT
public:
	explicit Events(Daemon *daemon, QObject *parent = nullptr);
	void start();

signals:
	void event(const QString &type, const QJsonObject &payload);

private:
	void connectNow();
	void readLines();

	Daemon *m_daemon;
	QLocalSocket m_socket;
	QByteArray m_buffer;
	bool m_stopping = false;
};
