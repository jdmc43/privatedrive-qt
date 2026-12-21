#include "Privacy.h"

#include "Theme.h"

#if defined(Q_OS_MACOS)
#include "MacWindow.h"
#endif

#include <QAccessible>
#include <QAccessibleWidget>
#include <QApplication>
#include <QEvent>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QToolTip>
#include <QVideoWidget>
#include <QWidget>

#if defined(Q_OS_UNIX)
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(Q_OS_WIN)
#include <windows.h>
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#endif

using namespace Theme;

namespace {

bool g_hideFromCapture = true;
bool g_hideFromAccessibility = true;
bool g_coverWhenInactive = false;
bool g_active = true;
bool g_covered = false;

// Development builds only: a test that reads its own window's pixels or
// text (PRIVATEDRIVE_ALLOW_CAPTURE, PRIVATEDRIVE_QT_TRACE).
bool devVariable(const char *name) {
#ifdef PD_DEV_HOOKS
	return qEnvironmentVariableIsSet(name);
#else
	Q_UNUSED(name);
	return false;
#endif
}

// ---- Capture ----------------------------------------------------------------

void applyCapture(QWidget *window) {
	const bool hide = g_hideFromCapture && !devVariable("PRIVATEDRIVE_ALLOW_CAPTURE");
#if defined(Q_OS_MACOS)
	setHiddenFromCapture(window, hide);
#elif defined(Q_OS_WIN)
	// Windows 10 2004 and later; earlier ones black the window out instead.
	const auto handle = reinterpret_cast<HWND>(window->winId());
	if (!SetWindowDisplayAffinity(handle, hide ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE) && hide)
		SetWindowDisplayAffinity(handle, WDA_MONITOR);
#else
	Q_UNUSED(window);
	Q_UNUSED(hide);
#endif
}

// ---- Cover ------------------------------------------------------------------

// A plain panel over a window's contents.
class Cover : public QWidget {
public:
	explicit Cover(QWidget *window) : QWidget(window) {
		setObjectName("privacyCover");
		setAttribute(Qt::WA_NoSystemBackground);
		window->installEventFilter(this);
		setGeometry(window->rect());
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.fillRect(rect(), Color::app);
		const QIcon icon = glyph("eye-slash", Color::inkFaint, "regular");
		const QRect place(width() / 2 - 24, height() / 2 - 36, 48, 48);
		icon.paint(&painter, place);
		painter.setPen(Color::inkFaint);
		painter.drawText(QRect(0, place.bottom() + 10, width(), 24), Qt::AlignHCenter | Qt::AlignTop,
						 QObject::tr("Hidden while PrivateDrive isn't in front"));
	}
	bool eventFilter(QObject *watched, QEvent *event) override {
		if (watched == parent() && event->type() == QEvent::Resize) setGeometry(parentWidget()->rect());
		return false;
	}
};

// Video, and anything else drawn in a window of its own inside the window,
// shows over the window's own pixels: it hides while covered.
const char *HiddenByCover = "pdHiddenByCover";

void coverAll() {
	g_covered = true;
	if (QWidget *popup = QApplication::activePopupWidget()) popup->close();
	QToolTip::hideText();
	for (QWidget *window : QApplication::topLevelWidgets()) {
		if (!window->isVisible() || window->windowType() == Qt::ToolTip || window->windowType() == Qt::Popup) continue;
		for (QWidget *child : window->findChildren<QWidget *>())
			// Not windows of their own (a sheet is a child of the window it
			// belongs to): each is covered itself.
			if (child->isVisible() && !child->isWindow() && (qobject_cast<QVideoWidget *>(child) || child->internalWinId())) {
				child->setProperty(HiddenByCover, true);
				child->hide();
			}
		QWidget *cover = window->findChild<QWidget *>("privacyCover", Qt::FindDirectChildrenOnly);
		if (!cover) cover = new Cover(window);
		cover->setGeometry(window->rect());
		cover->show();
		cover->raise();
		// Drawn now: a screenshot may come right after.
		window->repaint();
	}
}

void uncoverAll() {
	g_covered = false;
	for (QWidget *window : QApplication::topLevelWidgets()) {
		for (QWidget *child : window->findChildren<QWidget *>())
			if (child->property(HiddenByCover).toBool()) {
				child->setProperty(HiddenByCover, QVariant());
				child->show();
			}
		delete window->findChild<QWidget *>("privacyCover", Qt::FindDirectChildrenOnly);
	}
}

QTimer *coverTimer() {
	// Focus passes between PrivateDrive's own windows through a moment
	// with none in front: covering waits that out.
	static QTimer *timer = [] {
		auto *made = new QTimer(qApp);
		made->setSingleShot(true);
		made->setInterval(150);
		QObject::connect(made, &QTimer::timeout, [] {
			if (!g_active && g_coverWhenInactive) coverAll();
		});
		return made;
	}();
	return timer;
}

// ---- Accessibility ----------------------------------------------------------

// What other apps see of a widget through the accessibility interface: a
// blank pane, no names, no children. Assistive apps and anything else
// that reads windows this way would otherwise read every file name.
class Blank : public QAccessibleWidget {
public:
	explicit Blank(QWidget *widget) : QAccessibleWidget(widget, QAccessible::Pane) {}
	QString text(QAccessible::Text) const override { return {}; }
	int childCount() const override { return 0; }
	QAccessibleInterface *child(int) const override { return nullptr; }
	int indexOfChild(const QAccessibleInterface *) const override { return -1; }
	QAccessibleInterface *childAt(int, int) const override { return nullptr; }
};

QAccessibleInterface *shield(const QString &, QObject *object) {
	if (!g_hideFromAccessibility) return nullptr;
	if (auto *widget = qobject_cast<QWidget *>(object)) return new Blank(widget);
	return nullptr;
}

bool screenReaderOn() {
#if defined(Q_OS_MACOS)
	return screenReaderRunning();
#else
	// Elsewhere there's no reliable question to ask: a person who needs a
	// screen reader starts PrivateDrive with PRIVATEDRIVE_ACCESSIBILITY=on.
	return qEnvironmentVariable("PRIVATEDRIVE_ACCESSIBILITY") == QLatin1String("on");
#endif
}

// ---- Every window -----------------------------------------------------------

class Guard : public QObject {
protected:
	bool eventFilter(QObject *watched, QEvent *event) override {
		// What's typed is private: input methods mustn't learn it or keep
		// it for predictions (Windows' and Linux's honour this).
		if (event->type() == QEvent::Polish)
			if (auto *widget = qobject_cast<QWidget *>(watched); widget && widget->testAttribute(Qt::WA_InputMethodEnabled))
				widget->setInputMethodHints(widget->inputMethodHints() | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
		if (event->type() == QEvent::Show)
			if (auto *widget = qobject_cast<QWidget *>(watched); widget && widget->isWindow()) {
				applyCapture(widget);
				// A window that appears while covered (a sheet a job opened).
				if (g_covered && widget->windowType() != Qt::ToolTip && widget->windowType() != Qt::Popup)
					QTimer::singleShot(0, widget, [] {
						if (g_covered) coverAll();
					});
			}
		return false;
	}
};

} // namespace

void Privacy::keepMessagesNowhere() {
	if (devVariable("PRIVATEDRIVE_QT_TRACE") || devVariable("PRIVATEDRIVE_QT_SCRIPT")) return;
	qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &) {});
