#include "Daemon.h"

#include "Bundle.h"

#include "Rpc.h"

#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>

namespace {

// Development: PRIVATEDRIVE_QT_INSTANCE gives a test copy its own daemon
// and library, apart from the one in use.
QString instanceName() {
#ifndef PD_DEV_HOOKS
	return QStringLiteral("qt");
#endif
	const QString chosen = qEnvironmentVariable("PRIVATEDRIVE_QT_INSTANCE");
	static const QRegularExpression plain("^[a-z0-9-]{1,32}$");
	return plain.match(chosen).hasMatch() ? "qt-" + chosen : QStringLiteral("qt");
}

QString daemonProgram() {
#ifdef PD_DEV_HOOKS
	const QByteArray chosen = qgetenv("PRIVATEDRIVE_DAEMON");
	if (!chosen.isEmpty()) return QString::fromLocal8Bit(chosen);
#endif
	return Bundle::program("sd-daemon");
}

QByteArray freshSecret() {
	QByteArray bytes(32, Qt::Uninitialized);
	QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(bytes.data()), bytes.size() / 4);
	return bytes.toHex();
}

#ifndef PD_MEMORY_SESSION
// Where the daemon keeps its data: the memory-backed directory
// (crates/ram-dir), then this app's own instance inside it.
QString memoryDirectory() {
#if defined(Q_OS_MACOS)
	return QDir::homePath() + "/.privatedrive";
#else
	return qEnvironmentVariable("XDG_RUNTIME_DIR") + "/privatedrive";
#endif
}

bool memoryDirectoryMounted() {
#if defined(Q_OS_MACOS)
	return QStorageInfo(memoryDirectory()).rootPath() == memoryDirectory();
#else
	return QFileInfo::exists(memoryDirectory());
#endif
}

QString dataDirectory() { return memoryDirectory() + "/instances/" + instanceName(); }
#endif

} // namespace

Daemon::Daemon(QObject *parent) : QObject(parent) {}

Daemon::~Daemon() { stop(); }

#ifdef PD_MEMORY_SESSION
// One copy at a time, told by a socket of this app's in the user's own
// temporary folder: a second copy finds the first answering there. Nothing
// is written but the socket itself, which goes when the app does.
bool Daemon::alreadyRunning() {
	static QLocalServer *claimed = nullptr;
	if (claimed) return false;
	const QString name = "privatedrive-" + instanceName();
	QLocalSocket other;
	other.connectToServer(name);
	if (other.waitForConnected(500)) return true;
	auto server = std::make_unique<QLocalServer>();
	server->setSocketOptions(QLocalServer::UserAccessOption);
	if (!server->listen(name)) {
		// Left by a copy that crashed: nothing answers it.
		QLocalServer::removeServer(name);
		if (!server->listen(name)) return false;
	}
	claimed = server.release();
	return false;
}

QString Daemon::dataPath() { return QString(); }
#else
bool Daemon::alreadyRunning() {
	QLocalSocket other;
	other.connectToServer(dataDirectory() + "/daemon.sock");
	return other.waitForConnected(500);
}

QString Daemon::dataPath() { return dataDirectory(); }
#endif

void Daemon::start() {
	const QString program = daemonProgram();
	if (!QFileInfo(program).isExecutable()) {
		emit failed(tr("The daemon isn't built: %1").arg(program));
		return;
	}
	m_secret = freshSecret();
	m_process.setProgram(program);
#ifdef PD_MEMORY_SESSION
	// Its sockets, the only things it makes in the file system, in a new
	// folder of this user's alone (mkdtemp: mode 0700), gone with the app.
	m_sockets = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/pd-XXXXXX");
	if (!m_sockets->isValid()) {
		emit failed(tr("The daemon's folder couldn't be made: %1").arg(m_sockets->errorString()));
		return;
	}
	m_socket = m_sockets->path() + "/daemon.sock";
	m_process.setArguments({"--memory-session", m_sockets->path(), "--rpc-secret-stdin"});
	// No temporary folder: what would write a temporary file fails rather
	// than leave it on a disk.
	QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
	environment.insert("TMPDIR", "/dev/null/privatedrive");
	m_process.setProcessEnvironment(environment);
#else
	m_socket = dataDirectory() + "/daemon.sock";
	m_process.setArguments({"--instance", instanceName(), "--rpc-secret-stdin"});
#endif
	// Nothing it prints is kept: its log is in its memory, and in a test
	// copy (Debug builds) it goes to this app's output.
	m_process.setStandardOutputFile(QProcess::nullDevice());
	m_process.setStandardErrorFile(QProcess::nullDevice());
#ifdef PD_DEV_HOOKS
	if (qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_TRACE") && qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_TRACE_DAEMON"))
		m_process.setProcessChannelMode(QProcess::ForwardedChannels);
#endif
	m_process.start();
	if (!m_process.waitForStarted(5000)) {
		emit failed(tr("The daemon didn't start: %1").arg(m_process.errorString()));
		return;
	}
	// The secret, and nothing else: the pipe stays open until the app ends.
	m_process.write(m_secret + "\n");
	waitUntilReady(600);
}

void Daemon::waitUntilReady(int attemptsLeft) {
	if (m_process.state() != QProcess::Running) {
		emit failed(tr("The daemon stopped while starting (exit code %1)").arg(m_process.exitCode()));
		return;
	}
	Rpc::ping(this, [this, attemptsLeft](bool answered) {
		if (answered) {
			emit ready();
		} else if (attemptsLeft <= 0) {
			emit failed(tr("The daemon didn't answer within a minute"));
		} else {
			QTimer::singleShot(100, this, [this, attemptsLeft] { waitUntilReady(attemptsLeft - 1); });
		}
	});
}

void Daemon::stop() {
	if (m_process.state() == QProcess::NotRunning) return;
	// Its input ending is how it learns the app is gone: it closes its
	// drives and exits.
	m_process.closeWriteChannel();
	if (!m_process.waitForFinished(15000)) {
		m_process.kill();
		m_process.waitForFinished(2000);
	}
#ifdef PD_MEMORY_SESSION
	// Its sockets' folder (empty by now, or holding sockets alone).
	m_sockets.reset();
#else
	releaseMemoryDirectory();
#endif
}

#ifndef PD_MEMORY_SESSION
// Quitting destroys the memory directory, with everything it held, unless
// another PrivateDrive daemon still uses it (as sd_ram_dir::daemon_running).
void Daemon::releaseMemoryDirectory() {
	if (!memoryDirectoryMounted()) return;
#ifdef PD_DEV_HOOKS
	// A test copy leaves it: its test reads what it wrote there, then lets go.
	if (instanceName() != "qt") return;
#endif
	// Every other daemon's socket: the Tauri app's, and any instance's.
	QStringList sockets{memoryDirectory() + "/daemon.sock"};
	for (const QString &instance : QDir(memoryDirectory() + "/instances").entryList(QDir::Dirs | QDir::NoDotAndDotDot))
		sockets.append(memoryDirectory() + "/instances/" + instance + "/daemon.sock");
	for (const QString &socket : std::as_const(sockets)) {
		QLocalSocket other;
		other.connectToServer(socket);
		if (other.waitForConnected(300)) return;
	}
#if defined(Q_OS_MACOS)
	QProcess::execute("/usr/bin/hdiutil", {"detach", memoryDirectory(), "-force"});
#else
	QDir(memoryDirectory()).removeRecursively();
#endif
}
#endif
