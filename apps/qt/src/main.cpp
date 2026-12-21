#include "Daemon.h"
#include "MainWindow.h"
#include "Privacy.h"
#include "Theme.h"

#if defined(Q_OS_MACOS)
#include "MacWindow.h"
#endif

#include <QApplication>
#include <QIcon>
#include <QImageReader>
#include <QMessageBox>

#if defined(Q_OS_UNIX)
#include <QSocketNotifier>

#include <csignal>
#include <sys/socket.h>
#include <unistd.h>

namespace {

// A signal's handler may do almost nothing: it writes a byte, and the
// event loop, reading it, quits.
int g_quitSignal[2] = {-1, -1};

void onQuitSignal(int) {
	const char byte = 1;
	[[maybe_unused]] const ssize_t written = ::write(g_quitSignal[0], &byte, 1);
}

// SIGTERM (logging out, shutting down, kill), SIGINT and SIGHUP quit as the
// Quit command does: unsaved text is asked about, drives mounted for other
// apps finish their uploads and unmount, the service stops and the sockets'
// folder goes. Untreated, they'd end the app on the spot.
void quitOnSignals(QApplication &app) {
	if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_quitSignal) != 0) return;
	auto *notifier = new QSocketNotifier(g_quitSignal[1], QSocketNotifier::Read, &app);
	QObject::connect(notifier, &QSocketNotifier::activated, &app, [] {
		char byte;
		[[maybe_unused]] const ssize_t read = ::read(g_quitSignal[1], &byte, 1);
		QMetaObject::invokeMethod(qApp, &QCoreApplication::quit, Qt::QueuedConnection);
	});
	struct sigaction action {};
	action.sa_handler = onQuitSignal;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	for (const int signal : {SIGTERM, SIGINT, SIGHUP}) ::sigaction(signal, &action, nullptr);
}

} // namespace
#endif

int main(int argc, char *argv[]) {
	// Nothing printed is kept, from the first message on: see Privacy.
	Privacy::keepMessagesNowhere();
#if defined(Q_OS_MACOS)
	keepNoWindowState();
#endif
	// No compiled shaders kept on disk: drawing video and pictures otherwise
	// leaves caches in the home folder, Qt's own and the graphics driver's
	// (Mesa's, NVIDIA's on Linux; read when the driver loads, so set first).
	// Programs opened from PrivateDrive inherit the setting and start their
	// drawing a little slower.
	QCoreApplication::setAttribute(Qt::AA_DisableShaderDiskCache);
#if defined(Q_OS_LINUX)
	qputenv("MESA_SHADER_CACHE_DISABLE", "true");
	qputenv("MESA_GLSL_CACHE_DISABLE", "true");
	qputenv("__GL_SHADER_DISK_CACHE", "0");
#endif
	QApplication app(argc, argv);
#if defined(Q_OS_UNIX)
	quitOnSignals(app);
#endif
	// No picture decodes larger than the work budget (see Memory): a small
	// file claiming enormous dimensions is refused rather than allocated.
	QImageReader::setAllocationLimit(128);
	QApplication::setApplicationName("PrivateDrive");
	QApplication::setOrganizationDomain("privatedrive.app");
	// Before anything else shows or prints: see Privacy.
	Privacy::install(app);
	Theme::apply(app);
	// The icon where the system doesn't take the bundle's (Linux, Windows).
	QApplication::setWindowIcon(QIcon(QStringLiteral(":/PrivateDriveIcon.svg")));
	// One copy at a time: a second would start a second daemon on the same
	// library.
	if (Daemon::alreadyRunning()) {
		QMessageBox::information(nullptr, QObject::tr("PrivateDrive"), QObject::tr("PrivateDrive is already open."));
		return 0;
	}
	MainWindow window;
	// The daemon goes when the app does; stopping it here lets it close its
	// drives before the app exits.
	QObject::connect(&app, &QApplication::aboutToQuit, &window, [&window] { window.daemon().stop(); });
	window.show();
#if defined(Q_OS_MACOS)
	configureNativeWindow(&window);
#endif
	Privacy::setHiddenFromCapture(true);
	return app.exec();
}
