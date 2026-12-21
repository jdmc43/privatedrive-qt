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

int main(int argc, char *argv[]) {
	// Nothing printed is kept, from the first message on: see Privacy.
	Privacy::keepMessagesNowhere();
#if defined(Q_OS_MACOS)
	keepNoWindowState();
#endif
	QApplication app(argc, argv);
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
