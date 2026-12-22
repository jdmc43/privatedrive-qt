// Development builds only: a test script drives the window as a person
// would (clicks, double-clicks, menus, sheets, drags) and checks what it
// shows. Set PRIVATEDRIVE_QT_SCRIPT to steps separated by ";":
//
//   go:<path>|drive:<id>[/path]   open a folder or drive
//   sidebar:<title>               click a sidebar row
//   button:<tooltip>              click a button (menus open; see menu:)
//   menu:<item>[><item>]          choose from the open menu (submenus by >)
//   action:<title>                a menu bar command (as its shortcut does)
//   dblclick:<name>               double-click a row (list or icons)
//   select:<name>[|<name>]        select rows
//   dropon:<name>                 drag the selection onto a row
//   dropfiles:<target>:<paths>    drop files from "another app" (paths by |)
//                                 on a sidebar row (a path or drive:<id>),
//                                 row=<name> (a folder) or here (the list)
//   sheet[:<text>]                fill the open sheet's field and accept
//   sheetcancel                   cancel the open sheet
//   sheetclick:<text>             click the sheet's button with this text
//                                 (or tooltip)
//   type:<hint>=<text>            fill the field showing this hint when empty
//   check:<text>                  click the check box starting with this text
//   search:<text>                 search the folder
//   rightclick:<name>             the context menu of a row (then menu:)
//   rightclickground              the context menu of the folder itself
//   sidebarmenu:<title>           a sidebar row's context menu (then menu:)
//   key:<keys>                    a shortcut, e.g. key:Return, key:Space
//   termtype:<line>               type a line into the open terminal
//   termkey:<key>                 press Escape, Up, Tab..., or type text
//   edittext:<text>               type at the end of Quick Preview's editor
//   seek:<seconds>                move the player
//   pasteboard:<kind>=<value>     put on the test's own pasteboard (image, tiff,
//                                 link, text, html, files, promised)
//   dropapp:<target>              drop what another app dragged (the test
//                                 pasteboard's), on a target as dropfiles
//   appstate:active|inactive      PrivateDrive in front or not
//   settings[:<page>]             open Settings (at general, appearance, privacy
//                                 or about); settingsclose closes it
//   writefile:<path>=<text>       change a file, as another program would
//   wait:<ms>                     wait
//   shot:<name>                   save the window to /tmp/pd-t-<name>.png
//   expect:<check>                count=N, state=Ready|Reading|Waiting|Failed,
//                                 location=, has=, lacks=, selected=a|b,
//                                 first=<name>, order=a|b|c,
//                                 note~text, nonote, status~text,
//                                 view=list|icons, inspector=shown|hidden,
//                                 preview=shown|hidden, sheet~text, nosheet,
//                                 kinds=drawn (file kinds' icons),
//                                 nopicture, noplayer (Quick Preview
//                                 holds none),
//                                 menuitem=<title>, nomenuitem=<title> (in
//                                 the open menu, or else the window's
//                                 commands: its menus' and shortcuts),
//                                 popup~text, file=<path>, nofile=<path>,
//                                 inspected~text, theme=dark|light,
//                                 enabled=<button>, disabled=<button>,
//                                 sidebar=<title>, nosidebar=<title>,
//                                 terminal~text (its screen), noterminal,
//                                 editor~text, filetext=<path>~text (or
//                                 ~CRLF), thumbnail=<name>, media~text,
//                                 media=<seconds played at least>, zoom~text,
//                                 privacy~text, settings~text, nosettings,
//                                 protection~text, vaultreplies (reads from a
//                                 fake drive keep to their limits),
//                                 budget=idle, memory~text, previewnote~text,
//                                 tabs=a|*b (one tab: (one tab)),
//                                 columns=<on the way>|…|<open folder>,
//                                 where=<result>~<its folder>,
//                                 noteclicks=yes|no,
//                                 view=list|icons|columns,
//                                 diagnostics=read|~text, renaming=<selected
//                                 part of the name>, notrenaming
//   columnclick:<n>:<name>        click a row in the column view's n-th column
//   inline:<name>                 enter a name being edited in place
//                                 (inlinecancel leaves it)
//
// Each step waits until the folder has settled (no listing in flight, no
// job running); a step starting with "!" doesn't wait (to stop a job), one
// starting with "?" may not apply. Results are printed as "[check] PASS/FAIL"; the app quits
// at the end. Paths may start with "~".
#ifdef PD_DEV_HOOKS

#include "Columns.h"
#include "Dialogs.h"
#include "FileModel.h"
#include "Jobs.h"
#include "MainWindow.h"
#include "Memory.h"
#include "Vault.h"
#include "Intake.h"
#include "Privacy.h"
#include "Protection.h"
#include "Settings.h"
#include "Panels.h"
#include "Terminal.h"
#include "Preview.h"
#include "Theme.h"
#include "Views.h"
#include "Widgets.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QTextCursor>
#include <QPlainTextEdit>
#include <QFile>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QKeyEvent>
#include <QAccessible>
#include <QMediaPlayer>
#include <QPdfView>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QShortcut>
#include <QStackedWidget>
#include <QTextDocument>
#include <QStandardPaths>
#include <QTimer>

