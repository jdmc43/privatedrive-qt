#pragma once

#include <QObject>
#include <QProcess>
#include <QString>
#include <QTemporaryDir>

#include <memory>

// The daemon this app runs: started with a fresh secret handed over its
// standard input, which stays open for as long as the app runs, so the
// daemon shuts down with the app however the app ends. It keeps nothing on
// any disk (no data directory, no memory disk): its sockets go in a private
// folder this app makes for them. Built with PRIVATEDRIVE_MEMORY_SESSION=OFF
// it runs the earlier way, as instance "qt" on the shared memory disk.
class Daemon : public QObject {
	Q_OBJECT
public:
	explicit Daemon(QObject *parent = nullptr);
	~Daemon() override;

	void start();
	// Whether another copy of this app (and its daemon) is already open.
	static bool alreadyRunning();
	// This app's daemon's folder in the memory directory; empty when it
	// keeps nothing on any disk.
	static QString dataPath();
	void stop();

	QString socketPath() const { return m_socket; }
	QByteArray secret() const { return m_secret; }
	qint64 pid() const { return m_process.processId(); }

signals:
	void ready();
	void failed(const QString &why);

private:
	void waitUntilReady(int attemptsLeft);
#ifndef PD_MEMORY_SESSION
	void releaseMemoryDirectory();
#endif

	QProcess m_process;
	QByteArray m_secret;
	QString m_socket;
	std::unique_ptr<QTemporaryDir> m_sockets;
};