#if defined(Q_OS_UNIX)
	// Libraries that print themselves (FFmpeg names the file it opens).
	const int null = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
	if (null >= 0) {
		::dup2(null, STDOUT_FILENO);
		::dup2(null, STDERR_FILENO);
		::close(null);
	}
#endif
}

void Privacy::install(QApplication &app) {
	g_hideFromAccessibility = !screenReaderOn();
	QAccessible::installFactory(shield);
	app.installEventFilter(new Guard);
	QObject::connect(&app, &QGuiApplication::applicationStateChanged, &app,
					 [](Qt::ApplicationState state) { applicationActive(state == Qt::ApplicationActive); });
}

bool Privacy::canHideFromCapture() {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
	return true;
#else
	return false;
#endif
}

bool Privacy::hiddenFromCapture() { return canHideFromCapture() && g_hideFromCapture; }

void Privacy::setHiddenFromCapture(bool hidden) {
	g_hideFromCapture = hidden;
	for (QWidget *window : QApplication::topLevelWidgets())
		if (window->testAttribute(Qt::WA_WState_Created)) applyCapture(window);
}

Privacy::CaptureStatus Privacy::captureStatus() {
	if (canHideFromCapture())
		return {hiddenFromCapture(), hiddenFromCapture() ? QObject::tr("Hidden from screenshots and screen recording.")
														 : QObject::tr("Screenshots and screen recording include PrivateDrive.")};
	// Linux: Qt runs on Wayland unless told to use X11 (QT_QPA_PLATFORM).
	const bool wayland = QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
	const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
	const QString lower = desktop.toLower();
	if (!wayland)
		return {false, qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
						   ? QObject::tr("This is an X11 session: any app can capture the screen, PrivateDrive included.")
						   : QObject::tr("PrivateDrive runs through XWayland here, so X11 apps can capture it.")};
	if (lower.contains("gnome") || lower.contains("kde") || lower.contains("plasma"))
		return {true, QObject::tr("%1 on Wayland: an app must ask you before it captures PrivateDrive's windows.").arg(desktop)};
	for (const char *open : {"sway", "hyprland", "river", "wayfire", "niri", "labwc"})
		if (lower.contains(QLatin1String(open)))
			return {false, QObject::tr("%1 lets any app capture the screen without asking.").arg(desktop)};
	return {false, QObject::tr("%1 on Wayland: whether apps must ask before capturing depends on this desktop.")
					   .arg(desktop.isEmpty() ? QObject::tr("This desktop") : desktop)};
}

bool Privacy::coverWhenInactive() { return g_coverWhenInactive; }

void Privacy::setCoverWhenInactive(bool cover) {
	g_coverWhenInactive = cover;
	// Whether PrivateDrive is in front now, not as of the last change.
	g_active = QGuiApplication::applicationState() == Qt::ApplicationActive || devVariable("PRIVATEDRIVE_QT_SCRIPT");
	if (!cover && g_covered) uncoverAll();
	if (cover && !g_active) coverAll();
}

bool Privacy::covered() { return g_covered; }

void Privacy::applicationActive(bool active) {
	g_active = active;
	if (active) {
		coverTimer()->stop();
		if (g_covered) uncoverAll();
	} else if (g_coverWhenInactive) {
		coverTimer()->start();
	}
}

bool Privacy::hiddenFromAccessibility() { return g_hideFromAccessibility; }

void Privacy::setHiddenFromAccessibility(bool hidden) {
	if (hidden == g_hideFromAccessibility) return;
	g_hideFromAccessibility = hidden;
	// What accessibility apps were given is taken back; asked again, they
	// get what the factory now makes.
	for (QWidget *widget : QApplication::allWidgets())
		if (QAccessibleInterface *made = QAccessible::queryAccessibleInterface(widget))
			QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(made));
	for (QWidget *window : QApplication::topLevelWidgets()) {
		if (!window->isVisible()) continue;
		QAccessibleEvent changed(window, QAccessible::ObjectReorder);
		QAccessible::updateAccessibility(&changed);
	}
}