namespace {

QString expand(QString path) {
	if (path.startsWith('~')) path.replace(0, 1, QDir::homePath());
	return path;
}

// The person's own folders are never shown to a test: a folder may be
// opened only inside the test's START folder or a temporary folder (test
// fixtures), or in a drive (the test drive).
bool personal(QString target) {
	if (target.isEmpty() || target.startsWith("drive:") || target.startsWith("container:") || !target.startsWith('/'))
		return false;
	target = QFileInfo(target).absoluteFilePath();
	QStringList allowed{QDir::tempPath(), QStandardPaths::writableLocation(QStandardPaths::TempLocation), "/tmp",
						"/private/tmp", "/var/folders", "/private/var/folders"};
	const QString start = qEnvironmentVariable("PRIVATEDRIVE_QT_START");
	if (start.startsWith('/')) allowed << start;
	for (const QString &root : allowed)
		if (!root.isEmpty() && (target == root || target.startsWith(QDir(root).absolutePath() + '/'))) return false;
	return true;
}

// While a slow check looks again, its misses aren't reported.
bool g_quiet = false;

void report(bool pass, const QString &step, const QString &actual = {}) {
	if (g_quiet) return;
	fprintf(stderr, "[check] %s %s%s\n", pass ? "PASS" : "FAIL", qPrintable(step),
			pass || actual.isEmpty() ? "" : qPrintable(QStringLiteral("  (actual: %1)").arg(actual)));
}

void clickAt(QWidget *target, const QPointF &point, bool twice) {
	QList<QEvent::Type> types{QEvent::MouseButtonPress, QEvent::MouseButtonRelease};
	if (twice) types << QEvent::MouseButtonPress << QEvent::MouseButtonDblClick << QEvent::MouseButtonRelease;
	for (QEvent::Type type : types) {
		QMouseEvent event(type, point, target->mapToGlobal(point), Qt::LeftButton,
						  type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::sendEvent(target, &event);
	}
}

void dragOnto(QWidget *target, const QPoint &point, QMimeData *data) {
	const Qt::DropActions actions = Qt::CopyAction | Qt::MoveAction;
	QDragEnterEvent enter(point, actions, data, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(target, &enter);
	QDragMoveEvent move(point, actions, data, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(target, &move);
	QDropEvent drop(point, actions, data, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(target, &drop);
}

// Popups close when the app isn't the active one, and a test run doesn't
// take the focus from what the person is doing: held open as tool windows.
void holdPopupsOpen() {
	for (QWidget *widget : QApplication::topLevelWidgets())
		if (widget->isVisible() && !qobject_cast<QMenu *>(widget) &&
			(widget->windowFlags() & Qt::WindowType_Mask) == Qt::Popup) {
			const QPoint at = widget->pos();
			widget->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
			widget->setProperty("heldOpen", true);
			widget->move(at);
			widget->show();
		}
}

void closeHeldPopups() {
	for (QWidget *widget : QApplication::topLevelWidgets())
		if (widget->isVisible() && widget->property("heldOpen").toBool()) {
			// Back to a popup for next time, then closed as a click outside does.
			widget->setWindowFlags(Qt::Popup | Qt::FramelessWindowHint);
			widget->setProperty("heldOpen", false);
			widget->close();
		}
}

QWidget *openPopup() {
	for (QWidget *widget : QApplication::topLevelWidgets())
		if (widget->isVisible() && !qobject_cast<QMenu *>(widget) && !qobject_cast<QMainWindow *>(widget) &&
			!qobject_cast<Sheet *>(widget) && (widget->windowFlags() & Qt::Tool) == Qt::Tool)
			return widget;
	return nullptr;
}

Sheet *openSheet() {
	// The one in front (a sheet opened from a sheet: the second).
	if (auto *sheet = qobject_cast<Sheet *>(QApplication::activeModalWidget()); sheet && sheet->isVisible()) return sheet;
	for (QWidget *widget : QApplication::topLevelWidgets())
		if (auto *sheet = qobject_cast<Sheet *>(widget); sheet && sheet->isVisible()) return sheet;
	return nullptr;
}

QString textOf(QWidget *root) {
	QStringList texts;
	for (QLabel *label : root->findChildren<QLabel *>()) {
		if (!label->isVisible()) continue;
		QTextDocument document;
		document.setHtml(label->text());
		texts << (label->textFormat() == Qt::PlainText ? label->text() : document.toPlainText());
	}
	for (QAbstractButton *button : root->findChildren<QAbstractButton *>())
		if (button->isVisible() && !button->text().isEmpty()) texts << button->text();
	for (QLineEdit *field : root->findChildren<QLineEdit *>())
		if (field->isVisible() && field->echoMode() == QLineEdit::Normal && !field->text().isEmpty())
			texts << "[" + field->text() + "]";
	return texts.join(" | ");
}

QAction *findAction(const QList<QAction *> &actions, const QString &title) {
	for (QAction *action : actions)
		if (action->text().remove('&') == title) return action;
	return nullptr;
}

} // namespace

void MainWindow::startScript() {
	const QString script = qEnvironmentVariable("PRIVATEDRIVE_QT_SCRIPT");
	if (script.isEmpty()) return;
	m_script = script.split(';', Qt::SkipEmptyParts);
	for (QString &step : m_script) step = step.trimmed();
	// The first folder (or a drive's sheet) gets a moment to appear.
	m_scriptSettle = QDateTime::currentMSecsSinceEpoch() + 1500;
	m_scriptTimer = new QTimer(this);
	connect(m_scriptTimer, &QTimer::timeout, this, &MainWindow::scriptTick);
	m_scriptTimer->start(100);
}

void MainWindow::scriptTick() {
	static bool running = false;
	if (running) return;
	holdPopupsOpen();
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	// Settled: no listing or command in flight, the folder read, no job
	// running, no refresh due.
	const bool busy = m_pending > 0 || m_state == FolderState::Reading || m_jobs->running() > 0 || m_live->isActive() ||
					  m_afterJob->isActive() || (openSheet() && openSheet()->busy());
	// A step marked "!" doesn't wait for jobs (to stop one while it runs).
	const bool urgent = m_scriptAt < m_script.size() && m_script.at(m_scriptAt).startsWith('!');
	if (busy && !urgent) {
		m_scriptSettle = now + 500;
		return;
	}
	if (now < m_scriptSettle && !urgent) return;
	if (m_scriptAt >= m_script.size()) {
		m_scriptTimer->stop();
		fprintf(stderr, "[check] finished: %d failed\n", m_scriptFailures);
		QTimer::singleShot(300, this, &QWidget::close);
		return;
	}
	running = true;
	QString step = m_script.at(m_scriptAt++);
	if (step.startsWith('!')) step.remove(0, 1);
	// A step marked "?" may not apply here (a choice only some setups show).
	const bool optional = step.startsWith('?');
	if (optional) step.remove(0, 1);
	// A click elsewhere closes an open popup; one inside it doesn't.
	bool inside = step.startsWith("expect:popup");
	if (QWidget *popup = openPopup(); popup && step.startsWith("button:"))
		for (QAbstractButton *button : popup->findChildren<QAbstractButton *>())
			inside = inside || (button->isVisible() && button->toolTip() == step.mid(7));
	if (!inside) closeHeldPopups();
	fprintf(stderr, "[step] %s\n", qPrintable(step));
	// What a program prints, or writes, comes when it comes: those checks
	// look again for a few seconds before failing.
	const bool slow = step.startsWith("expect:terminal") || step.startsWith("expect:filetext") ||
					  step.startsWith("expect:file=") || step.startsWith("expect:thumbnail");
	if (slow && !m_retrying) m_retryUntil = QDateTime::currentMSecsSinceEpoch() + 8000;
	if (slow && QDateTime::currentMSecsSinceEpoch() < m_retryUntil) {
		g_quiet = true;
		const bool now = scriptStep(step);
		g_quiet = false;
		if (!now) {
			--m_scriptAt;
			m_retrying = true;
			m_scriptSettle = QDateTime::currentMSecsSinceEpoch() + 300;
			running = false;
			return;
		}
	}
	m_retrying = false;
	const bool ok = scriptStep(step) || optional;
	if (!ok) {
		++m_scriptFailures;
		if (!step.startsWith("expect:")) report(false, step, QStringLiteral("the step couldn't be done"));
	}
	// Commands start jobs whose events come a moment later.
	const bool command = step.startsWith("action:") || step.startsWith("menu:") || step.startsWith("sheet") ||
						 step.startsWith("drop") || step.startsWith("key:");
	m_scriptSettle = qMax(m_scriptSettle, QDateTime::currentMSecsSinceEpoch() + (command ? 1500 : 400));
	running = false;
}

bool MainWindow::scriptStep(const QString &step) {
	const QString verb = step.section(':', 0, 0);
	const QString arg = step.section(':', 1);
	QAbstractItemView *view = activeView();
	auto rowNamed = [this](const QString &name) {
		for (int row = 0; row < m_sorted->rowCount(); ++row)
			if (m_sorted->index(row, 0).data().toString() == name) return m_sorted->index(row, 0);
		return QModelIndex();
	};

	if (verb == "go") {
		const QString target = arg.startsWith("drive:") ? arg : expand(arg);
		if (personal(target)) {
			fprintf(stderr, "[check] refused: a test doesn't open the person's own folders\n");
			return false;
		}
		// Later, outside this step: leaving may ask first, in a sheet that waits.
		QTimer::singleShot(0, this, [this, target] { go(target); });
		return true;
	}
	if (verb == "wait") return m_scriptSettle = QDateTime::currentMSecsSinceEpoch() + arg.toInt(), true;
	if (verb == "expect") {
		const bool pass = check(arg);
		return pass;
	}
	if (verb == "sidebar") {
		for (SidebarItem *item : m_sidebar->findChildren<SidebarItem *>())
			if (item->text() == arg && item->isVisible()) {
				if (personal(item->target())) {
					fprintf(stderr, "[check] refused: a test doesn't open the person's own folders\n");
					return false;
				}
				// Later, outside this step: a click may open a sheet that waits.
				QTimer::singleShot(0, item, [item] { clickAt(item, item->rect().center(), false); });
				return true;
			}
		return false;
	}
	if (verb == "button") {
		for (QAbstractButton *button : findChildren<QAbstractButton *>())
			if (button->toolTip() == arg && button->isVisible() && button->isEnabled()) {
				// A button may open a menu that runs its own loop; the next
				// steps run inside it.
				QTimer::singleShot(0, button, [button] { clickAt(button, button->rect().center(), false); });
				return true;
			}
		QStringList shown;
		for (QAbstractButton *button : findChildren<QAbstractButton *>())
			if (button->isVisible() && !button->toolTip().isEmpty()) shown << button->toolTip();
		fprintf(stderr, "[check] buttons there: %s\n", qPrintable(shown.join(", ")));
		return false;
	}
	if (verb == "menu") {
		auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
		QMenu *top = menu;
		const QStringList path = arg.split('>');
		for (int i = 0; menu && i < path.size(); ++i) {
			QAction *action = findAction(menu->actions(), path.at(i));
			if (!action || !action->isEnabled()) break;
			if (i + 1 < path.size()) {
				menu = action->menu();
				continue;
			}
			// As a click does: the menu hides, the command runs (inside the
			// menu's loop, so a sheet it opens can be answered by the next
			// steps), then the menu is done.
			QTimer::singleShot(0, top, [top, action] {
				top->hide();
				action->trigger();
				top->close();
			});
			return true;
		}
		if (top) top->close();
		return false;
	}
	if (verb == "action") {
		QAction *action = findAction(actions(), arg);
		if (!action || !action->isEnabled()) return false;
		QTimer::singleShot(0, action, &QAction::trigger);
		return true;
	}
	if (verb == "dblclick") {
		const QModelIndex at = rowNamed(arg);
		if (!at.isValid()) return false;
		view->scrollTo(at);
		const QPoint point = view->visualRect(at).center();
		QTimer::singleShot(0, view, [view, point] { clickAt(view->viewport(), point, true); });
		return true;
	}
	if (verb == "select") {
		m_list->selectionModel()->clearSelection();
		bool all = true;
		for (const QString &name : arg.split('|', Qt::SkipEmptyParts)) {
			const QModelIndex at = rowNamed(name);
			all = all && at.isValid();
			if (!at.isValid()) continue;
			m_list->selectionModel()->select(at, QItemSelectionModel::Select | QItemSelectionModel::Rows);
			m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::NoUpdate);
		}
		return all;
	}
	if (verb == "dropon") {
		const QModelIndex at = rowNamed(arg);
		QModelIndexList sources;
		for (const QModelIndex &row : m_list->selectionModel()->selectedRows()) sources << m_sorted->mapToSource(row);
		if (!at.isValid() || sources.isEmpty()) return false;
		QMimeData *data = m_model->mimeData(sources);
		view->scrollTo(at);
		dragOnto(view->viewport(), view->visualRect(at).center(), data);
		delete data;
		return true;
	}
#ifdef PD_DEV_HOOKS
	if (verb == "pasteboard") {
		// <kind>=<value> on the test's own pasteboard (never the person's
		// clipboard): image=<png path>[|address], tiff=<picture path>,
		// link=<address>|<title>, text=…, html=…, files=<path>|…, promised=
		return Intake::putOnTestPasteboard(arg.section('=', 0, 0), expand(arg.section('=', 1)));
	}
#endif
	if (verb == "dropfiles" || verb == "dropapp") {
		// <target>:<paths>, the target a sidebar row (drive:<id> or a path),
		// row=<name> (a folder in the list) or here (the list's ground).
		// dropapp:<target> drops what another app dragged (a web browser):
		// what's on the test's pasteboard.
		const QString target = arg.startsWith("drive:") ? arg.section(':', 0, 1) : arg.section(':', 0, 0);
		const QString paths = arg.startsWith("drive:") ? arg.section(':', 2) : arg.section(':', 1);
		auto *data = new QMimeData;
		if (verb == "dropapp") {
#if defined(Q_OS_MACOS)
			data->setText(QStringLiteral("(from another app)"));
#else
			// Elsewhere a drop carries its own data: here, what's on the
			// test's clipboard (the offscreen copy's own).
			if (const QMimeData *board = QApplication::clipboard()->mimeData())
				for (const QString &format : board->formats()) data->setData(format, board->data(format));
#endif
		} else {
			QList<QUrl> urls;
			for (const QString &path : paths.split('|', Qt::SkipEmptyParts)) urls << QUrl::fromLocalFile(expand(path));
			data->setUrls(urls);
		}
		bool found = false;
		if (target.startsWith("row=")) {
			const QModelIndex at = rowNamed(target.mid(4));
			if (at.isValid()) {
				found = true;
				view->scrollTo(at);
				dragOnto(view->viewport(), view->visualRect(at).center(), data);
			}
		} else if (target == "here") {
			found = true;
			dragOnto(view->viewport(), QPoint(40, view->viewport()->height() - 10), data);
		} else {
			for (SidebarItem *item : m_sidebar->findChildren<SidebarItem *>())
				if (!found && item->target() == (target.startsWith("drive:") ? target : expand(target))) {
					found = true;
					dragOnto(item, item->rect().center(), data);
				}
		}
		delete data;
		return found;
	}
	if (verb == "sheet" || verb == "sheetcancel") {
		Sheet *sheet = openSheet();
		if (!sheet) return false;
		if (verb == "sheetcancel") return sheet->reject(), true;
		if (!arg.isEmpty() && sheet->field()) sheet->field()->setText(expand(arg));
		QTimer::singleShot(0, sheet, &Sheet::submit);
		return true;
	}
	if (verb == "columnclick") {
		// columnclick:<n>:<name>: a click on a row of the n-th column (from
		// 0, the first; the open folder's is the last).
		const int at = arg.section(':', 0, 0).toInt();
		const QString name = arg.section(':', 1);
		QList<QListView *> shown;
		for (QListView *column : m_columns->findChildren<QListView *>("column"))
			if (column->isVisible()) shown << column;
		shown << m_columns->open();
		if (at < 0 || at >= shown.size()) return false;
		QListView *column = shown.at(at);
		for (int row = 0; row < column->model()->rowCount(); ++row) {
			const QModelIndex index = column->model()->index(row, 0);
			if (index.data().toString() != name) continue;
			column->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
			QTimer::singleShot(0, column, [column, index] { emit column->clicked(index); });
			return true;
		}
		return false;
	}
	if (verb == "inline" || verb == "inlinecancel") {
		// A name edited in place: typed, then Return (or Escape to leave it).
		auto *field = findChild<QLineEdit *>("inlineRename");
		if (!field || !field->isVisible()) return false;
		if (verb == "inline") field->setText(arg);
		const int key = verb == "inline" ? Qt::Key_Return : Qt::Key_Escape;
		QTimer::singleShot(0, field, [field, key] {
			QApplication::postEvent(field, new QKeyEvent(QEvent::KeyPress, key, Qt::NoModifier));
			QApplication::postEvent(field, new QKeyEvent(QEvent::KeyRelease, key, Qt::NoModifier));
		});
		return true;
	}
	if (verb == "sheetclick") {
		// In the sheet in front, or in Settings when no sheet is.
		QWidget *sheet = openSheet();
		if (!sheet) sheet = SettingsWindow::open();
		if (!sheet) return false;
		for (QAbstractButton *button : sheet->findChildren<QAbstractButton *>())
			if ((button->text() == arg || button->toolTip() == arg) && button->isVisible() && button->isEnabled()) {
				QTimer::singleShot(0, button, [button] { clickAt(button, button->rect().center(), false); });
				return true;
			}
		return false;
	}
	if (verb == "type") {
		// type:<placeholder>=<text>: a field in the open sheet (or the window)
		// found by the hint it shows when empty.
		const QString hint = arg.section('=', 0, 0), text = expand(arg.section('=', 1));
		QWidget *root = openSheet() ? static_cast<QWidget *>(openSheet()) : this;
		for (QLineEdit *field : root->findChildren<QLineEdit *>())
			if (field->placeholderText() == hint && field->isVisible()) {
				field->setText(text);
				return true;
			}
		return false;
	}
	if (verb == "check") {
		// A check box or switch in front: a sheet, Settings, or the window.
		Sheet *sheet = openSheet();
		QWidget *front = sheet ? static_cast<QWidget *>(sheet)
					   : SettingsWindow::open() ? static_cast<QWidget *>(SettingsWindow::open())
												: static_cast<QWidget *>(this);
		for (QAbstractButton *box : front->findChildren<QAbstractButton *>())
			if (box->isCheckable() && box->text().startsWith(arg) && box->isVisible()) {
				box->click();
				return true;
			}
		return false;
	}
	if (verb == "settings") {
		// Settings at a page (general, appearance, privacy, about).
		if (arg.isEmpty()) return showSettings(), true;
		SettingsWindow::show(this, settingsHooks(), arg);
		return true;
	}
	if (verb == "settingsclose") {
		if (SettingsWindow *settings = SettingsWindow::open()) settings->close();
		return true;
	}
	if (verb == "search") return m_top->startSearch(arg), true;
	if (verb == "appstate") {
		// PrivateDrive in front or not, as the system would say.
		Privacy::applicationActive(arg == "active");
		return true;
	}
	if (verb == "seek") {
		// The player to this many seconds.
		auto *player = m_preview->findChild<QMediaPlayer *>();
		if (!player) return false;
		player->setPosition(qint64(arg.toDouble() * 1000));
		return true;
	}
	if (verb == "edittext") {
		// Text typed at the end of Quick Preview's editor.
		auto *editor = m_preview->findChild<QPlainTextEdit *>();
		if (!editor || !editor->isVisible() || editor->isReadOnly()) return false;
		editor->moveCursor(QTextCursor::End);
		editor->insertPlainText(arg);
		return true;
	}
	if (verb == "writefile") {
		// A file changed by another program: writefile:<path>=<text>.
		QFile file(expand(arg.section('=', 0, 0)));
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
		file.write(arg.section('=', 1).toUtf8());
		return true;
	}
	if (verb == "termkey") {
		// termkey:Escape, termkey:Up, or text without Return.
		if (!m_terminal->isVisible()) return false;
		m_terminal->view()->press(arg);
		m_scriptSettle = QDateTime::currentMSecsSinceEpoch() + 800;
		return true;
	}
	if (verb == "termtype") {
		// A line typed into the open terminal, then Return.
		if (!m_terminal->isVisible()) return false;
		m_terminal->view()->type(expand(arg));
		m_scriptSettle = QDateTime::currentMSecsSinceEpoch() + 1500;
		return true;
	}
	if (verb == "rightclick") {
		const QModelIndex at = rowNamed(arg);
		if (!at.isValid()) return false;
		m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
		const QPoint where = view->viewport()->mapToGlobal(view->visualRect(at).center());
		QTimer::singleShot(0, this, [this, where] { contextMenu(where); });
		return true;
	}
	if (verb == "rightclickground") {
		m_list->selectionModel()->clear();
		QTimer::singleShot(0, this, [this, view] { contextMenu(view->viewport()->mapToGlobal(QPoint(40, view->viewport()->height() - 10))); });
		return true;
	}
	if (verb == "sidebarmenu") {
		for (SidebarItem *item : m_sidebar->findChildren<SidebarItem *>())
			if (item->text() == arg && item->isVisible()) {
				QTimer::singleShot(0, item, [item] { emit item->customContextMenuRequested(item->rect().center()); });
				return true;
			}
		return false;
	}
	if (verb == "key") {
		// A shortcut as its key would set it off (the view's own, then the
		// window's commands).
		const QKeySequence keys(arg);
		for (QShortcut *shortcut : findChildren<QShortcut *>())
			if (shortcut->key() == keys && shortcut->isEnabled() && qobject_cast<QWidget *>(shortcut->parent())->isVisible()) {
				QTimer::singleShot(0, shortcut, [shortcut] { emit shortcut->activated(); });
				return true;
			}
		for (QAction *action : actions())
			if (action->shortcut() == keys && action->isEnabled()) {
				QTimer::singleShot(0, action, &QAction::trigger);
				return true;
			}
		// Otherwise pressed in the widget with the keyboard (as Quick
		// Preview's Space and arrows).
		if (QWidget *focused = QApplication::focusWidget(); focused && !keys.isEmpty()) {
			const QKeyCombination combination = keys[0];
			QApplication::postEvent(focused, new QKeyEvent(QEvent::KeyPress, combination.key(), combination.keyboardModifiers()));
			QApplication::postEvent(focused, new QKeyEvent(QEvent::KeyRelease, combination.key(), combination.keyboardModifiers()));
			return true;
		}
		return false;
	}
	if (verb == "shot") {
		grab().save(QStringLiteral("/tmp/pd-t-%1.png").arg(arg));
		int n = 1;
		for (QWidget *widget : QApplication::topLevelWidgets())
			if (widget != this && widget->isVisible() && widget->width() > 40)
				widget->grab().save(QStringLiteral("/tmp/pd-t-%1-%2.png").arg(arg).arg(n++));
		return true;
	}
	return false;
}

bool MainWindow::check(const QString &what) {
	const QString key = what.section(QRegularExpression("[=~]"), 0, 0);
	const QString value = what.contains('=') || what.contains('~') ? what.mid(key.size() + 1) : QString();
	QString actual;
	bool pass = false;
	auto names = [this] {
		QStringList all;
		for (int row = 0; row < m_sorted->rowCount(); ++row) all << m_sorted->index(row, 0).data().toString();
		return all;
	};
	if (key == "count") {
		actual = QString::number(m_sorted->rowCount());
		pass = actual == value;
	} else if (key == "first") {
		actual = names().value(0);
		pass = actual == value;
	} else if (key == "order") {
		actual = names().join('|');
		pass = actual == value;
	} else if (key == "state") {
		static const QStringList states{"Ready", "Reading", "Waiting", "Failed"};
		actual = states.at(int(m_state)) + (m_state == FolderState::Failed ? ": " + m_failure : QString());
		pass = actual.startsWith(value);
	} else if (key == "location") {
		actual = m_top->location();
		pass = actual == value;
	} else if (key == "has" || key == "lacks") {
		actual = names().join(", ");
		pass = names().contains(value) == (key == "has");
	} else if (key == "selected") {
		QStringList chosen;
		for (const QModelIndex &row : m_list->selectionModel()->selectedRows()) chosen << row.data().toString();
		chosen.sort();
		QStringList wanted = value.split('|', Qt::SkipEmptyParts);
		wanted.sort();
		actual = chosen.join('|');
		pass = chosen == wanted;
	} else if (key == "note" || key == "nonote") {
		QTextDocument document;
		document.setHtml(m_note->text());
		actual = m_note->isVisible() ? document.toPlainText().simplified() : QStringLiteral("(no note)");
		pass = key == "nonote" ? !m_note->isVisible() : m_note->isVisible() && actual.contains(value);
	} else if (key == "noteclicks") {
		// noteclicks=yes|no: whether the note takes clicks (only with its
		// link to Privacy & Security), or lets them through to the files.
		actual = m_note->testAttribute(Qt::WA_TransparentForMouseEvents) ? "no" : "yes";
		pass = actual == value;
	} else if (key == "status") {
		actual = m_status->text();
		pass = actual.contains(value);
	} else if (key == "view") {
		actual = m_viewMode == ViewMode::Icons ? "icons" : m_viewMode == ViewMode::Columns ? "columns" : "list";
		pass = actual == value;
	} else if (key == "tabs") {
		// tabs=a|*b: the tabs' titles, the shown one starred (none: one tab).
		QStringList titles = m_tabStrip->titles();
		if (m_tabs.size() > 1 && m_tab >= 0 && m_tab < titles.size()) titles[m_tab] = "*" + titles.at(m_tab);
		actual = m_tabs.size() > 1 ? titles.join('|') + (m_tabStrip->isVisible() ? "" : " (bar hidden)") : QStringLiteral("(one tab)");
		pass = actual == value;
	} else if (key == "columns") {
		// columns=a|b|c: the columns' folders, by the name on the way in
		// each earlier column, then the open folder's.
		QStringList shown;
		for (QListView *column : m_columns->findChildren<QListView *>("column"))
			if (column->isVisible()) {
				const QModelIndex on = column->selectionModel()->currentIndex();
				shown << (on.isValid() ? on.data().toString() : QStringLiteral("?"));
			}
		shown << titleOf(here());
		actual = shown.join('|');
		pass = actual == value;
	} else if (key == "inspector") {
		actual = m_inspector->isVisible() ? "shown" : "hidden";
		pass = actual == value;
	} else if (key == "inspected") {
		actual = textOf(m_inspector).simplified();
		pass = actual.contains(value);
	} else if (key == "preview") {
		actual = m_body->currentWidget() == m_preview ? "shown" : "hidden";
		pass = actual == value;
	} else if (key == "previewnote") {
		// previewnote~text: what Quick Preview says of a file it can't show.
		actual = m_preview->note().simplified();
		pass = actual.contains(value);
	} else if (key == "enabled" || key == "disabled") {
		// A button in the open sheet (or the window), by its text.
		QWidget *root = openSheet() ? static_cast<QWidget *>(openSheet()) : this;
		actual = "(no such button)";
		for (QAbstractButton *button : root->findChildren<QAbstractButton *>())
			if ((button->text() == value || button->toolTip() == value) && button->isVisible())
				actual = button->isEnabled() ? "enabled" : "disabled";
		pass = actual == key;
	} else if (key == "sidebar" || key == "nosidebar") {
		QStringList titles;
		for (SidebarItem *item : m_sidebar->findChildren<SidebarItem *>())
			if (item->isVisible()) titles << item->text();
		actual = titles.join(", ");
		pass = titles.contains(value) == (key == "sidebar");
	} else if (key == "privacy") {
		// privacy~capture hidden|shown, cover on|off, covered yes|no,
		// learnable fields 0, accessibility hidden|shown (what an accessibility app is given:
		// the window's children and its first labels' text).
		QAccessibleInterface *window = QAccessible::queryAccessibleInterface(this);
		QString read;
		for (QLabel *label : findChildren<QLabel *>())
			if (label->isVisible() && !label->text().isEmpty())
				if (QAccessibleInterface *made = QAccessible::queryAccessibleInterface(label)) {
					read = made->text(QAccessible::Name);
					if (!read.isEmpty()) break;
				}
		// Fields whose typing input methods may learn (none should).
		int learnable = 0;
		for (QWidget *widget : QApplication::allWidgets())
			if (widget->testAttribute(Qt::WA_InputMethodEnabled) && !(widget->inputMethodHints() & Qt::ImhSensitiveData))
				++learnable;
		auto *cover = findChild<QWidget *>("privacyCover", Qt::FindDirectChildrenOnly);
		actual = QStringLiteral("capture %1, cover %2, covered %3 (panel %4), accessibility %5 (%6 children, read \"%7\"), "
								"learnable fields %8")
					 .arg(Privacy::hiddenFromCapture() ? "hidden" : "shown", Privacy::coverWhenInactive() ? "on" : "off",
						  Privacy::covered() ? "yes" : "no", cover && cover->isVisible() ? "showing" : "none",
						  window && window->childCount() > 0 ? "shown" : "hidden")
					 .arg(window ? window->childCount() : -1)
					 .arg(read)
					 .arg(learnable);
		pass = actual.contains(value);
	} else if (key == "zoom") {
		// zoom~<the zoom shown>, as the label reads; "hidden" when it doesn't
		// show. A PDF's own zoom factor follows.
		auto *label = m_preview->findChild<QAbstractButton *>("zoomLabel");
		auto *pdf = m_preview->findChild<QPdfView *>();
		actual = !label || label->isHidden() ? QStringLiteral("hidden") : label->text();
		if (pdf && pdf->isVisible())
			actual += QStringLiteral(" (pdf %1, %2)").arg(pdf->zoomMode() == QPdfView::ZoomMode::Custom ? "custom" : "fit").arg(pdf->zoomFactor(), 0, 'f', 3);
		pass = actual.contains(value);
	} else if (key == "media") {
		// media~playing, or media=<seconds> played at least.
		auto *player = m_preview->findChild<QMediaPlayer *>();
		if (!player) {
			actual = "(no player)";
		} else {
			const QStringList states{"stopped", "playing", "paused"};
			actual = QStringLiteral("%1 at %2 s of %3 s, %4%5")
						 .arg(states.value(int(player->playbackState())))
						 .arg(player->position() / 1000.0, 0, 'f', 1)
						 .arg(player->duration() / 1000.0, 0, 'f', 1)
						 .arg(player->bufferProgress(), 0, 'f', 2)
						 .arg(player->error() == QMediaPlayer::NoError ? QString() : ", error: " + player->errorString());
		}
		if (what.contains('~')) pass = player && actual.contains(value);
		else pass = player && player->position() >= qint64(value.toDouble() * 1000) && player->error() == QMediaPlayer::NoError;
	} else if (key == "editor") {
		auto *editor = m_preview->findChild<QPlainTextEdit *>();
		actual = editor && editor->isVisible() ? editor->toPlainText().simplified() + (editor->isReadOnly() ? " (read only)" : "")
											   : QStringLiteral("(no editor)");
		pass = editor && editor->isVisible() && actual.contains(value);
	} else if (key == "filetext") {
		// filetext=<path>~<text>, or ~CRLF for Windows line endings.
		QFile file(expand(value.section('~', 0, 0)));
		const QByteArray bytes = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
		const QString wanted = value.section('~', 1);
		actual = QString::fromUtf8(bytes).replace("\r", "\\r").replace("\n", "\\n");
		pass = wanted == "CRLF" ? bytes.contains("\r\n") && !bytes.contains("\n\n") : bytes.contains(wanted.toUtf8());
	} else if (key == "thumbnail") {
		// The row shows a picture made from the file, not its kind's icon.
		actual = "(no such row)";
		for (int row = 0; row < m_sorted->rowCount(); ++row) {
			const QModelIndex at = m_sorted->index(row, 0);
			if (at.data().toString() != value) continue;
			const QVariant decoration = at.data(Qt::DecorationRole);
			const bool picture = decoration.typeId() == QMetaType::QPixmap && !decoration.value<QPixmap>().isNull();
			actual = picture ? "a thumbnail" : "an icon";
		}
		pass = actual == "a thumbnail";
	} else if (key == "terminal" || key == "noterminal") {
		actual = m_terminal->isVisible() ? m_terminal->view()->screenText().simplified() : QStringLiteral("(no terminal)");
		pass = key == "noterminal" ? !m_terminal->isVisible() : m_terminal->isVisible() && actual.contains(value);
	} else if (key == "kinds") {
		// kinds=drawn: every file kind's icon can be read (they're WebP,
		// which Qt reads with a plugin a system may not have).
		QStringList unread;
		for (const QString &name : QDir(":/kinds").entryList(QDir::Files))
			if (QImage(":/kinds/" + name).isNull()) unread << name;
		actual = unread.isEmpty() && !QDir(":/kinds").isEmpty() ? "drawn" : "unread: " + unread.join(", ");
		pass = actual == value;
	} else if (key == "noplayer") {
		// Quick Preview's film player is gone (a moment after it closed).
		actual = m_preview->holdsPlayer() ? "a player" : "none";
		pass = !m_preview->holdsPlayer();
	} else if (key == "message") {
		// message~text: a mail message's headers, note and text.
		actual = m_preview->messageText();
		pass = !actual.isEmpty() && actual.contains(value);
	} else if (key == "nopicture") {
		// Quick Preview holds no picture (once closed).
		actual = m_preview->holdsPicture() ? "a picture" : "none";
		pass = !m_preview->holdsPicture();
	} else if (key == "menuitem" || key == "nomenuitem") {
		QStringList titles;
		std::function<void(const QList<QAction *> &)> collect = [&](const QList<QAction *> &actions) {
			for (QAction *action : actions) {
				if (!action->isSeparator() && action->isVisible()) titles << action->text().remove('&');
				if (action->menu()) collect(action->menu()->actions());
			}
		};
		if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) collect(menu->actions());
		else collect(actions());
		actual = titles.join(", ");
		pass = titles.contains(value) == (key == "menuitem");
	} else if (key == "sheet" || key == "nosheet") {
		Sheet *sheet = openSheet();
		actual = sheet ? textOf(sheet).simplified() : QStringLiteral("(no sheet)");
		pass = key == "nosheet" ? !sheet : sheet && actual.contains(value);
	} else if (key == "settings" || key == "nosettings") {
		SettingsWindow *settings = SettingsWindow::open();
		actual = settings ? settings->page() + ": " + textOf(settings).simplified() : QStringLiteral("(no settings)");
		pass = key == "nosettings" ? !settings : settings && actual.contains(value);
	} else if (key == "protection") {
		// protection~Encrypted|Not encrypted: the badge in the top bar, its
		// tooltip, and the inspector's.
		QStringList said;
		for (ProtectionBadge *badge : findChildren<ProtectionBadge *>())
			if (badge->isVisible()) said << badge->objectName() + ": " + badge->text() + " (" + badge->toolTip().simplified() + ")";
		actual = said.join(" | ");
		pass = actual.contains(value);
	} else if (key == "popup") {
		QWidget *popup = openPopup();
		actual = popup ? textOf(popup).simplified() : QStringLiteral("(no popup)");
		pass = popup && actual.contains(value);
	} else if (key == "file" || key == "nofile") {
		const bool exists = QFileInfo::exists(expand(value));
		actual = exists ? "exists" : "missing";
		pass = exists == (key == "file");
	} else if (key == "theme") {
		actual = Theme::dark() ? "dark" : "light";
		pass = actual == value;
	} else if (key == "vaultreplies") {
		// Reads from a drive keep to their limits and the range asked for.
		const QStringList problems = Vault::checkReplies();
		actual = problems.isEmpty() ? QStringLiteral("all refused or read as they should be") : problems.join("; ");
		pass = problems.isEmpty();
	} else if (key == "budget") {
		// budget=idle: nothing held for reading or decoding once work is done.
		actual = QStringLiteral("%1 bytes held, %2 at most").arg(Budget::work().used()).arg(Budget::work().peak());
		pass = value == "idle" ? Budget::work().used() == 0 && Budget::work().peak() <= Budget::work().limit() : false;
	} else if (key == "where") {
		// where=<name>~<folder>: a search result, and where it is.
		const QString name = value.section('~', 0, 0), folder = value.section('~', 1);
		actual = QStringLiteral("(no result named %1)").arg(name);
		for (int row = 0; row < m_sorted->rowCount(); ++row) {
			if (m_sorted->index(row, 0).data().toString() != name) continue;
			actual = m_sorted->index(row, FileModel::Where).data().toString();
			if (actual == folder) break;
		}
		pass = actual == folder;
	} else if (key == "renaming" || key == "notrenaming") {
		// renaming=<stem>: a name is edited in place, that much of it selected.
		auto *field = findChild<QLineEdit *>("inlineRename");
		const bool open = field && field->isVisible();
		actual = open ? field->text() + " [" + field->selectedText() + "]" : QStringLiteral("(not renaming)");
		pass = key == "notrenaming" ? !open : open && field->selectedText() == value;
	} else if (key == "diagnostics") {
		// diagnostics=read: the Diagnostics window got the daemon's lines
		// (or that there are none); diagnostics~text: it says this.
		QPlainTextEdit *text = nullptr;
		for (QWidget *top : QApplication::topLevelWidgets())
			if (auto *found = top->findChild<QPlainTextEdit *>("diagnosticsText"); found && top->isVisible()) text = found;
		actual = text ? text->toPlainText().left(400).simplified() : QStringLiteral("(no diagnostics window)");
		pass = text && (value == "read" ? !actual.startsWith("Reading") && !actual.contains("couldn't be read") && !actual.contains("Not available")
										: actual.contains(value));
	} else if (key == "memory") {
		// memory~text: the status bar's memory, and what it's made of.
		showMemory();
		actual = (m_memory->text() + " | " + m_memory->toolTip()).simplified();
		pass = actual.contains(value);
	} else {
		actual = "unknown check";
	}
	report(pass, "expect:" + what, actual);
	return pass;
}

#endif
