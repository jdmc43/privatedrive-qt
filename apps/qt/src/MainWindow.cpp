#include "MainWindow.h"
#include "Intake.h"
#include "Privacy.h"
#include "Protection.h"
#include "Settings.h"

#include "Dialogs.h"
#include "Drives.h"
#include "Events.h"
#include "FileModel.h"
#include "Columns.h"
#include "Search.h"
#include "Jobs.h"
#include "Memory.h"
#include "OpeningSheet.h"
#include "Panels.h"
#include "Platform.h"
#include "Preview.h"
#include "Vault.h"
#include "Rpc.h"
#include "Terminal.h"
#include "Thumbnails.h"
#include "Theme.h"
#include "Views.h"
#include "Widgets.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QMenuBar>
#include <QProgressBar>
#include <QStandardPaths>
#include <QMimeData>
#include <QScrollBar>
#include <QSet>
#include <QWindow>
#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLineEdit>
#include <QMouseEvent>
#include <QLabel>
#include <QJsonDocument>
#include <QLocale>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPainter>
#include <QRegularExpression>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#if defined(Q_OS_MACOS)
#include "MacWindow.h"
#endif

#ifndef PD_VERSION
#define PD_VERSION "dev"
#endif

using namespace Theme;

namespace {

// Development builds print what listings answer (PRIVATEDRIVE_QT_TRACE).
bool tracing() {
#ifdef PD_DEV_HOOKS
	static const bool on = qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_TRACE");
	return on;
#else
	return false;
#endif
}

// "1 item", "3 items": English plurals without a translation file.
QString items(int count) { return count == 1 ? QObject::tr("1 item") : QObject::tr("%1 items").arg(count); }

// The workspace: the app's surface, a hairline rim, rounded corners.
class Workspace : public QWidget {
public:
	using QWidget::QWidget;
protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		painter.setPen(QPen(Color::appLine, 1));
		painter.setBrush(Color::app);
		painter.drawRoundedRect(area, 12, 12);
		// A faint highlight along the top edge, as panels had then.
		if (dark()) {
			painter.setPen(QPen(QColor(255, 255, 255, 10), 1));
			painter.drawLine(QPointF(14, 1.5), QPointF(width() - 14, 1.5));
		}
	}
};

bool inDrive(const QJsonObject &sdPath) { return sdPath.contains("Cloud"); }

// Where a file is, as one comparable string: "local:/a/b" or "drive:<id>:/a".
// On this Mac the folder holding it is taken as the system resolves it
// (/var and /private/var are one folder), the name as written (a link is
// itself, not where it points).
QString keyOf(const QJsonObject &sdPath) {
	if (sdPath.contains("Physical")) {
		const QString path = QDir::cleanPath(sdPath.value("Physical").toObject().value("path").toString());
		const QFileInfo file(path);
		const QString folder = QFileInfo(file.path()).canonicalFilePath();
		if (folder.isEmpty() || file.fileName().isEmpty()) return "local:" + path;
		return "local:" + QDir::cleanPath(folder + "/" + file.fileName());
	}
	const QJsonObject cloud = sdPath.value("Cloud").toObject();
	return "drive:" + cloud.value("identifier").toString() + ":" + QDir::cleanPath("/" + cloud.value("path").toString());
}

// A listing's files, as the daemon reports them.
QList<Entry> entriesOf(const QJsonArray &files) {
	QList<Entry> entries;
	entries.reserve(files.size());
	for (const QJsonValue &value : files) {
		const QJsonObject file = value.toObject();
		Entry entry;
		entry.id = file.value("id").toString();
		for (const QJsonValue &tag : file.value("tags").toArray())
			entry.tags.append({tag.toObject().value("id").toString(), tag.toObject().value("name").toString(),
							   tag.toObject().value("color").toString()});
		entry.name = file.value("name").toString();
		const QString extension = file.value("extension").toString();
		if (!extension.isEmpty() && !entry.name.endsWith("." + extension)) entry.name += "." + extension;
		const QString kind = file.value("kind").toString();
		entry.directory = kind == "Directory";
		entry.size = static_cast<qint64>(file.value("size").toDouble());
		entry.modified = QDateTime::fromString(file.value("modified_at").toString(), Qt::ISODateWithMs);
		entry.sdPath = file.value("sd_path").toObject();
		if (entry.sdPath.contains("Physical"))
			entry.localPath = entry.sdPath.value("Physical").toObject().value("path").toString();
		if (!entry.localPath.isEmpty()) {
			// A link to a folder opens as the folder.
			if (kind == "Symlink") entry.directory = QFileInfo(entry.localPath).isDir();
#if defined(Q_OS_MACOS)
			// An app or a document bundle is one file, as in Finder.
			if (entry.directory && entry.name.contains('.') && isPackage(entry.localPath)) entry.directory = false;
#endif
		}
		entries.append(std::move(entry));
	}
	return entries;
}

// The folder holding a file.
QJsonObject parentOf(const QJsonObject &sdPath) {
	if (sdPath.contains("Physical")) {
		QJsonObject physical = sdPath.value("Physical").toObject();
		physical.insert("path", QFileInfo(QDir::cleanPath(physical.value("path").toString())).absolutePath());
		return {{"Physical", physical}};
	}
	QJsonObject cloud = sdPath.value("Cloud").toObject();
	const QString parent = QDir::cleanPath("/" + cloud.value("path").toString()).section('/', 0, -2);
	cloud.insert("path", parent.isEmpty() ? QStringLiteral("/") : parent);
	return {{"Cloud", cloud}};
}

// Whether `inner` is `outer` or inside it.
bool within(const QJsonObject &inner, const QJsonObject &outer) {
	const QString in = keyOf(inner), out = keyOf(outer);
	return in == out || in.startsWith(out.endsWith('/') ? out : out + "/");
}

// The system's file manager, by name, and showing a file in it.
QString fileManagerName() {
#if defined(Q_OS_MACOS)
	return QObject::tr("Finder");
#elif defined(Q_OS_WIN)
	return QObject::tr("File Explorer");
#else
	return QObject::tr("Files");
#endif
}

// What mounting a drive for other apps shows, and to whom, on this system;
// `decrypted` for an encrypted drive.
QString mountWarning(bool decrypted) {
#if defined(Q_OS_MACOS)
	return decrypted ? QObject::tr("Mounting shows this drive’s files, decrypted, to every program on this Mac: Finder, "
								   "Spotlight, Terminal and other apps, which can keep their own copies, thumbnails and "
								   "recent-file lists. macOS reaches a mounted drive through a local connection without "
								   "a password, so while it’s mounted a program in another account on this Mac could "
								   "reach it too. PrivateDrive removes the drive’s folders from Finder’s Recent Folders "
								   "and unmounts it when you unmount or quit; other apps’ records stay. An opened drive "
								   "is readable in PrivateDrive alone.")
					 : QObject::tr("Mounting shows this drive’s files to every program on this Mac: Finder, "
								   "Spotlight, Terminal and other apps, which can keep their own copies, thumbnails "
								   "and recent-file lists. macOS reaches a mounted drive through a local connection "
								   "without a password, so while it’s mounted a program in another account on this "
								   "Mac could reach it too. Opened, it’s readable in PrivateDrive alone.");
#elif defined(Q_OS_LINUX)
	// A FUSE mount without allow_other: its user's programs alone, not
	// other accounts' (nor root's).
	return decrypted ? QObject::tr("Mounting shows this drive’s files, decrypted, to every program you run: the file "
								   "manager, desktop search, terminals and other apps, which can keep their own copies, "
								   "thumbnails and recent-file lists. Other accounts on this computer can’t reach it. "
								   "PrivateDrive unmounts it when you unmount or quit; other apps’ records stay. An "
								   "opened drive is readable in PrivateDrive alone.")
					 : QObject::tr("Mounting shows this drive’s files to every program you run: the file manager, "
								   "desktop search, terminals and other apps, which can keep their own copies, "
								   "thumbnails and recent-file lists. Other accounts on this computer can’t reach it. "
								   "Opened, it’s readable in PrivateDrive alone.");
#else
	return decrypted ? QObject::tr("Mounting shows this drive’s files, decrypted, to every program on this PC, which can "
								   "keep their own copies, thumbnails and recent-file lists. PrivateDrive unmounts it "
								   "when you unmount or quit; other apps’ records stay. An opened drive is readable in "
								   "PrivateDrive alone.")
					 : QObject::tr("Mounting shows this drive’s files to every program on this PC, which can keep their "
								   "own copies, thumbnails and recent-file lists. Opened, it’s readable in PrivateDrive "
								   "alone.");
#endif
}

void reveal(const QString &path) {
#if defined(Q_OS_MACOS)
	QProcess::startDetached("/usr/bin/open", {"-R", path});
#elif defined(Q_OS_WIN)
	QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(path)});
#else
	QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

// A note over the files: why a folder shows nothing (empty, still being
// read, waiting on permission, or failed).
class FolderNote : public QLabel {
public:
	explicit FolderNote(QWidget *over) : QLabel(over) {
		setObjectName("folderNote");
		setAlignment(Qt::AlignCenter);
		setWordWrap(true);
		setTextFormat(Qt::RichText);
		setAttribute(Qt::WA_TransparentForMouseEvents);
		over->installEventFilter(this);
		hide();
	}

protected:
	bool eventFilter(QObject *, QEvent *event) override {
		if (event->type() == QEvent::Resize || event->type() == QEvent::Show) place();
		return false;
	}

private:
	void place() {
		// Below the list's header, clear of the sides.
		const QRect area = parentWidget()->rect().adjusted(60, 40, -60, -20);
		setGeometry(area.left(), area.top(), area.width(), qMin(area.height(), 200));
		raise();
	}
};

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
	// Always this: a window's title is shown in the Dock and Window menus and
	// read by other apps, and a folder's name can be private.
	setWindowTitle("PrivateDrive");
	resize(1280, 800);
	setMinimumSize(900, 560);
	// The content runs under the title bar, as in the Tauri app: the window
	// buttons sit on the sidebar.
	setWindowFlag(Qt::ExpandedClientAreaHint, true);
	setWindowFlag(Qt::NoTitleBarBackgroundHint, true);

	auto *root = new QWidget;
	root->setAutoFillBackground(true);
	auto *rows = new QHBoxLayout(root);
	rows->setContentsMargins(0, 0, 0, 0);
	rows->setSpacing(0);

	m_sidebar = new Sidebar;
	connect(m_sidebar, &Sidebar::activated, this, &MainWindow::go);
	rows->addWidget(m_sidebar);

	auto *workspaceMargin = new QVBoxLayout;
	workspaceMargin->setContentsMargins(0, 10, 10, 10);
	auto *workspace = new Workspace;
	workspaceMargin->addWidget(workspace);
	rows->addLayout(workspaceMargin, 1);

	auto *inner = new QVBoxLayout(workspace);
	inner->setContentsMargins(1, 1, 1, 1);
	inner->setSpacing(0);
	m_top = new TopBar;
	inner->addWidget(m_top);
	// The tabs, under the top bar, when there are two or more.
	m_tabStrip = new TabStrip;
	m_tabStrip->hide();
	inner->addWidget(m_tabStrip);
	// The files and the inspector, or Quick Preview over both.
	m_body = new QStackedWidget;
	auto *browser = new QWidget;
	auto *body = new QHBoxLayout(browser);
	body->setContentsMargins(0, 0, 0, 0);
	body->setSpacing(0);
	m_body->addWidget(browser);
	m_preview = new Preview(&m_daemon, this);
	m_preview->setIsMessage([this](const Entry &entry) {
		return entry.name.endsWith(".eml", Qt::CaseInsensitive) && inMailbox(entry.sdPath);
	});
	connect(m_preview, &Preview::copyAsked, this, [this](const Entry &entry) {
		m_clipboard = {entry.sdPath};
		m_cut = false;
		m_copiedAt = Intake::clipboardChangeCount();
		notify(tr("“%1” copied: paste it in a folder").arg(entry.name));
	});
	m_archiveReading = new QTimer(this);
	m_archiveReading->setSingleShot(true);
	m_archiveReading->setInterval(1000);
	connect(m_archiveReading, &QTimer::timeout, this, &MainWindow::loadContainers);
	m_body->addWidget(m_preview);
	inner->addWidget(m_body, 1);

	auto *filesColumn = new QVBoxLayout;
	filesColumn->setSpacing(0);
	m_model = new FileModel(this);
	m_sorted = new FileSorter(this);
	m_sorted->setSourceModel(m_model);
	m_sorted->setSortRole(FileModel::SortRole);
	connect(m_model, &FileModel::dropRequested, this,
			[this](const QMimeData *data, const QJsonObject &destination) { drop(data, destination); });
	connect(m_model, &FileModel::renameRequested, this, [this](const Entry &entry, const QString &name) {
		if (name.contains('/') || name == "." || name == "..")
			return notify(tr("“%1” can't be a name: it can't contain “/”.").arg(name));
		// Renamed, it stays selected under its new name.
		runAction(inDrive(entry.sdPath) ? "files.vaultRename" : "files.rename", {{"target", entry.sdPath}, {"new_name", name}},
				  tr("Couldn’t rename"), [this, name, where = here(), entry](const QJsonValue &) {
					  if (here() != where || m_searchingDeep || !entry.where.isEmpty()) return;
					  m_showWhenListed = name;
					  m_editWhenListed = false;
					  m_showIn = where;
					  m_showUntil = QDateTime::currentMSecsSinceEpoch() + 10000;
				  });
	});
	m_list = new ListView;
	m_list->setModel(m_sorted);
	m_list->sortByColumn(FileModel::Name, Qt::AscendingOrder);
	m_list->header()->setSectionResizeMode(FileModel::Name, QHeaderView::Stretch);
	m_list->setColumnWidth(FileModel::Size, 90);
	m_list->setColumnWidth(FileModel::Modified, 120);
	m_list->setColumnWidth(FileModel::Type, 90);
	// Where a search result is: shown only while searching inside or everywhere.
	m_list->setColumnWidth(FileModel::Where, 220);
	m_list->setColumnHidden(FileModel::Where, true);
	m_list->setIconSize(QSize(20, 20));
	m_grid = new GridView;
	m_grid->setModel(m_sorted);
	m_grid->setSelectionModel(m_list->selectionModel()); // one selection for both
	// Columns: the open folder's is the list's own model and selection.
	m_columns = new ColumnView(m_sorted, m_list->selectionModel(),
							   [this](const QJsonObject &folder, std::function<void(const QList<Entry> &)> done) {
								   listFolder(folder, std::move(done));
							   });
	m_views = new QStackedWidget;
	m_views->addWidget(m_list);
	m_views->addWidget(m_grid);
	m_views->addWidget(m_columns);
	// The files, and under them the private terminal when it's open.
	auto *split = new QSplitter(Qt::Vertical);
	m_split = split;
	split->setChildrenCollapsible(false);
	split->setHandleWidth(1);
	split->addWidget(m_views);
	m_terminal = new TerminalPanel;
	m_terminal->hide();
	split->addWidget(m_terminal);
	split->setStretchFactor(0, 3);
	split->setStretchFactor(1, 2);
	connect(m_terminal, &TerminalPanel::closed, this, [this] { m_views->currentWidget()->setFocus(); });
	m_readingStrip = new QWidget;
	auto *strip = new QVBoxLayout(m_readingStrip);
	strip->setContentsMargins(24, 4, 24, 8);
	strip->setSpacing(6);
	m_readingText = new QLabel;
	m_readingText->setObjectName("rowDetail");
	m_readingBar = new QProgressBar;
	m_readingBar->setRange(0, 1000);
	m_readingBar->setTextVisible(false);
	m_readingBar->setFixedHeight(5);
	strip->addWidget(m_readingText);
	strip->addWidget(m_readingBar);
	m_readingStrip->hide();
	filesColumn->addWidget(m_readingStrip);
	filesColumn->addWidget(split, 1);
	m_note = new FolderNote(m_views);
	// Its one link: System Settings › Privacy & Security › Files and Folders.
	connect(m_note, &QLabel::linkActivated, this, [](const QString &link) {
		if (link == "privacy")
			QDesktopServices::openUrl(QUrl("x-apple.systempreferences:com.apple.preference.security?Privacy_FilesAndFolders"));
	});

	auto *statusRow = new QHBoxLayout;
	statusRow->setContentsMargins(24, 4, 16, 8);
	m_status = new QLabel(tr("Starting PrivateDrive…"));
	m_status->setObjectName("caption");
	m_memory = new QLabel;
	m_memory->setObjectName("caption");
	statusRow->addWidget(m_status, 1);
	statusRow->addWidget(m_memory);
	filesColumn->addLayout(statusRow);
	body->addLayout(filesColumn, 1);

	m_inspector = new Inspector;
	body->addWidget(m_inspector);
	setCentralWidget(root);

	connect(m_top, &TopBar::back, this, [this] { if (m_at > 0) navigate(m_history.at(--m_at), false); });
	connect(m_top, &TopBar::forward, this, [this] {
		if (m_at + 1 < m_history.size()) navigate(m_history.at(++m_at), false);
	});
	connect(m_top, &TopBar::ancestor, this, [this](int levelsUp) {
		if (m_at < 0) return;
		QJsonObject here = m_history.at(m_at);
		if (here.contains("Physical")) {
			QDir dir(here.value("Physical").toObject().value("path").toString());
			for (int i = 0; i < levelsUp; ++i) dir.cdUp();
			navigate(local(dir.absolutePath()));
		} else {
			QJsonObject cloud = here.value("Cloud").toObject();
			QString path = cloud.value("path").toString();
			for (int i = 0; i < levelsUp; ++i) path = path.section('/', 0, -2);
			cloud.insert("path", path.isEmpty() ? "/" : path);
			navigate(QJsonObject{{"Cloud", cloud}});
		}
	});
	// The views button goes list, icons, columns, list.
	connect(m_top, &TopBar::toggleGrid, this, [this] {
		setViewMode(m_viewMode == ViewMode::List ? ViewMode::Icons : m_viewMode == ViewMode::Icons ? ViewMode::Columns : ViewMode::List);
	});
	connect(m_tabStrip, &TabStrip::activated, this, &MainWindow::switchTab);
	connect(m_tabStrip, &TabStrip::closeRequested, this, &MainWindow::closeTab);
	connect(m_tabStrip, &TabStrip::newTab, this, [this] {
		if (m_at >= 0) newTab(here());
	});
	connect(m_columns, &ColumnView::openFolder, this, [this](const QJsonObject &folder) { navigate(folder); });
	connect(m_columns, &ColumnView::showFile, this, [this](const QJsonObject &folder, const QString &name) {
		navigate(folder);
		m_reveal = name;
	});
	connect(m_columns, &ColumnView::up, this, [this] {
		if (m_at >= 0 && keyOf(parentOf(here())) != keyOf(here())) navigate(parentOf(here()));
	});
	connect(m_top, &TopBar::toggleInspector, this, &MainWindow::toggleInspector);
	connect(m_top, &TopBar::folderMenu, this, &MainWindow::showFolderMenu);
	connect(m_top, &TopBar::viewMenu, this, &MainWindow::showViewMenu);
	connect(m_top, &TopBar::moreMenu, this, &MainWindow::showMoreMenu);
	connect(m_sidebar, &Sidebar::settingsClicked, this, &MainWindow::showSettings);
	// Whether a file is encrypted where it's kept, wherever it shows.
	m_inspector->setProtectionOf([this](const Entry &entry) { return Protection::of(entry.sdPath, m_drives, m_containers); });
	m_preview->setProtectionOf([this](const Entry &entry) { return Protection::of(entry.sdPath, m_drives, m_containers); });
	connect(m_sidebar, &Sidebar::libraryMenu, this, [this](const QPoint &at) {
		QMenu menu(this);
		QAction *current = menu.addAction(m_libraryName.isEmpty() ? tr("My Library") : m_libraryName);
		current->setCheckable(true);
		current->setChecked(true);
		menu.addSeparator();
		menu.addAction(tr("Refresh Drives"), this, &MainWindow::loadDrives);
		menu.exec(at);
	});
	connect(m_sidebar, &Sidebar::droppedOn, this, [this](const QString &target, const QMimeData *data) {
		if (!target.startsWith("drive:")) return drop(data, local(target));
		const QString id = target.mid(6);
		if (!m_driveOpen.value(id))
			return notify(tr("Open “%1” first, then drop the files on it.").arg(m_driveNames.value(id)));
		drop(data, QJsonObject{{"Cloud", QJsonObject{{"service", "vault"}, {"identifier", id}, {"path", "/"}}}});
	});
	connect(m_inspector, &Inspector::open, this, [this] {
		const QModelIndex current = m_list->selectionModel()->currentIndex();
		if (current.isValid()) openIndex(current);
	});
	connect(m_list, &QAbstractItemView::activated, this, &MainWindow::openIndex);
	connect(m_grid, &QAbstractItemView::activated, this, &MainWindow::openIndex);
	connect(m_columns->open(), &QAbstractItemView::activated, this, &MainWindow::openIndex);
	for (QAbstractItemView *view : {static_cast<QAbstractItemView *>(m_list), static_cast<QAbstractItemView *>(m_grid),
									static_cast<QAbstractItemView *>(m_columns->open())}) {
		view->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(view, &QWidget::customContextMenuRequested, this, [this, view](const QPoint &at) {
			contextMenu(view->viewport()->mapToGlobal(at));
		});
		// Return renames, in place, as in Finder (while a name is edited,
		// the field has the keys: these are the view's own).
		for (int key : {Qt::Key_Return, Qt::Key_Enter}) {
			auto *rename = new QShortcut(key, view, nullptr, nullptr, Qt::WidgetShortcut);
			connect(rename, &QShortcut::activated, this, &MainWindow::renameSelected);
		}
		// Space shows the selection in Quick Preview.
		auto *space = new QShortcut(Qt::Key_Space, view, nullptr, nullptr, Qt::WidgetShortcut);
		connect(space, &QShortcut::activated, this, [this] {
			const QModelIndex current = m_list->selectionModel()->currentIndex();
			if (current.isValid()) preview(current.row());
		});
	}
	connect(m_preview, &Preview::closed, this, [this] {
		m_preview->stop();
		m_body->setCurrentIndex(0);
		m_views->currentWidget()->setFocus();
	});
	connect(m_preview, &Preview::openOutside, this, &MainWindow::openOutside);
	connect(m_preview, &Preview::saved, this, [this] { reload(true); });
	Thumbnails::instance().setDaemon(&m_daemon);
	connect(m_preview, &Preview::step, this, [this](int delta) {
		const int row = m_list->selectionModel()->currentIndex().row() + delta;
		if (row < 0 || row >= m_sorted->rowCount()) return;
		const QModelIndex at = m_sorted->index(row, 0);
		m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
		preview(row);
	});
	connect(m_sidebar, &Sidebar::itemMenu, this, &MainWindow::showDriveMenu);
	connect(m_sidebar, &Sidebar::addDriveClicked, this, &MainWindow::addDrive);
	// Open containers and disks that may be encrypted come and go (plugged
	// in, opened from another window): looked at again every few seconds.
	auto *containerRefresh = new QTimer(this);
	connect(containerRefresh, &QTimer::timeout, this, &MainWindow::loadContainers);
	containerRefresh->start(5000);
	// Searching: this folder's files filtered at once; inside it or
	// everywhere, walked (once typing pauses, from two characters).
	m_deepSearch = new DeepSearch(this);
	m_searchDelay = new QTimer(this);
	m_searchDelay->setSingleShot(true);
	m_searchDelay->setInterval(300);
	connect(m_searchDelay, &QTimer::timeout, this, &MainWindow::searchDeep);
	const auto searchChanged = [this] {
		const QString text = m_top->searchText();
		if (m_top->searchScope() == 0) {
			if (m_searchingDeep) endDeepSearch();
			m_sorted->setFilterFixedString(text);
			updateStatus();
			refreshNote();
			return;
		}
		m_sorted->setFilterFixedString(QString());
		if (text.trimmed().size() < 2) {
			m_searchDelay->stop();
			if (m_searchingDeep) endDeepSearch();
			return;
		}
		m_searchDelay->start();
	};
	connect(m_top, &TopBar::search, this, searchChanged);
	connect(m_top, &TopBar::searchScopeChanged, this, searchChanged);
	connect(m_deepSearch, &DeepSearch::found, this, [this](const QList<Entry> &entries) {
		m_deepFound += int(entries.size());
		m_model->appendEntries(entries);
		m_status->setText(tr("Searching… %1 found").arg(m_deepFound));
		refreshNote();
	});
	connect(m_deepSearch, &DeepSearch::finished, this, [this](int count, bool capped) {
		m_state = FolderState::Ready;
		m_status->setText(capped ? tr("The first %1 found (narrow the search for the rest)").arg(count) : tr("%1 found").arg(count));
		refreshNote();
	});

	m_jobs = new JobsPanel(this);
	m_jobs->hide();
	connect(m_sidebar->jobsButton(), &QAbstractButton::clicked, this, [this] {
		QWidget *button = m_sidebar->jobsButton();
		m_jobs->adjustSize();
		m_jobs->move(button->mapToGlobal(QPoint(0, -m_jobs->height() - 8)));
		m_jobs->show();
	});
	connect(m_jobs, &JobsPanel::changed, this, [this] {
		qobject_cast<RaisedButton *>(m_sidebar->jobsButton())->setBadge(m_jobs->running());
	});
	connect(m_jobs, &JobsPanel::cancel, this, [this](const QString &jobId) {
		Rpc::action(&m_daemon, "jobs.cancel", m_library, QJsonObject{{"job_id", jobId}}, [](const QJsonValue &, const QString &) {});
	});
	// A copy, a move or a delete finished: the folder shows what it did.
	m_afterJob = new QTimer(this);
	m_afterJob->setSingleShot(true);
	m_afterJob->setInterval(300);
	connect(m_afterJob, &QTimer::timeout, this, [this] { reload(true); });
	connect(m_jobs, &JobsPanel::finished, m_afterJob, qOverload<>(&QTimer::start));
	m_events = new Events(&m_daemon, this);
	// Files changed in the open folder (on this Mac, its watcher says so):
	// it's asked again, once the changes settle.
	m_live = new QTimer(this);
	m_live->setSingleShot(true);
	m_live->setInterval(400);
	connect(m_live, &QTimer::timeout, this, [this] {
		if (!m_searchingDeep) reload(true);
	});
	connect(m_events, &Events::event, this, [this](const QString &type, const QJsonObject &payload) {
		if (type.startsWith("Job")) return m_jobs->handle(type, payload);
		if (payload.value("resource_type").toString() != "file" || m_at < 0 || inDrive(here())) return;
		m_live->start();
	});
	// Nothing watches a drive's folders, so an open one is asked again
	// every few seconds, as the Tauri app does.
	auto *driveRefresh = new QTimer(this);
	connect(driveRefresh, &QTimer::timeout, this, [this] {
		if (m_at >= 0 && inDrive(here()) && m_body->currentIndex() == 0 && isVisible() && !isMinimized() && !m_searchingDeep)
			reload(true);
	});
	driveRefresh->start(3000);

	connect(m_list->selectionModel(), &QItemSelectionModel::selectionChanged, this, &MainWindow::selectionChanged);
	// The location's glyph is drawn in the scheme's ink.
	connect(&notifier(), &Notifier::changed, this, [this] {
		if (m_at >= 0) showLocation(here());
	});
	buildMenus();

	auto *memoryTimer = new QTimer(this);
	connect(memoryTimer, &QTimer::timeout, this, &MainWindow::showMemory);
	memoryTimer->start(2000);
	showMemory();
	m_top->setNavigation(false, false);
	m_inspector->show(nullptr, 0);

	connect(&m_daemon, &Daemon::ready, this, &MainWindow::connected);
	// Without the daemon there's nothing to show: said over the files, not
	// only in the status line.
	connect(&m_daemon, &Daemon::failed, this, [this](const QString &why) {
		m_status->setText(why);
		m_state = FolderState::Failed;
		m_failure = why;
		m_note->setAttribute(Qt::WA_TransparentForMouseEvents, true);
		m_note->setTextInteractionFlags(Qt::NoTextInteraction);
		m_note->setText(QStringLiteral("<p style='font-weight:600'>%1</p><p style='font-size:12px'>%2</p>")
							.arg(tr("PrivateDrive couldn’t start").toHtmlEscaped(), why.toHtmlEscaped()));
		m_note->show();
		m_note->raise();
	});
	QTimer::singleShot(0, &m_daemon, &Daemon::start);
}

void MainWindow::connected() {
	m_status->setText(tr("Connected"));
	m_events->start();
	// The library folders are browsed in; a new instance has none yet.
	Rpc::query(&m_daemon, "libraries.list", {}, QJsonObject{{"include_stats", false}},
			   [this](const QJsonValue &result, const QString &error) {
				   if (!error.isEmpty()) return notify(error);
				   const QJsonArray libraries = result.toArray();
				   auto withLibrary = [this](const QString &id, const QString &name) {
					   m_library = id;
					   m_libraryName = name;
					   m_preview->setLibrary(id);
					   m_sidebar->setLibrary(name);
					   Rpc::query(&m_daemon, "core.status", {}, QJsonValue::Null,
								  [this](const QJsonValue &status, const QString &error) {
									  if (!error.isEmpty()) return notify(error);
									  m_deviceSlug = status.toObject().value("device_info").toObject().value("slug").toString();
									  loadDrives();
#ifdef PD_DEV_HOOKS
									  // Development: start somewhere other than home.
									  const QString start = qEnvironmentVariable("PRIVATEDRIVE_QT_START");
									  go(start.isEmpty() ? QDir::homePath() : start);
									  startScript();
#else
									  go(QDir::homePath());
#endif
								  });
				   };
				   if (!libraries.isEmpty()) {
					   const QJsonObject first = libraries.first().toObject();
					   return withLibrary(first.value("id").toString(), first.value("name").toString());
				   }
				   Rpc::action(&m_daemon, "libraries.create", {}, QJsonObject{{"name", "My Library"}},
							   [this, withLibrary](const QJsonValue &created, const QString &error) {
								   if (!error.isEmpty()) return notify(error);
								   withLibrary(created.toObject().value("library_id").toString(), "My Library");
							   });
			   });
}

void MainWindow::loadDrives() {
	Rpc::query(&m_daemon, "drives.list", {}, QJsonObject{}, [this](const QJsonValue &result, const QString &error) {
		m_sidebar->setDrivesError(error);
		if (!error.isEmpty()) return;
		m_drives = result.toObject().value("drives").toArray();
		const QHash<QString, bool> wasOpen = m_driveOpen;
		m_driveNames.clear();
		m_driveOpen.clear();
		for (const QJsonValue &value : std::as_const(m_drives)) {
			const QJsonObject drive = value.toObject();
			m_driveNames.insert(drive.value("id").toString(), drive.value("name").toString());
			m_driveOpen.insert(drive.value("id").toString(), drive.value("open").toBool());
			m_driveBackends.insert(drive.value("id").toString(), drive.value("backend").toString());
		}
		// Closed by the daemon rather than from here (it stopped serving):
		// what this app holds of that opening goes too.
		for (auto it = wasOpen.cbegin(); it != wasOpen.cend(); ++it)
			if (it.value() && !m_driveOpen.value(it.key())) driveGone(it.key());
		showDrives();
	});
	loadContainers();
}

void MainWindow::unmountToQuit(const QStringList &ids) {
	if (m_unmountingToQuit) return;
	m_unmountingToQuit = true;
	notify(tr("Unmounting before quitting: finishing uploads first…"));
	auto next = std::make_shared<std::function<void(int)>>();
	*next = [this, ids, next](int at) {
		if (at == ids.size()) {
			m_unmountingToQuit = false;
			m_readyToQuit = true;
			QTimer::singleShot(0, qApp, [next] {
				*next = nullptr;
				QApplication::quit();
			});
			return;
		}
		Rpc::action(&m_daemon, "drives.unmount", {}, QJsonObject{{"id", ids.at(at)}}, [this, ids, next, at](const QJsonValue &, const QString &error) {
			if (error.isEmpty()) return (*next)(at + 1);
			m_unmountingToQuit = false;
			const QString name = m_driveNames.value(ids.at(at), tr("A drive"));
			loadDrives();
			if (Sheet::confirm(this, tr("“%1” is still uploading").arg(name),
							   tr("%1\n\nQuit anyway? What hasn't uploaded is lost.").arg(Rpc::readable(error)),
							   tr("Quit Anyway"), true)) {
				m_readyToQuit = true;
				QTimer::singleShot(0, qApp, [] { QApplication::quit(); });
			}
			QTimer::singleShot(0, qApp, [next] { *next = nullptr; });
		}, UnmountTimeoutMs);
	};
	(*next)(0);
}

void MainWindow::driveGone(const QString &id) {
	const auto inThisDrive = [&id](const QJsonObject &sdPath) {
		return sdPath.contains("Cloud") && sdPath.value("Cloud").toObject().value("identifier").toString() == id;
	};
	// A film or picture of it stops; edited text stays shown (to be copied:
	// it can't be saved to a closed drive), never discarded unasked.
	if (m_body->currentWidget() == m_preview && inThisDrive(m_preview->entry().sdPath) && m_preview->mayLeaveQuietly()) {
		m_preview->stop();
		m_body->setCurrentIndex(0);
	}
	if (!m_terminalDrive.isEmpty() && m_terminalDrive == id) {
		m_terminal->close();
		m_terminalDrive.clear();
	}
	m_clipboard.removeIf([&](const QJsonObject &sdPath) { return inThisDrive(sdPath); });
	if (m_clipboard.isEmpty()) m_cut = false;
	Vault::forget(id);
	Thumbnails::instance().forgetDrive(id);
	tabsLeaveDrive(id);
}

void MainWindow::loadContainers() {
	Rpc::query(&m_daemon, "containers.list", {}, QJsonObject{}, [this](const QJsonValue &result, const QString &error) {
		if (!error.isEmpty()) return;
		const QJsonArray containers = result.toObject().value("containers").toArray();
		if (containers == m_containers) return;
		QSet<QString> still;
		for (const QJsonValue &value : containers) still.insert(value.toObject().value("id").toString());
		// Closed other than from its menu (its drive closed, its disk was
		// unplugged): what's shown of it goes.
		const QString shown = inDrive(here()) ? here().value("Cloud").toObject().value("identifier").toString() : QString();
		bool leave = false;
		for (const QJsonValue &value : std::as_const(m_containers)) {
			const QString id = value.toObject().value("id").toString();
			if (still.contains(id)) continue;
			driveGone(id);
			leave = leave || id == shown;
		}
		m_containers = containers;
		// A large mailbox being read: asked about now and then, and the
		// folder shown of it filled in.
		bool reading = false;
		for (const QJsonValue &value : containers) reading = reading || value.toObject().value("reading").isDouble();
		if (reading) m_archiveReading->start();
		// (Not each time it's asked about: a long folder takes a while.)
		if (!shown.isEmpty() && still.contains(shown) && inMailbox(here()) && (reading || m_archiveFilling) &&
			(!reading || !m_filledAt.isValid() || m_filledAt.elapsed() > 3000)) {
			m_filledAt.start();
			reload(true);
		}
		showReading();
		m_archiveFilling = reading;
		if (leave) go(fallbackPlace());
		for (const QJsonValue &value : std::as_const(m_containers))
			m_driveNames.insert(value.toObject().value("id").toString(), value.toObject().value("name").toString());
		showDrives();
	});
	Rpc::query(&m_daemon, "containers.disks", {}, QJsonObject{}, [this](const QJsonValue &result, const QString &error) {
		if (!error.isEmpty()) return;
		const QJsonArray disks = result.toObject().value("disks").toArray();
		if (disks == m_disks) return;
		m_disks = disks;
		showDrives();
	});
}

void MainWindow::showDrives() {
	m_sidebar->setDrives(m_drives, m_containers, m_disks);
	if (m_at >= 0) showLocation(m_history.at(m_at));
}

QJsonObject MainWindow::driveNamed(const QString &id) const {
	for (const QJsonValue &value : m_drives)
		if (value.toObject().value("id").toString() == id) return value.toObject();
	return {};
}

QJsonObject MainWindow::containerNamed(const QString &id) const {
	for (const QJsonValue &value : m_containers)
		if (value.toObject().value("id").toString() == id) return value.toObject();
	return {};
}

// Where the window goes when the place it shows goes away (a drive
// closed): home, or in a test copy the folder it started in, never the
// person's own.
QString MainWindow::fallbackPlace() const {
#ifdef PD_DEV_HOOKS
	const QString start = qEnvironmentVariable("PRIVATEDRIVE_QT_START");
	if (!start.isEmpty() && qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_SCRIPT")) return start;
#endif
	return QDir::homePath();
}

QJsonObject MainWindow::local(const QString &path) const {
	return {{"Physical", QJsonObject{{"device_slug", m_deviceSlug}, {"path", path}}}};
}

QJsonObject MainWindow::vaultPath(const QString &id, const QString &path) {
	return {{"Cloud", QJsonObject{{"service", "vault"}, {"identifier", id}, {"path", path.isEmpty() ? QStringLiteral("/") : path}}}};
}

void MainWindow::go(const QString &target) {
	if (target == "refresh-drives") return loadDrives();
	if (target.startsWith("container:")) return navigate(vaultPath(target.mid(10)));
	if (target.startsWith("disk:")) {
		const QString device = target.mid(5);
		QString name = device;
		for (const QJsonValue &value : std::as_const(m_disks))
			if (value.toObject().value("device").toString() == device)
				name = tr("%1, %2").arg(value.toObject().value("name").toString(),
									   QLocale().formattedDataSize(qint64(value.toObject().value("size").toDouble()), 1,
																   QLocale::DataSizeSIFormat));
		return openContainer(QJsonObject{{"device", device}}, name);
	}
	if (!target.startsWith("drive:")) return navigate(local(target));
	const QString id = target.mid(6).section('/', 0, 0);
	const QString path = "/" + target.mid(6).section('/', 1);
	Rpc::query(&m_daemon, "drives.list", {}, QJsonObject{}, [this, id, path](const QJsonValue &result, const QString &) {
		for (const QJsonValue &value : result.toObject().value("drives").toArray()) {
			const QJsonObject drive = value.toObject();
			if (drive.value("id").toString() != id) continue;
			if (!drive.value("open").toBool()) return unlock(id, drive.value("name").toString());
			navigate(QJsonObject{{"Cloud", QJsonObject{{"service", "vault"}, {"identifier", id}, {"path", path}}}});
		}
	});
}

void MainWindow::unlock(const QString &driveId, const QString &name, bool mount) {
	// One sheet per drive: a second click finds the first.
	for (Sheet *open : findChildren<Sheet *>())
		if (open->isVisible() && open->property("unlocking").toString() == driveId) return open->raise();
	// A drive that isn't encrypted has no key: it's opened (or mounted,
	// after the warning) straight away.
	if (!driveNamed(driveId).value("encrypted").toBool(true)) {
		if (mount && !Sheet::confirm(this, tr("Mount “%1” for other apps").arg(name),
									 mountWarning(false),
									 tr("Mount"), false, glyph("warning", Color::warning, "fill")))
			return;
		notify(mount ? tr("Mounting “%1”…").arg(name) : tr("Connecting to “%1”…").arg(name));
		++m_pending;
		Rpc::action(&m_daemon, mount ? "drives.mount" : "drives.open", {},
					QJsonObject{{"id", driveId}, {"keys", QJsonObject{{"password", ""}, {"salt", ""}}}},
					[this, driveId, mount](const QJsonValue &result, const QString &error) {
						--m_pending;
						if (!error.isEmpty()) return notify(Rpc::readable(error));
						loadDrives();
						const QString mountedAt = result.toObject().value("mounted_at").toString();
						if (mount && !mountedAt.isEmpty()) return navigate(local(mountedAt));
						m_driveOpen.insert(driveId, true);
						navigate(vaultPath(driveId));
					});
		return;
	}
	auto *sheet = new Sheet(this, mount ? tr("Mount “%1” for other apps").arg(name) : tr("Open “%1”").arg(name),
							mount ? mountWarning(true)
								  : tr("Enter the drive’s key or its passphrase. PrivateDrive keeps it in memory only, "
									   "while the drive is open."),
							mount ? tr("Mount") : tr("Open"), true, true);
	sheet->setAttribute(Qt::WA_DeleteOnClose);
	sheet->setProperty("unlocking", driveId);
	sheet->setIcon(mount ? glyph("warning", Color::warning, "fill") : glyph("lock-key", Color::accent, "fill"));
	if (mount) sheet->setMinimumWidth(520);
	sheet->field()->setPlaceholderText(tr("Vault key or passphrase"));
	connect(sheet, &Sheet::submitted, this, [this, sheet, driveId, mount](const QString &text) {
		if (text.trimmed().isEmpty()) return;
		sheet->setBusy(true);
		sheet->setError({});
		++m_pending;
		QPointer<Sheet> asking(sheet);
		Rpc::action(&m_daemon, mount ? "drives.mount" : "drives.open", {},
					QJsonObject{{"id", driveId}, {"keys", Drives::parseKey(text)}},
					[this, asking, driveId, mount](const QJsonValue &result, const QString &error) {
						--m_pending;
						if (!error.isEmpty()) {
							if (!asking) return notify(Rpc::readable(error));
							asking->setBusy(false);
							const QString why = Rpc::readable(error);
							asking->setError(why.contains("do not open") ? tr("That key or passphrase doesn’t open this drive.") : why);
							return;
						}
						if (asking) {
							asking->field()->clear();
							asking->accept();
						}
						loadDrives();
						const QString mountedAt = result.toObject().value("mounted_at").toString();
						if (mount && !mountedAt.isEmpty()) return navigate(local(mountedAt));
						go("drive:" + driveId);
					});
	});
	sheet->open();
}

void MainWindow::addDrive() {
	auto *sheet = new AddDriveSheet(&m_daemon, m_drives, this);
	sheet->setAttribute(Qt::WA_DeleteOnClose);
	connect(sheet, &AddDriveSheet::added, this, [this](const QJsonObject &drive, const QJsonObject &keys, bool passphrase) {
		loadDrives();
		const QString name = drive.value("name").toString();
		if (!keys.isEmpty() && !keys.value("password").toString().isEmpty()) Drives::showNewKey(this, drive, keys);
		else notify(passphrase ? tr("%1 is ready. Your passphrase opens it.").arg(name) : tr("%1 added").arg(name));
	});
	sheet->open();
}

void MainWindow::openContainer(const QJsonObject &target, const QString &name) {
	auto *sheet = new ContainerSheet(&m_daemon, target, name, this);
	sheet->setAttribute(Qt::WA_DeleteOnClose);
	connect(sheet, &ContainerSheet::opened, this, [this](const QJsonObject &container) {
		loadContainers();
		m_driveNames.insert(container.value("id").toString(), container.value("name").toString());
		navigate(vaultPath(container.value("id").toString()));
		if (!container.value("writable").toBool())
			notify(tr("%1 is open read only (%2).")
								  .arg(container.value("name").toString(), container.value("filesystem").toString()));
	});
	sheet->open();
}

void MainWindow::closeContainer(const QString &id) {
	const QJsonObject container = containerNamed(id);
	if (!leaveDrive(id)) return;
	Rpc::action(&m_daemon, "containers.close", {}, QJsonObject{{"id", id}}, [this, id, container](const QJsonValue &, const QString &error) {
		if (!error.isEmpty()) return notify(tr("Close failed: %1").arg(Rpc::readable(error)));
		loadContainers();
		// Leaving the container shown here: back to the folder holding it, or
		// for a disk, home.
		if (inDrive(here()) && here().value("Cloud").toObject().value("identifier").toString() == id) {
			const QString path = container.value("path").toString();
			// In a drive: the folder there.
			if (const QString drive = container.value("drive").toString(); !drive.isEmpty())
				return navigate(vaultPath(drive, path.lastIndexOf('/') > 0 ? path.left(path.lastIndexOf('/')) : QStringLiteral("/")));
			go(container.value("disk").toBool() || path.isEmpty() ? fallbackPlace() : QFileInfo(path).absolutePath());
		}
	});
}

void MainWindow::showDriveMenu(const QString &target, const QPoint &at) {
	QMenu menu(this);
	if (target.startsWith("container:")) {
		const QString id = target.mid(10);
		menu.addAction(glyph("folder-open", Color::ink, "bold"), tr("Show"), this, [this, id] { go("container:" + id); });
		menu.addSeparator();
		menu.addAction(glyph("lock", Color::ink, "bold"), containerNamed(id).value("archive").toBool() ? tr("Close") : tr("Close Container"), this, [this, id] { closeContainer(id); });
		menu.exec(at);
		return;
	}
	const QString id = target.mid(6);
	const QJsonObject drive = driveNamed(id);
	if (drive.isEmpty()) return;
	const QString name = drive.value("name").toString();
	const bool open = drive.value("open").toBool();
	const QString mountedAt = drive.value("mounted_at").toString();
	const QString backend = drive.value("backend").toString();
	const bool plain = !drive.value("encrypted").toBool(true);
	menu.addAction(glyph("folder-open", Color::ink, "bold"), open ? tr("Show") : plain ? tr("Connect") : tr("Open…"), this,
				   [this, id] { go("drive:" + id); });
	if (open)
		menu.addAction(glyph(plain ? "eject" : "lock", Color::ink, "bold"), plain ? tr("Disconnect") : tr("Close"), this,
					   [this, id] { closeDrive(id); });
	if (backend == "drive" || backend == "dropbox")
		menu.addAction(glyph("arrow-clockwise", Color::ink, "bold"), tr("Sign In Again…"), this, [this, drive] {
			auto *sheet = new SignInAgainSheet(&m_daemon, drive, this);
			sheet->setAttribute(Qt::WA_DeleteOnClose);
			connect(sheet, &SignInAgainSheet::signedIn, this, [this, drive] {
				loadDrives();
				notify(tr("Signed in to %1 again. Open it with its key or passphrase.").arg(drive.value("name").toString()));
			});
			sheet->open();
		});
	menu.addSeparator();
	if (mountedAt.isEmpty()) {
		menu.addAction(glyph("hard-drives", Color::ink, "bold"), tr("Mount for Other Apps…"), this,
					   [this, id, name] { unlock(id, name, true); });
	} else {
		menu.addAction(glyph("folder-open", Color::ink, "bold"), tr("Show Mounted Folder"), this,
					   [this, mountedAt] { navigate(local(mountedAt)); });
		menu.addAction(glyph("eject", Color::ink, "bold"), tr("Unmount"), this, [this, id, name, mountedAt] {
			// What was written to it is uploaded first, which can take a while.
			notify(tr("Unmounting “%1”: finishing its uploads first…").arg(name));
			Rpc::action(&m_daemon, "drives.unmount", {}, QJsonObject{{"id", id}}, [this, mountedAt](const QJsonValue &, const QString &error) {
				if (!error.isEmpty()) return notify(tr("Unmount failed: %1").arg(Rpc::readable(error)));
				loadDrives();
				// Off the mount point, which no longer holds anything.
				if (here().contains("Physical") &&
					within(here(), local(mountedAt)))
					go(fallbackPlace());
			}, UnmountTimeoutMs);
		});
	}
	menu.addSeparator();
	menu.addAction(glyph("trash", Color::ink, "bold"), tr("Remove…"), this, [this, id, name] {
		if (!Sheet::confirm(this, tr("Remove “%1” from PrivateDrive?").arg(name),
							tr("The vault and its files stay where they are; add it again with its vault key."),
							tr("Remove"), true, glyph("trash", Color::danger, "bold")))
			return;
		if (!leaveDrive(id)) return;
		Rpc::action(&m_daemon, "drives.remove", {}, QJsonObject{{"id", id}}, [this, id](const QJsonValue &, const QString &error) {
			if (!error.isEmpty()) return notify(tr("Remove failed: %1").arg(Rpc::readable(error)));
			loadDrives();
			if (inDrive(here()) && here().value("Cloud").toObject().value("identifier").toString() == id) go(fallbackPlace());
		});
	});
	menu.exec(at);
}

// The private terminal in a folder: on this Mac, sandboxed with
// PrivateDrive's toolbox; in an opened drive (or container), its own shell
// reading the drive through its socket.
void MainWindow::showTerminal() {
	if (m_terminal->isVisible()) return;
	m_terminal->show();
	// Two fifths of the height, the files above.
	const int height = m_split->height();
	m_split->setSizes({height * 3 / 5, height * 2 / 5});
}

void MainWindow::openTerminal(const QJsonObject &folder) {
	if (tracing()) fprintf(stderr, "[trace] terminal in %s\n", QJsonDocument(folder).toJson(QJsonDocument::Compact).constData());
	if (folder.contains("Physical")) {
		showTerminal();
		m_terminalDrive.clear();
		m_terminal->openFolder(folder.value("Physical").toObject().value("path").toString(), Daemon::dataPath());
		return;
	}
	const QJsonObject cloud = folder.value("Cloud").toObject();
	const QString id = cloud.value("identifier").toString();
	const QString path = cloud.value("path").toString();
	Vault::access(&m_daemon, id, [this, id, path](std::optional<Vault::Access> access, const QString &error) {
		if (tracing()) fprintf(stderr, "[trace] terminal access: %s %s\n", access ? "yes" : "no", qPrintable(error));
		if (!access) return notify(tr("The terminal couldn’t open: %1").arg(error));
		showTerminal();
		m_terminalDrive = id;
		const QString inside = path == "/" ? QString() : path;
		m_terminal->openDrive(m_driveNames.value(id, tr("Drive")) + inside, access->socket, access->authorization, path);
	});
}

bool MainWindow::isContainerFile(const Entry &entry) {
	static const QStringList extensions{"hc", "tc", "vc", "luks"};
	return !entry.directory && extensions.contains(QFileInfo(entry.name).suffix().toLower());
}

bool MainWindow::isMailFile(const Entry &entry) {
	static const QStringList extensions{"mbox", "mbx", "eml"};
	return !entry.directory && (extensions.contains(QFileInfo(entry.name).suffix().toLower()) || entry.name == "mbox");
}

bool MainWindow::inMailbox(const QJsonObject &sdPath) const {
	return containerNamed(sdPath.value("Cloud").toObject().value("identifier").toString()).value("filesystem") == "mail";
}

// A zip archive or a mailbox opened as a place, read only: what's looked at
// is unpacked in memory, wherever the file is.
void MainWindow::browseArchive(const Entry &entry) {
	if (m_opening) return notify(tr("Something else is opening: cancel that first, or wait for it"));
	m_opening = true;
	notify(tr("Opening “%1”…").arg(entry.name));
	// How it's going, once it's taken a moment.
	auto sheet = std::make_shared<QPointer<OpeningSheet>>();
	QTimer::singleShot(500, this, [this, sheet, name = entry.name, opening = ++m_openings] {
		if (!m_opening || opening != m_openings) return;
		*sheet = new OpeningSheet(&m_daemon, name, this);
		(*sheet)->open();
	});
	Rpc::action(
		&m_daemon, "containers.browse", {}, QJsonObject{{"path", entry.sdPath}},
		[this, name = entry.name, sheet](const QJsonValue &result, const QString &error) {
			m_opening = false;
			if (*sheet) (*sheet)->finish();
			if (error.contains("cancelled")) return notify(tr("“%1” wasn’t opened").arg(name));
			if (!error.isEmpty()) {
				// Said where it's seen: nothing else shows it didn't open.
				notify(tr("Couldn’t open “%1”").arg(name));
				auto *problem = new Sheet(this, tr("Couldn’t open “%1”").arg(name), {}, tr("OK"));
				problem->setAttribute(Qt::WA_DeleteOnClose);
				QString why = Rpc::readable(error);
				if (!why.isEmpty()) why[0] = why[0].toUpper();
				problem->setMessage(why);
				connect(problem, &Sheet::submitted, problem, &QDialog::accept);
				return problem->open();
			}
			const QJsonObject archive = result.toObject();
			loadContainers();
			m_driveNames.insert(archive.value("id").toString(), archive.value("name").toString());
			navigate(vaultPath(archive.value("id").toString()));
			notify(archive.value("reading").isDouble() ? tr("Reading “%1”: its messages appear as they’re found").arg(name)
													   : tr("“%1”: files can be copied out of it, not changed in it").arg(name));
		},
		20 * 60 * 1000);
}

void MainWindow::showReading() {
	const QString id = inDrive(here()) ? here().value("Cloud").toObject().value("identifier").toString() : QString();
	const QJsonObject mailbox = containerNamed(id);
	const bool reading = !id.isEmpty() && mailbox.value("reading").isDouble();
	if (m_readingStrip->isVisibleTo(this) != reading) {
		m_readingStrip->setVisible(reading);
		refreshNote();
	}
	if (!reading) return;
	if (std::exchange(m_readingOf, id) != id) m_readingRate.reset();
	const double part = mailbox.value("reading").toDouble();
	const qint64 total = mailbox.value("size").toInteger();
	m_readingRate.add(qint64(part * double(total)));
	m_readingText->setText(tr("Reading the mailbox: %1%  ·  %2").arg(int(part * 100)).arg(m_readingRate.words(qint64(part * double(total)), total)));
	m_readingText->setToolTip(tr("A mailbox has no list of its messages: it’s read through once, and they appear as they’re found."));
	m_readingBar->setValue(int(part * 1000));
}

void MainWindow::openOutside(const Entry &entry) {
	if (entry.localPath.isEmpty()) return;
	QDesktopServices::openUrl(QUrl::fromLocalFile(entry.localPath));
}

bool MainWindow::leaveDrive(const QString &id) {
	const auto inThisDrive = [&id](const QJsonObject &sdPath) {
		return sdPath.contains("Cloud") && sdPath.value("Cloud").toObject().value("identifier").toString() == id;
	};
	// A file of it in Quick Preview: unsaved text is saved, discarded or
	// kept (and then the drive stays open); a film stops reading.
	if (m_body->currentWidget() == m_preview && inThisDrive(m_preview->entry().sdPath)) {
		if (!m_preview->mayLeave()) return false;
		m_preview->stop();
		m_body->setCurrentIndex(0);
	}
	// Its terminal ends: it reads the drive through the socket that's going.
	if (!m_terminalDrive.isEmpty() && m_terminalDrive == id) {
		m_terminal->close();
		m_terminalDrive.clear();
	}
	// Files of it copied or cut here can't be pasted once it's closed.
	m_clipboard.removeIf([&](const QJsonObject &sdPath) { return inThisDrive(sdPath); });
	if (m_clipboard.isEmpty()) m_cut = false;
	// Its access, and its pictures, go; what's still on its way for this
	// opening is dropped when it arrives. Other tabs in it go home.
	Vault::forget(id);
	Thumbnails::instance().forgetDrive(id);
	tabsLeaveDrive(id);
	return true;
}

void MainWindow::closeDrive(const QString &driveId) {
	if (!leaveDrive(driveId)) return;
	Rpc::action(&m_daemon, "drives.close", {}, QJsonObject{{"id", driveId}}, [this, driveId](const QJsonValue &, const QString &error) {
		if (!error.isEmpty()) return notify(Rpc::readable(error));
		loadDrives();
		if (inDrive(here()) && here().value("Cloud").toObject().value("identifier").toString() == driveId) go(fallbackPlace());
	});
}

QJsonObject MainWindow::here() const { return m_at >= 0 ? m_history.at(m_at) : QJsonObject(); }

void MainWindow::reload(bool quiet) {
	if (m_at < 0) return;
	// Searching: what changed (a rename, a delete) shows in the results anew.
	if (m_searchingDeep) return searchDeep();
	load(here(), quiet);
}

void MainWindow::navigate(QJsonObject sdPath, bool remember) {
	// Going elsewhere leaves Quick Preview (asking first about unsaved text).
	if (m_body->currentWidget() == m_preview) {
		if (!m_preview->mayLeave()) return;
		m_preview->stop();
		m_body->setCurrentIndex(0);
	}
	// Leaving ends a search below the folder (its results are no folder's).
	m_searchDelay->stop();
	if (m_searchingDeep) {
		m_deepSearch->cancel();
		m_searchingDeep = false;
		m_list->setColumnHidden(FileModel::Where, true);
	}
	if (remember) {
		m_history = m_history.mid(0, m_at + 1);
		m_history.append(sdPath);
		m_at = m_history.size() - 1;
	}
	m_top->setNavigation(m_at > 0, m_at + 1 < m_history.size());
	// Going up (or back up) marks the folder left behind, as Finder does.
	m_reveal.clear();
	if (!m_shown.isEmpty() && keyOf(m_shown) != keyOf(sdPath) && within(m_shown, sdPath)) {
		// The first folder below the new location on the way to the old one.
		const QString below = keyOf(m_shown).mid(keyOf(sdPath).size());
		m_reveal = below.section('/', below.startsWith('/') ? 1 : 0, below.startsWith('/') ? 1 : 0);
	}
	m_shown = sdPath;
	// A search is of one folder: it ends on leaving it.
	m_top->endSearch();
	showLocation(sdPath);
	showColumns();
	showTabs();
	m_inspector->show(nullptr, 0);
	m_model->setEntries({});
	m_fresh = true;
	m_state = FolderState::Reading;
	refreshNote();
	load(sdPath);
}

void MainWindow::showLocation(const QJsonObject &sdPath) {
	showReading();
	m_top->setProtection(Protection::of(sdPath, m_drives, m_containers));
	QStringList ancestors;
	if (sdPath.contains("Physical")) {
		const QString path = sdPath.value("Physical").toObject().value("path").toString();
		QDir dir(path);
		const QString name = path == QDir::homePath() ? tr("Home") : dir.dirName();
		while (dir.cdUp()) ancestors.append(dir.isRoot() ? tr("Macintosh HD") : dir.dirName());
		m_top->setLocation(kind(path == QDir::homePath() ? "Home" : "Folder"), name, ancestors);
		m_sidebar->select(path);
	} else {
		const QJsonObject cloud = sdPath.value("Cloud").toObject();
		const QString id = cloud.value("identifier").toString();
		const QString path = cloud.value("path").toString();
		const QString drive = m_driveNames.value(id, tr("Drive"));
		QStringList parts = path.split('/', Qt::SkipEmptyParts);
		const QString name = parts.isEmpty() ? drive : parts.takeLast();
		while (!parts.isEmpty()) ancestors.append(parts.takeLast());
		if (path != "/" && !path.isEmpty()) ancestors.append(drive);
		// A drive's own mark where it has one (Google Drive, Dropbox…); the
		// plain drive picture is dark on dark at this size, so a glyph.
		const QString backend = m_driveBackends.value(id);
		const QIcon mark = backend == "drive"	  ? kind("Drive-GoogleDrive")
						 : backend == "dropbox"  ? kind("Drive-Dropbox")
						 : backend == "onedrive" ? kind("Drive-OneDrive")
						 : glyph(backend == "sftp" || backend == "ssh" ? "hard-drives" : "hard-drive", Color::ink, "fill");
		m_top->setLocation(path == "/" || path.isEmpty() ? mark : kind("Folder"), name, ancestors);
		m_sidebar->select("drive:" + id);
	}
}

void MainWindow::load(QJsonObject sdPath, bool quiet) {
	const int request = ++m_loading;
	++m_pending;
	if (!quiet && QDateTime::currentMSecsSinceEpoch() >= m_noticeUntil) m_status->setText(tr("Loading…"));
	const QJsonObject input{
		{"path", sdPath},
		{"limit", QJsonValue::Null},
		{"include_hidden", m_showHidden},
		{"sort_by", "name"},
		{"folders_first", true},
		{"overlay", QJsonValue::Null},
	};
	Rpc::query(&m_daemon, "files.directory_listing", m_library, input,
			   [this, request, sdPath, quiet](const QJsonValue &result, const QString &error) {
				   --m_pending;
				   const QJsonObject answer = result.toObject();
				   if (!error.isEmpty() && tracing())
					   fprintf(stderr, "[trace] listing of %s failed: %s\n",
							   QJsonDocument(sdPath).toJson(QJsonDocument::Compact).constData(), qPrintable(error));
				   if (tracing())
					   fprintf(stderr, "[trace] listing request %d (current %d): %lld files, reading %d, awaiting %d, error %s\n",
							   request, m_loading, static_cast<long long>(answer.value("files").toArray().size()),
							   answer.value("reading").toBool(), answer.value("awaiting_permission").toBool(),
							   qPrintable(error.left(200)));
				   if (request != m_loading) return; // a newer listing was asked for
				   if (!error.isEmpty()) {
					   // A refresh that fails keeps what's shown; opening a
					   // folder says why it couldn't.
					   if (quiet && m_state == FolderState::Ready) return;
					   m_inspector->show(nullptr, 0);
					   m_model->setEntries({});
					   m_state = FolderState::Failed;
					   m_failure = Rpc::readable(error);
					   updateStatus();
					   refreshNote();
					   return;
				   }
				   const bool reading = answer.value("reading").toBool();
				   const bool waiting = answer.value("awaiting_permission").toBool();
				   // Still being read, or waiting on a privacy prompt: asked
				   // again until it answers.
				   if (reading || waiting)
					   QTimer::singleShot(reading ? 300 : 3000, this, [this, request, sdPath] {
						   if (request == m_loading && here() == sdPath) load(sdPath, true);
					   });
				   QList<Entry> entries = entriesOf(answer.value("files").toArray());
				   m_state = waiting ? FolderState::Waiting : reading ? FolderState::Reading : FolderState::Ready;
				   applyEntries(std::move(entries));
				   updateStatus();
				   refreshNote();

			   });
}

// The folder's files, put in place only if they changed, so a refresh
// keeps the selection, the scroll position and the inspector as they are.
void MainWindow::applyEntries(QList<Entry> entries) {
	const auto signature = [](const Entry &entry) {
		QString tags;
		for (const TagRef &tag : entry.tags) tags += tag.id;
		return entry.name + '\x1f' + QString::number(entry.size) + '\x1f' + QString::number(entry.modified.toMSecsSinceEpoch()) +
			   (entry.directory ? "\x1f" "d" : "\x1f" "f") + tags;
	};
	bool same = entries.size() == m_model->rowCount();
	for (int row = 0; same && row < entries.size(); ++row) same = signature(entries.at(row)) == signature(m_model->entry(row));
	if (!same) {
		QStringList chosen;
		QString current;
		for (const QModelIndex &row : m_list->selectionModel()->selectedRows()) chosen << row.data().toString();
		current = m_list->selectionModel()->currentIndex().siblingAtColumn(0).data().toString();
		const int listScroll = m_list->verticalScrollBar()->value();
		const int gridScroll = m_grid->verticalScrollBar()->value();
		const int columnScroll = m_columns->open()->verticalScrollBar()->value();
		m_inspector->show(nullptr, 0);
		m_model->setEntries(std::move(entries));
		if (!m_fresh) {
			for (int row = 0; row < m_sorted->rowCount(); ++row) {
				const QModelIndex at = m_sorted->index(row, 0);
				if (chosen.contains(at.data().toString()))
					m_list->selectionModel()->select(at, QItemSelectionModel::Select | QItemSelectionModel::Rows);
				if (at.data().toString() == current) m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::NoUpdate);
			}
			m_list->verticalScrollBar()->setValue(listScroll);
			m_grid->verticalScrollBar()->setValue(gridScroll);
			m_columns->open()->verticalScrollBar()->setValue(columnScroll);
		}
	}
	if (m_fresh && (m_state == FolderState::Ready || m_model->rowCount() > 0)) {
		m_list->selectionModel()->clear();
		m_list->scrollToTop();
		m_grid->scrollToTop();
		m_columns->open()->scrollToTop();
		for (int row = 0; !m_reveal.isEmpty() && row < m_sorted->rowCount(); ++row) {
			const QModelIndex at = m_sorted->index(row, 0);
			if (at.data().toString() != m_reveal) continue;
			m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
			m_list->scrollTo(at);
			m_grid->scrollTo(at);
			m_columns->open()->scrollTo(at);
		}
		m_fresh = m_state != FolderState::Ready;
	}
	selectionChanged();
	selectWhenListed();
}

// A message in the status line for a few seconds: what an action did or
// why it couldn't. The folder's count comes back after.
void MainWindow::notify(const QString &text) {
	m_status->setText(text);
	m_noticeUntil = QDateTime::currentMSecsSinceEpoch() + 6000;
	QTimer::singleShot(6100, this, &MainWindow::updateStatus);
}

void MainWindow::updateStatus() {
	if (QDateTime::currentMSecsSinceEpoch() < m_noticeUntil) return;
	const int shown = m_sorted->rowCount();
	const bool searching = !m_sorted->filterRegularExpression().pattern().isEmpty();
	switch (m_state) {
	case FolderState::Failed:
		m_status->setText(tr("Couldn’t open this folder"));
		break;
	case FolderState::Waiting:
		m_status->setText(tr("Waiting for permission"));
		break;
	case FolderState::Reading:
		m_status->setText(tr("Reading… %1 so far").arg(m_model->rowCount()));
		break;
	case FolderState::Ready:
		m_status->setText(searching ? tr("%1 found").arg(shown) : items(shown));
		break;
	}
}

void MainWindow::refreshNote() {
	QString title, detail;
	if (m_state == FolderState::Failed) {
		title = tr("Couldn’t open this folder");
		detail = m_failure;
	} else if (m_state == FolderState::Waiting) {
		title = tr("Waiting for permission to open this folder");
#if defined(Q_OS_MACOS)
		detail = tr("Allow access in the system prompt, or in System Settings › Privacy & Security › Files and Folders. "
					"The folder fills in once access is granted.");
#else
		detail = tr("The folder fills in once it can be read.");
#endif
	} else if (m_sorted->rowCount() == 0) {
		title = m_model->rowCount() > 0 ? tr("No matches") : m_state == FolderState::Reading || m_readingStrip->isVisibleTo(this) ? tr("Reading…") : tr("This folder is empty");
	}
	if (title.isEmpty()) return m_note->hide();
	QString text = detail.isEmpty() ? title.toHtmlEscaped()
									: QStringLiteral("<p style='font-weight:600'>%1</p><p style='font-size:12px'>%2</p>")
										  .arg(title.toHtmlEscaped(), detail.toHtmlEscaped());
	// macOS keeps PrivateDrive out of the folder until it's allowed: the
	// place to allow it, a click away. Only then does the note take clicks.
	bool privacy = false;
#if defined(Q_OS_MACOS)
	privacy = m_state == FolderState::Waiting || (m_state == FolderState::Failed && m_failure.contains("Privacy & Security"));
	if (privacy)
		text += QStringLiteral("<p style='font-size:12px'><a href='privacy' style='color:%1; text-decoration:none'>%2</a></p>")
					.arg(QColor(Color::accent).name(), tr("Open Privacy & Security Settings…").toHtmlEscaped());
#endif
	m_note->setAttribute(Qt::WA_TransparentForMouseEvents, !privacy);
	m_note->setTextInteractionFlags(privacy ? Qt::LinksAccessibleByMouse : Qt::NoTextInteraction);
	m_note->setText(text);
	m_note->show();
	m_note->raise();
}

void MainWindow::openIndex(const QModelIndex &index) {
	if (!index.isValid()) return;
	// A copy: opening a folder replaces the list this entry is in.
	const Entry entry = m_model->entry(m_sorted->mapToSource(index).row());
	if (entry.directory) return navigate(entry.sdPath);
	// A VeraCrypt container or LUKS image opens inside PrivateDrive, with
	// its password; in a drive, read only.
	if (isMailFile(entry) && !inMailbox(entry.sdPath)) return browseArchive(entry);
	if (entry.localPath.isEmpty() && entry.name.endsWith(".zip", Qt::CaseInsensitive)) return browseArchive(entry);
	if (isContainerFile(entry)) return openContainer(QJsonObject{{"path", entry.sdPath}}, entry.name);
	// Pictures, films, music, text and PDFs show here: another app would
	// keep its own records of them (recent files, thumbnails, saved state).
	// In a drive everything opens here, as no other app should read it.
	if (Preview::shows(entry) || entry.localPath.isEmpty()) return preview(index.row());
	openOutside(entry);
}

void MainWindow::preview(int sortedRow) {
	const QModelIndex at = m_sorted->index(sortedRow, 0);
	if (!at.isValid()) return;
	const Entry entry = m_model->entry(m_sorted->mapToSource(at).row());
	// Looking at a zip archive or a mailbox is looking inside it (but not on
	// the way past it, from one file to the next).
	if (m_body->currentWidget() != m_preview && !inMailbox(entry.sdPath) &&
		(isMailFile(entry) || (!entry.directory && entry.name.endsWith(".zip", Qt::CaseInsensitive))))
		return browseArchive(entry);
	m_preview->showEntry(entry);
	m_body->setCurrentWidget(m_preview);
}

QList<Entry> MainWindow::selectedEntries() const {
	QList<Entry> entries;
	for (const QModelIndex &row : m_list->selectionModel()->selectedRows())
		entries.append(m_model->entry(m_sorted->mapToSource(row).row()));
	return entries;
}

void MainWindow::runAction(const QString &method, const QJsonObject &input, const QString &failure,
						   std::function<void(const QJsonValue &)> then) {
	++m_pending;
	Rpc::action(&m_daemon, method, m_library, input, [this, failure, method, input, then](const QJsonValue &output, const QString &error) {
		--m_pending;
		if (!error.isEmpty() && tracing())
			fprintf(stderr, "[trace] %s failed: %s — input %s\n", qPrintable(method), qPrintable(error),
					QJsonDocument(input).toJson(QJsonDocument::Compact).constData());
		if (!error.isEmpty()) {
			// Stopped from the jobs panel: not a failure.
			const QString why = Rpc::readable(error);
			notify(why.contains("stopped", Qt::CaseInsensitive) || why.contains("interrupted") ? tr("Stopped")
																										   : failure + ": " + why);
			reload(true);
			return;
		}
		if (then) then(output);
		reload(true);
	});
}

void MainWindow::contextMenu(const QPoint &globalPos) {
	const QList<Entry> selected = selectedEntries();
	QMenu menu(this);
	if (!selected.isEmpty()) {
		menu.addAction(tr("Open"), this, [this] {
			const QModelIndex current = m_list->selectionModel()->currentIndex();
			if (current.isValid()) openIndex(current);
		});
		if (selected.size() == 1 && selected.first().directory) {
			const QJsonObject folder = selected.first().sdPath;
			menu.addAction(tr("Open in New Tab"), this, [this, folder] { newTab(folder); });
		}
		if (selected.size() == 1 && !selected.first().localPath.isEmpty() && !selected.first().directory) {
			const Entry file = selected.first();
			menu.addAction(tr("Open With Default App"), this, [this, file] { openOutside(file); });
		}
		if (selected.size() == 1 && !selected.first().directory && selected.first().name.contains('.')) {
			const Entry file = selected.first();
			menu.addAction(tr("Open as Encrypted Container…"), this, [this, file] {
				openContainer(QJsonObject{{"path", file.sdPath}}, file.name);
			});
		}
		if (selected.size() == 1 && !selected.first().directory &&
			(selected.first().name.endsWith(".zip", Qt::CaseInsensitive) || isMailFile(selected.first())) &&
			!inMailbox(selected.first().sdPath)) {
			const Entry file = selected.first();
			menu.addAction(tr("Browse Contents"), this, [this, file] { browseArchive(file); });
		}
		menu.addAction(tr("Quick Look"), this, [this] {
			const QModelIndex current = m_list->selectionModel()->currentIndex();
			if (current.isValid()) preview(current.row());
		});
		menu.addSeparator();
		menu.addAction(tr("Rename…"), this, &MainWindow::renameSelected)->setEnabled(selected.size() == 1);
		menu.addAction(tr("Copy"), this, [this] { copySelection(false); });
		menu.addAction(tr("Cut"), this, [this] { copySelection(true); });
	}
	// Always: what another app copied pastes too.
	menu.addAction(tr("Paste"), this, &MainWindow::paste);
	menu.addAction(tr("New Folder"), this, &MainWindow::newFolder);
	menu.addAction(tr("New Text File"), this, &MainWindow::newTextFile)->setEnabled(m_at >= 0);
	{
		// In the folder clicked, or the one open.
		const QJsonObject where = selected.size() == 1 && selected.first().directory ? selected.first().sdPath : here();
		if (TerminalPanel::available())
			menu.addAction(tr("Open in Private Terminal"), this, [this, where] { openTerminal(where); })->setEnabled(m_at >= 0);
	}
	if (!selected.isEmpty()) {
		if (!selected.first().localPath.isEmpty())
			menu.addAction(tr("Show in %1").arg(fileManagerName()), this, [path = selected.first().localPath] {
				reveal(path);
			});
		menu.addSeparator();
		menu.addAction(inDrive(selected.first().sdPath) ? tr("Delete Permanently…") : tr("Move to Trash"), this,
					   &MainWindow::deleteSelected);
	}
	menu.exec(globalPos);
}

void MainWindow::copySelection(bool cut) {
	const QList<Entry> selected = selectedEntries();
	if (selected.isEmpty()) return;
	m_clipboard.clear();
	for (const Entry &entry : selected) m_clipboard.append(entry.sdPath);
	m_cut = cut;
	// What the clipboard is now: copying anything in another app after this
	// makes Paste mean that (as the Tauri app). Its contents aren't read.
	m_copiedAt = Intake::clipboardChangeCount();
	notify(cut ? tr("%1 to move").arg(items(selected.size())) : tr("%1 to copy").arg(items(selected.size())));
}

void MainWindow::paste() {
	if (m_at < 0) return;
	// PrivateDrive's own copy of files, unless something was copied in
	// another app since; then the clipboard's (read now, on Paste only).
	const long long now = Intake::clipboardChangeCount();
	if (m_clipboard.isEmpty() || (now >= 0 && now != m_copiedAt)) {
		m_clipboard.clear();
		return takeIn(Intake::clipboard(), here(), true);
	}
	const bool moving = m_cut;
	const QList<QJsonObject> sources = m_clipboard;
	if (transfer(sources, here(), moving) && moving) m_clipboard.clear();
}

bool MainWindow::transfer(const QList<QJsonObject> &sources, const QJsonObject &destination, bool moving) {
	if (sources.isEmpty() || destination.isEmpty()) return false;
	QJsonArray paths;
	bool drives = inDrive(destination);
	int leaving = 0;
	QString from;
	const Protection there = Protection::of(destination, m_drives, m_containers);
	for (const QJsonObject &source : sources) {
		paths.append(source);
		drives = drives || inDrive(source);
		const Protection here = Protection::of(source, m_drives, m_containers);
		if (here.encrypted && !there.encrypted) {
			++leaving;
			from = here.where;
		}
	}
	// Out of encryption: said, and asked, first (as the Tauri app does).
	const bool toThisMac = !destination.contains("Cloud");
	if (leaving > 0 &&
		!Sheet::confirm(this,
						(moving ? tr("Move %1 out of the encrypted drive?") : tr("Copy %1 out of the encrypted drive?"))
							.arg(items(leaving)),
						toThisMac ? tr("They're in %1, stored encrypted. On %2 they'll be stored decrypted, not "
									   "encrypted: any app that can read your files can read them.")
										.arg(from, Platform::thisComputerInText())
								  : tr("They're in %1, stored encrypted. On %2 they'll be stored decrypted, not "
									   "encrypted: anyone with access to it can read them.")
										.arg(from, there.where),
						moving ? tr("Move Out") : tr("Copy Out"), false, glyph("lock-key-open", Color::danger, "fill")))
		return false;
	notify(moving ? tr("Moving…") : tr("Copying…"));
	// Anything with a drive goes through the drive (encrypted on its way in).
	if (drives) {
		runAction("files.vaultTransfer", {{"sources", paths}, {"destination", destination}, {"move_files", moving}},
				  moving ? tr("Couldn’t move") : tr("Couldn’t copy"));
		return true;
	}
	runAction("files.copy",
			  {{"sources", QJsonObject{{"paths", paths}}}, {"destination", destination}, {"overwrite", false},
			   {"verify_checksum", false}, {"preserve_timestamps", true}, {"move_files", moving},
			   {"copy_method", "Auto"}, {"on_conflict", "AutoModifyName"}},
			  moving ? tr("Couldn’t move") : tr("Couldn’t copy"));
	return true;
}

// Files dropped on a folder (or the open one, when `destination` is
// empty): from this window, or from another app.
void MainWindow::drop(const QMimeData *data, QJsonObject destination) {
	if (destination.isEmpty()) destination = here();
	if (destination.isEmpty() || !data) return;
	QList<QJsonObject> sources = FileModel::dragged(data);
	const bool fromHere = !sources.isEmpty();
	if (!fromHere)
		for (const QUrl &url : data->urls())
			if (url.isLocalFile()) sources.append(local(QDir::cleanPath(url.toLocalFile())));
	// Nothing goes into itself, or back to the folder it's in.
	QList<QJsonObject> going;
	bool drives = inDrive(destination);
	for (const QJsonObject &source : std::as_const(sources)) {
		if (keyOf(parentOf(source)) == keyOf(destination) || within(destination, source)) continue;
		going.append(source);
		drives = drives || inDrive(source);
	}
	// From another app (a web browser): what it dragged, saved here.
	if (sources.isEmpty()) return takeIn(Intake::dropped(data), destination, false);
	if (going.isEmpty()) return;
	// As in Finder: a drag within this Mac moves (Option copies); into or
	// out of a drive it copies (Command moves); from another app it copies.
	const Qt::KeyboardModifiers keys = QGuiApplication::queryKeyboardModifiers();
	const bool moving = fromHere && (drives ? bool(keys & Qt::ControlModifier) : !(keys & Qt::AltModifier));
	transfer(going, destination, moving);
}

// What's pasted or dropped from another app: files are copied in (into a
// drive, encrypted on their way); an image, a link, text or a page is
// saved as a file, never over one that's there.
void MainWindow::takeIn(const QList<Intake::Item> &items, const QJsonObject &destination, bool pasted) {
	QList<QJsonObject> files;
	bool promised = false;
	for (const Intake::Item &item : items) {
		if (item.kind == Intake::Item::Promised) promised = true;
		if (item.kind != Intake::Item::Files) continue;
		for (const QString &path : item.paths) {
			const QJsonObject source = local(QDir::cleanPath(path));
			if (keyOf(parentOf(source)) != keyOf(destination) && !within(destination, source)) files.append(source);
		}
	}
	if (!files.isEmpty()) transfer(files, destination, false);
	const QList<Intake::File> saving = Intake::files(items, pasted);
	if (!saving.isEmpty()) save(saving, destination);
	if (promised && files.isEmpty() && saving.isEmpty())
		return notify(tr("That app hands its image only to the Finder: copy the image instead (right-click it, then Copy "
						 "Image) and paste it here."));
	if (items.isEmpty())
		notify(pasted ? tr("Nothing to paste") : tr("Nothing to save from that drop: try copying it and pasting here."));
}

// Files made from what was pasted or dropped, in `destination`: through the
// drive's socket into a drive (encrypted there), on disk on this Mac.
void MainWindow::save(const QList<Intake::File> &files, const QJsonObject &destination) {
	QPointer<MainWindow> self(this);
	auto finished = [self](const QStringList &saved, const QString &error) {
		QMetaObject::invokeMethod(self, [self, saved, error] {
			if (!self) return;
			if (!error.isEmpty()) return self->notify(tr("Couldn’t save: %1").arg(Rpc::readable(error)));
			self->notify(saved.size() == 1 ? tr("Saved “%1”").arg(saved.first()) : tr("Saved %1").arg(items(saved.size())));
			self->reload(true);
		});
	};
	if (destination.contains("Physical")) {
		const QString folder = destination.value("Physical").toObject().value("path").toString();
		QThreadPool::globalInstance()->start([files, folder, finished] {
			QStringList saved;
			for (const Intake::File &file : files)
				for (int n = 1; n <= 99; ++n) {
					QFile out(QDir(folder).filePath(Intake::variant(file.name, n)));
					// Never over a file that's there.
					if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
						if (out.exists()) continue;
						return finished(saved, out.errorString());
					}
					if (out.write(file.data) != file.data.size()) return finished(saved, out.errorString());
					saved << QFileInfo(out.fileName()).fileName();
					break;
				}
			finished(saved, {});
		});
		return;
	}
	const QJsonObject cloud = destination.value("Cloud").toObject();
	const QString folder = cloud.value("path").toString().section('/', 0, -1, QString::SectionSkipEmpty);
	Vault::access(&m_daemon, cloud.value("identifier").toString(),
				  [files, folder, finished](std::optional<Vault::Access> access, const QString &error) {
					  if (!access) return finished({}, error);
					  QThreadPool::globalInstance()->start([files, folder, finished, access] {
						  QStringList saved;
						  for (const Intake::File &file : files)
							  for (int n = 1; n <= 99; ++n) {
								  const QString name = Intake::variant(file.name, n);
								  const QString path = "/" + (folder.isEmpty() ? name : folder + "/" + name);
								  // Never over a file that's there.
								  const Vault::Reply there = Vault::send(*access, "HEAD", path);
								  if (there.status == 200) continue;
								  if (there.status != 404) return finished(saved, there.error);
								  const Vault::Reply put = Vault::send(*access, "PUT", path, file.data);
								  if (!put.error.isEmpty()) return finished(saved, put.error);
								  saved << name;
								  break;
							  }
						  finished(saved, {});
					  });
				  });
}

// The selected name, edited in place (see RenameDelegate); the model asks
// for the rename once it's entered.
void MainWindow::renameSelected() {
	const QModelIndexList rows = m_list->selectionModel()->selectedRows();
	if (rows.size() != 1) return;
	QAbstractItemView *view = activeView();
	const QModelIndex name = rows.first().siblingAtColumn(FileModel::Name);
	view->scrollTo(name);
	view->setFocus();
	view->edit(name);
}

void MainWindow::newFolder() {
	if (m_at < 0) return;
	const auto name = Sheet::ask(this, tr("New Folder"), {}, tr("Create"), tr("untitled folder"),
								 glyph("folder-plus", Color::ink, "bold"));
	if (!name || name->trimmed().isEmpty()) return;
	runAction("files.createFolder", {{"parent", here()}, {"name", name->trimmed()}}, tr("Couldn’t make a folder"));
}

// An empty text file, named "untitled.txt" (numbered if taken), its name
// ready to type over.
void MainWindow::newTextFile() {
	if (m_at < 0) return;
	// Search results are no folder: back to the folder's files first.
	if (m_searchingDeep || !m_top->searchText().isEmpty()) m_top->endSearch();
	const QJsonObject where = here();
	++m_pending;
	Rpc::action(&m_daemon, "files.createFile", m_library,
				QJsonObject{{"parent", where}, {"name", tr("untitled") + ".txt"}},
				[this, where](const QJsonValue &made, const QString &error) {
					--m_pending;
					if (!error.isEmpty()) return notify(tr("Couldn’t make a text file") + ": " + Rpc::readable(error));
					if (here() != where) return;
					m_showWhenListed = titleOf(made.toObject().value("path").toObject(), true);
					m_editWhenListed = true;
					m_showIn = where;
					m_showUntil = QDateTime::currentMSecsSinceEpoch() + 10000;
					reload(true);
				});
}

void MainWindow::selectWhenListed() {
	if (m_showWhenListed.isEmpty()) return;
	if (here() != m_showIn || m_searchingDeep || QDateTime::currentMSecsSinceEpoch() > m_showUntil) {
		m_showWhenListed.clear();
		return;
	}
	for (int row = 0; row < m_sorted->rowCount(); ++row) {
		const QModelIndex at = m_sorted->index(row, 0);
		if (at.data().toString() != m_showWhenListed) continue;
		m_showWhenListed.clear();
		m_list->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
		activeView()->scrollTo(at);
		// After the selection has settled (the inspector, the columns).
		if (m_editWhenListed) QTimer::singleShot(0, this, [this] { renameSelected(); });
		return;
	}
	// Not listed yet (a drive's listing can lag a moment): look again.
	QTimer::singleShot(400, this, [this] {
		if (!m_showWhenListed.isEmpty()) reload(true);
	});
}

void MainWindow::deleteSelected() {
	const QList<Entry> selected = selectedEntries();
	if (selected.isEmpty()) return;
	QJsonArray paths;
	for (const Entry &entry : selected) paths.append(entry.sdPath);
	const QString what = selected.size() == 1 ? QStringLiteral("“%1”").arg(selected.first().name) : tr("%1 items").arg(selected.size());
	if (inDrive(selected.first().sdPath)) {
		// No Trash for a drive: it would keep the files on this Mac, decrypted.
		const bool encrypted = Protection::of(selected.first().sdPath, m_drives, m_containers).encrypted;
		if (!Sheet::confirm(this, tr("Delete %1 permanently?").arg(what),
							encrypted ? tr("Files in an encrypted drive don’t go to the Trash: the Trash would keep them "
										   "on %1, unencrypted. This can’t be undone.")
											.arg(Platform::thisComputerInText())
									  : tr("They’re deleted where they’re stored, not moved to the Trash. This can’t be "
										   "undone."),
							tr("Delete"), true, glyph("trash", Color::danger, "bold")))
			return;
		return runAction("files.vaultDelete", {{"paths", paths}, {"in_background", true}}, tr("Couldn’t delete"));
	}
	runAction("files.delete", {{"targets", QJsonObject{{"kind", "paths"}, {"paths", paths}}}, {"permanent", false}, {"recursive", true}},
			  tr("Couldn’t move to the Trash"));
}

// The menu bar (on macOS, the system's; elsewhere the same commands work
// as keyboard shortcuts in the window, which has no room for a menu bar).
void MainWindow::buildMenus() {
#if defined(Q_OS_MACOS)
	auto *bar = new QMenuBar(nullptr);
#else
	auto *bar = new QMenuBar(this);
	bar->hide();
#endif
	// A command, with its shortcut working in the whole window.
	auto command = [this](QMenu *menu, const QString &title, const QKeySequence &keys, std::function<void()> run) {
		QAction *action = menu->addAction(title);
		action->setShortcut(keys);
		action->setShortcutContext(Qt::WindowShortcut);
		connect(action, &QAction::triggered, this, std::move(run));
		addAction(action);
		return action;
	};
	// While a field or the text editor has the keyboard, editing keys edit it.
	auto field = [] { return qobject_cast<QLineEdit *>(QApplication::focusWidget()); };
	auto editor = [] { return qobject_cast<QPlainTextEdit *>(QApplication::focusWidget()); };

	QMenu *app = bar->addMenu(tr("PrivateDrive"));
	command(app, tr("About PrivateDrive"), {}, [this] { showAbout(); })->setMenuRole(QAction::AboutRole);
	command(app, tr("Settings…"), QKeySequence(Qt::CTRL | Qt::Key_Comma), [this] { showSettings(); })
		->setMenuRole(QAction::PreferencesRole);
	command(app, tr("Quit PrivateDrive"), QKeySequence::Quit, [] { QApplication::quit(); })->setMenuRole(QAction::QuitRole);

	QMenu *file = bar->addMenu(tr("File"));
	command(file, tr("New Tab"), QKeySequence(Qt::CTRL | Qt::Key_T), [this] {
		if (m_at >= 0) newTab(here());
	});
	command(file, tr("New Folder…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), [this] { newFolder(); });
	command(file, tr("New Text File"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_N), [this] { newTextFile(); });
	command(file, tr("Open"), QKeySequence::Open, [this] { openSelection(); });
	command(file, tr("Quick Look"), QKeySequence(Qt::CTRL | Qt::Key_Y), [this] {
		const QModelIndex current = m_list->selectionModel()->currentIndex();
		if (current.isValid()) preview(current.row());
	});
	command(file, tr("Rename…"), {}, [this] { renameSelected(); });
	file->addSeparator();
	command(file, tr("Delete…"), QKeySequence(Qt::CTRL | Qt::Key_Backspace), [this, field, editor] {
		// In a field or the editor the key deletes text, never files.
		if (field() || editor()) return;
		if (m_body->currentWidget() == m_preview) return;
		deleteSelected();
	});
	file->addSeparator();
	// The tab, or with one tab the window, as in Finder.
	command(file, tr("Close Tab"), QKeySequence(Qt::CTRL | Qt::Key_W), [this] {
		if (m_tabs.size() > 1) closeTab(m_tab);
		else close();
	});

	QMenu *edit = bar->addMenu(tr("Edit"));
	command(edit, tr("Cut"), QKeySequence::Cut, [this, field, editor] {
		if (field()) return field()->cut();
		if (editor()) return editor()->cut();
		copySelection(true);
	});
	command(edit, tr("Copy"), QKeySequence::Copy, [this, field, editor] {
		if (field()) return field()->copy();
		if (editor()) return editor()->copy();
		copySelection(false);
	});
	command(edit, tr("Paste"), QKeySequence::Paste, [this, field, editor] {
		if (field()) return field()->paste();
		if (editor()) return editor()->paste();
		paste();
	});
	command(edit, tr("Select All"), QKeySequence::SelectAll, [this, field, editor] {
		if (field()) return field()->selectAll();
		if (editor()) return editor()->selectAll();
		m_list->selectAll();
	});
	edit->addSeparator();
	command(edit, tr("Find"), QKeySequence::Find, [this] { m_top->focusSearch(); });

	QMenu *view = bar->addMenu(tr("View"));
	command(view, tr("as List"), QKeySequence(Qt::CTRL | Qt::Key_1), [this] { setViewMode(ViewMode::List); });
	command(view, tr("as Icons"), QKeySequence(Qt::CTRL | Qt::Key_2), [this] { setViewMode(ViewMode::Icons); });
	command(view, tr("as Columns"), QKeySequence(Qt::CTRL | Qt::Key_3), [this] { setViewMode(ViewMode::Columns); });
	view->addSeparator();
	command(view, tr("Show or Hide Hidden Files"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Period),
			[this] { setShowHidden(!m_showHidden); });
	command(view, tr("Show or Hide Inspector"), QKeySequence(Qt::CTRL | Qt::Key_I), [this] { toggleInspector(); });
	command(view, tr("Jobs"), {}, [this] { m_sidebar->jobsButton()->click(); });
	if (TerminalPanel::available())
		command(view, tr("Private Terminal"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_T), [this] {
			if (m_terminal->isVisible()) return m_terminal->close();
			if (m_at >= 0) openTerminal(here());
		});
	view->addSeparator();
	command(view, tr("Refresh"), QKeySequence(Qt::CTRL | Qt::Key_R), [this] { reload(); });

	QMenu *places = bar->addMenu(tr("Go"));
	command(places, tr("Back"), QKeySequence::Back, [this] { emit m_top->back(); });
	command(places, tr("Forward"), QKeySequence::Forward, [this] { emit m_top->forward(); });
	command(places, tr("Enclosing Folder"), QKeySequence(Qt::CTRL | Qt::Key_Up), [this] { emit m_top->ancestor(1); });
	command(places, tr("Open Selection"), QKeySequence(Qt::CTRL | Qt::Key_Down), [this] { openSelection(); });
	places->addSeparator();
	const QList<std::tuple<QString, QStandardPaths::StandardLocation, QKeySequence>> folders = {
		{tr("Home"), QStandardPaths::HomeLocation, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H)},
		{tr("Desktop"), QStandardPaths::DesktopLocation, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D)},
		{tr("Documents"), QStandardPaths::DocumentsLocation, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O)},
		{tr("Downloads"), QStandardPaths::DownloadLocation, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_L)},
	};
	for (const auto &[title, location, keys] : folders) {
		const QString path = QStandardPaths::writableLocation(location);
		command(places, title, keys, [this, path] { go(path); });
	}

	QMenu *window = bar->addMenu(tr("Window"));
	command(window, tr("Minimize"), QKeySequence(Qt::CTRL | Qt::Key_M), [this] { showMinimized(); });
	command(window, tr("Zoom"), {}, [this] { isMaximized() ? showNormal() : showMaximized(); });
	window->addSeparator();
	command(window, tr("Show Next Tab"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketRight),
			[this] { switchTab((m_tab + 1) % int(m_tabs.size())); });
	command(window, tr("Show Previous Tab"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft),
			[this] { switchTab((m_tab + int(m_tabs.size()) - 1) % int(m_tabs.size())); });
}

void MainWindow::openSelection() {
	const QModelIndex current = m_list->selectionModel()->currentIndex();
	if (current.isValid() && m_list->selectionModel()->isSelected(current)) return openIndex(current);
	const QModelIndexList rows = m_list->selectionModel()->selectedRows();
	if (!rows.isEmpty()) openIndex(rows.first());
}

void MainWindow::setViewMode(ViewMode mode) {
	m_viewMode = mode;
	m_views->setCurrentWidget(mode == ViewMode::Icons	 ? static_cast<QWidget *>(m_grid)
							  : mode == ViewMode::Columns ? static_cast<QWidget *>(m_columns)
														  : m_list);
	m_top->setViewMode(int(mode));
	showColumns();
	if (m_note->isVisible()) m_note->raise();
}

QAbstractItemView *MainWindow::activeView() const {
	switch (m_viewMode) {
	case ViewMode::Icons: return m_grid;
	case ViewMode::Columns: return m_columns->open();
	case ViewMode::List: break;
	}
	return m_list;
}

void MainWindow::showColumns() {
	if (m_viewMode != ViewMode::Columns || m_at < 0) return;
	const QJsonObject open = here();
	// A place outside the columns' first folder starts them anew there.
	if (m_columnRoot.isEmpty() || !within(open, m_columnRoot)) m_columnRoot = open;
	QList<QJsonObject> chain{open};
	QStringList onTheWay;
	QJsonObject at = open;
	while (keyOf(at) != keyOf(m_columnRoot)) {
		const QJsonObject parent = parentOf(at);
		if (keyOf(parent) == keyOf(at)) break;
		onTheWay.prepend(titleOf(at, true));
		chain.prepend(parent);
		at = parent;
	}
	m_columns->showChain(chain, onTheWay);
}

void MainWindow::listFolder(const QJsonObject &folder, std::function<void(const QList<Entry> &)> done, int triesLeft) {
	const QJsonObject input{{"path", folder},		  {"limit", QJsonValue::Null}, {"include_hidden", m_showHidden},
							{"sort_by", "name"},	  {"folders_first", true},	   {"overlay", QJsonValue::Null}};
	Rpc::query(&m_daemon, "files.directory_listing", m_library, input,
			   [this, folder, done, triesLeft](const QJsonValue &result, const QString &error) {
				   if (!error.isEmpty()) return done({});
				   const QJsonObject answer = result.toObject();
				   done(entriesOf(answer.value("files").toArray()));
				   // Still being read: asked again, shown as it fills.
				   if ((answer.value("reading").toBool() || answer.value("awaiting_permission").toBool()) && triesLeft > 0)
					   QTimer::singleShot(300, this, [this, folder, done, triesLeft] { listFolder(folder, done, triesLeft - 1); });
			   });
}

QString MainWindow::titleOf(const QJsonObject &sdPath, bool asNamed) const {
	if (sdPath.contains("Physical")) {
		const QString path = QDir::cleanPath(sdPath.value("Physical").toObject().value("path").toString());
		if (!asNamed && path == QDir::homePath()) return tr("Home");
		if (path == "/") return asNamed ? QString() : tr("Macintosh HD");
		return QFileInfo(path).fileName();
	}
	const QJsonObject cloud = sdPath.value("Cloud").toObject();
	const QString path = QDir::cleanPath("/" + cloud.value("path").toString());
	if (path == "/") return asNamed ? QString() : m_driveNames.value(cloud.value("identifier").toString(), tr("Drive"));
	return path.section('/', -1);
}

void MainWindow::saveTab() {
	if (m_tab < 0 || m_tab >= m_tabs.size()) return;
	m_tabs[m_tab] = Tab{m_history, m_at, m_viewMode, m_columnRoot};
}

void MainWindow::showTabs() {
	saveTab();
	QStringList titles;
	for (const Tab &tab : std::as_const(m_tabs))
		titles << (tab.at >= 0 && tab.at < tab.history.size() ? titleOf(tab.history.at(tab.at)) : tr("New Tab"));
	m_tabStrip->setTabs(titles, m_tab);
}

void MainWindow::newTab(const QJsonObject &at) {
	if (m_body->currentWidget() == m_preview && !m_preview->mayLeave()) return;
	saveTab();
	m_tabs.append(Tab{{}, -1, m_viewMode, {}});
	m_tab = int(m_tabs.size()) - 1;
	m_history.clear();
	m_at = -1;
	m_columnRoot = {};
	m_shown = {};
	navigate(at);
}

void MainWindow::switchTab(int index) {
	if (index == m_tab || index < 0 || index >= m_tabs.size()) return;
	if (m_body->currentWidget() == m_preview && !m_preview->mayLeave()) return;
	saveTab();
	loadTab(index);
}

void MainWindow::loadTab(int index) {
	m_tab = index;
	const Tab tab = m_tabs.at(index);
	m_history = tab.history;
	m_at = tab.at;
	m_columnRoot = tab.columnRoot;
	m_shown = {};
	m_viewMode = tab.mode;
	m_views->setCurrentWidget(tab.mode == ViewMode::Icons	? static_cast<QWidget *>(m_grid)
							  : tab.mode == ViewMode::Columns ? static_cast<QWidget *>(m_columns)
															  : m_list);
	m_top->setViewMode(int(tab.mode));
	if (m_at >= 0) navigate(m_history.at(m_at), false);
	showTabs();
}

void MainWindow::closeTab(int index) {
	if (m_tabs.size() < 2 || index < 0 || index >= m_tabs.size()) return;
	if (index != m_tab) {
		m_tabs.removeAt(index);
		if (index < m_tab) --m_tab;
		return showTabs();
	}
	if (m_body->currentWidget() == m_preview && !m_preview->mayLeave()) return;
	m_tabs.removeAt(index);
	// The tab to its left takes its place (or the new first one); the
	// closed tab has nothing to keep.
	m_tab = -1;
	loadTab(std::max(0, index - 1));
}

void MainWindow::searchDeep() {
	const QString text = m_top->searchText().trimmed();
	const int scope = m_top->searchScope();
	if (scope == 0 || text.size() < 2 || m_at < 0) return;
	m_deepSearch->cancel();
	m_searchingDeep = true;
	m_deepFound = 0;
	m_inspector->show(nullptr, 0);
	m_model->setEntries({});
	m_list->setColumnHidden(FileModel::Where, false);
	m_columns->showOpenOnly();
	m_state = FolderState::Reading;
	m_status->setText(tr("Searching…"));
	refreshNote();
	// Where it looks: this folder, or the home folder and every open drive
	// and container.
	QList<QJsonObject> places;
	if (scope == 1) {
		places << here();
	} else {
		bool home = true;
#ifdef PD_DEV_HOOKS
		// A test copy never searches the person's own home folder: only a
		// stand-in one in a temporary folder (HOME pointed there).
		if (qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_SCRIPT")) {
			const QString path = QDir(QDir::homePath()).canonicalPath();
			home = path.startsWith("/private/tmp/") || path.startsWith("/private/var/folders/") || path.startsWith("/tmp/");
		}
#endif
		if (home) places << local(QDir::homePath());
		for (auto it = m_driveOpen.cbegin(); it != m_driveOpen.cend(); ++it)
			if (it.value()) places << vaultPath(it.key());
		for (const QJsonValue &value : std::as_const(m_containers)) places << vaultPath(value.toObject().value("id").toString());
	}
	// A drive's searched over its socket: its access first, one at a time.
	auto roots = std::make_shared<QList<DeepSearch::Root>>();
	auto next = std::make_shared<std::function<void(int)>>();
	const int asked = ++m_loading;
	*next = [this, places, roots, next, text, asked](int at) {
		if (asked != m_loading || !m_searchingDeep) return;
		if (at == places.size()) {
			m_deepSearch->start(*roots, text, m_showHidden);
			// Let go of this step once it has returned (it holds itself).
			return QTimer::singleShot(0, this, [next] { *next = nullptr; });
		}
		const QJsonObject place = places.at(at);
		const QString label = titleOf(place);
		if (place.contains("Physical")) {
			roots->append({place, label, std::nullopt});
			return (*next)(at + 1);
		}
		Vault::access(&m_daemon, place.value("Cloud").toObject().value("identifier").toString(),
					  [roots, next, place, label, at](std::optional<Vault::Access> access, const QString &) {
						  if (access) roots->append({place, label, access});
						  if (*next) (*next)(at + 1);
					  });
	};
	(*next)(0);
}

void MainWindow::endDeepSearch() {
	m_deepSearch->cancel();
	m_searchDelay->stop();
	m_searchingDeep = false;
	m_list->setColumnHidden(FileModel::Where, true);
	if (m_at < 0) return;
	// The folder's files again.
	m_model->setEntries({});
	m_fresh = true;
	m_state = FolderState::Reading;
	showColumns();
	load(here());
}

void MainWindow::tabsLeaveDrive(const QString &id) {
	const auto inDrive = [&id](const QJsonObject &sdPath) {
		return sdPath.contains("Cloud") && sdPath.value("Cloud").toObject().value("identifier").toString() == id;
	};
	for (int i = 0; i < m_tabs.size(); ++i) {
		Tab &tab = m_tabs[i];
		if (i == m_tab || tab.at < 0 || !inDrive(tab.history.value(tab.at))) continue;
		tab = Tab{{local(fallbackPlace())}, 0, tab.mode, {}};
	}
	showTabs();
}

void MainWindow::toggleInspector() {
	m_inspector->setVisible(!m_inspector->isVisible());
	m_top->setInspector(m_inspector->isVisible());
}

void MainWindow::setShowHidden(bool show) {
	m_showHidden = show;
	reload();
}

void MainWindow::showFolderMenu(const QPoint &at) {
	QMenu menu(this);
	menu.addAction(tr("New Folder…"), this, &MainWindow::newFolder)->setEnabled(m_at >= 0);
	menu.addAction(tr("New Text File"), this, &MainWindow::newTextFile)->setEnabled(m_at >= 0);
	menu.addAction(m_clipboard.isEmpty() ? tr("Paste") : tr("Paste %1").arg(items(m_clipboard.size())), this,
				   &MainWindow::paste);
	menu.addAction(tr("Refresh"), this, [this] { reload(); });
	if (TerminalPanel::available())
		menu.addAction(tr("Open in Private Terminal"), this, [this] { openTerminal(here()); })->setEnabled(m_at >= 0);
	const QJsonObject location = here();
	if (location.contains("Physical")) {
		menu.addSeparator();
		const QString path = location.value("Physical").toObject().value("path").toString();
		menu.addAction(tr("Show in %1").arg(fileManagerName()), this, [path] { reveal(path); });
	} else if (inDrive(location)) {
		menu.addSeparator();
		const QString id = location.value("Cloud").toObject().value("identifier").toString();
		menu.addAction(tr("Close “%1”").arg(m_driveNames.value(id, tr("Drive"))), this, [this, id] { closeDrive(id); });
	}
	menu.exec(at);
}

void MainWindow::showViewMenu(const QPoint &at) {
	QMenu menu(this);
	QAction *asList = menu.addAction(tr("as List"), this, [this] { setViewMode(ViewMode::List); });
	QAction *asIcons = menu.addAction(tr("as Icons"), this, [this] { setViewMode(ViewMode::Icons); });
	QAction *asColumns = menu.addAction(tr("as Columns"), this, [this] { setViewMode(ViewMode::Columns); });
	for (QAction *action : {asList, asIcons, asColumns}) action->setCheckable(true);
	asList->setChecked(m_viewMode == ViewMode::List);
	asIcons->setChecked(m_viewMode == ViewMode::Icons);
	asColumns->setChecked(m_viewMode == ViewMode::Columns);
	menu.addSeparator();
	QMenu *sortBy = menu.addMenu(tr("Sort By"));
	const int column = m_list->header()->sortIndicatorSection();
	const Qt::SortOrder order = m_list->header()->sortIndicatorOrder();
	const QList<QPair<int, QString>> columns = {{FileModel::Name, tr("Name")},
												 {FileModel::Modified, tr("Date Modified")},
												 {FileModel::Size, tr("Size")},
												 {FileModel::Type, tr("Kind")}};
	for (const auto &[by, title] : columns) {
		QAction *action = sortBy->addAction(title, this, [this, by, order] { m_list->sortByColumn(by, order); });
		action->setCheckable(true);
		action->setChecked(column == by);
	}
	sortBy->addSeparator();
	QAction *ascending = sortBy->addAction(tr("Ascending"), this, [this, column] { m_list->sortByColumn(column, Qt::AscendingOrder); });
	QAction *descending =
		sortBy->addAction(tr("Descending"), this, [this, column] { m_list->sortByColumn(column, Qt::DescendingOrder); });
	ascending->setCheckable(true);
	descending->setCheckable(true);
	ascending->setChecked(order == Qt::AscendingOrder);
	descending->setChecked(order == Qt::DescendingOrder);
	menu.addSeparator();
	QAction *folders = menu.addAction(tr("Keep Folders on Top"), this, [this](bool on) { m_sorted->setFoldersFirst(on); });
	folders->setCheckable(true);
	folders->setChecked(m_sorted->foldersFirst());
	QAction *hidden = menu.addAction(tr("Show Hidden Files"), this, [this](bool on) { setShowHidden(on); });
	hidden->setCheckable(true);
	hidden->setChecked(m_showHidden);
	menu.exec(at);
}

void MainWindow::showMoreMenu(const QPoint &at) {
	QMenu menu(this);
	menu.addAction(tr("Select All"), this, [this] { m_list->selectAll(); });
	menu.addAction(m_inspector->isVisible() ? tr("Hide Inspector") : tr("Show Inspector"), this, &MainWindow::toggleInspector);
	menu.addAction(tr("Jobs"), this, [this] { m_sidebar->jobsButton()->click(); });
	menu.addSeparator();
	QMenu *look = menu.addMenu(tr("Appearance"));
	const QList<QPair<Appearance, QString>> looks = {
		{Appearance::System, tr("Match System")}, {Appearance::Light, tr("Light")}, {Appearance::Dark, tr("Dark")}};
	for (const auto &[choice, title] : looks) {
		QAction *action = look->addAction(title, this, [choice] { setAppearance(choice); });
		action->setCheckable(true);
		action->setChecked(appearance() == choice);
	}
	menu.addSeparator();
	menu.addAction(tr("Settings…"), this, &MainWindow::showSettings);
	menu.addAction(tr("About PrivateDrive"), this, &MainWindow::showAbout);
	menu.exec(at);
}

void MainWindow::showSettings() { SettingsWindow::show(this, settingsHooks(), "general"); }

void MainWindow::showAbout() { SettingsWindow::show(this, settingsHooks(), "about"); }

SettingsHooks MainWindow::settingsHooks() {
	return {[this] { return m_showHidden; }, [this](bool show) { setShowHidden(show); },
			[this] { return m_sorted->foldersFirst(); }, [this](bool first) { m_sorted->setFoldersFirst(first); },
			[this](std::function<void(const QStringList &, const QString &)> done) {
				Rpc::query(&m_daemon, "core.diagnostics", {}, QJsonObject{}, [done](const QJsonValue &result, const QString &error) {
					QStringList lines;
					for (const QJsonValue &line : result.toObject().value("lines").toArray()) lines << line.toString();
					done(lines, Rpc::readable(error));
				});
			}};
}

void MainWindow::closeEvent(QCloseEvent *event) {
	// Unsaved text in Quick Preview: asked about before quitting.
	if (m_body->currentWidget() == m_preview && !m_preview->mayLeave()) return event->ignore();
	// Drives mounted for other apps are unmounted first, their uploads
	// finished: their cache is in memory, and goes with them.
	if (!m_readyToQuit) {
		QStringList mounted;
		for (const QJsonValue &value : std::as_const(m_drives))
			if (!value.toObject().value("mounted_at").toString().isEmpty()) mounted << value.toObject().value("id").toString();
		if (!mounted.isEmpty()) {
			event->ignore();
			unmountToQuit(mounted);
			return;
		}
	}
	// Settings goes with the window: PrivateDrive quits with its last one.
	if (SettingsWindow *settings = SettingsWindow::open()) settings->close();
	QMainWindow::closeEvent(event);
}

void MainWindow::mousePressEvent(QMouseEvent *event) {
	// Only presses nothing else took get here: the window's ground.
	const bool moving = event->button() == Qt::LeftButton && windowHandle() && windowHandle()->startSystemMove();
	if (tracing()) fprintf(stderr, "[trace] press on the window's ground: %s\n", moving ? "moves the window" : "not moving");
	if (moving) {
		event->accept();
		return;
	}
	QMainWindow::mousePressEvent(event);
}

void MainWindow::mouseDoubleClickEvent(QMouseEvent *event) {
	// The band the title bar would be: the window's top, above the files.
	if (event->button() == Qt::LeftButton && event->position().y() < 62) {
#if defined(Q_OS_MACOS)
		titleBarDoubleClicked(this);
#else
		isMaximized() ? showNormal() : showMaximized();
#endif
		event->accept();
		return;
	}
	QMainWindow::mouseDoubleClickEvent(event);
}

void MainWindow::selectionChanged() {
	const QModelIndexList rows = m_list->selectionModel()->selectedRows();
	if (rows.size() == 1) {
		m_inspector->show(&m_model->entry(m_sorted->mapToSource(rows.first()).row()), 1);
	} else {
		m_inspector->show(nullptr, rows.size());
	}
}

void MainWindow::showMemory() {
	// Everything PrivateDrive runs, as Activity Monitor counts it: this
	// window, the daemon, and the drive servers and terminals.
	const Memory::Footprint used = Memory::footprint(m_daemon.pid());
	const auto size = [](qint64 bytes) { return QLocale().formattedDataSize(bytes, 0, QLocale::DataSizeSIFormat); };
	qint64 total = 0;
	for (const qint64 part : {used.app, used.daemon, used.helpers})
		if (part > 0) total += part;
	if (total <= 0) return;
	m_memory->setText(tr("Memory %1").arg(size(total)));
	QStringList parts{tr("This window: %1").arg(size(std::max<qint64>(used.app, 0)))};
	if (used.daemon > 0) parts << tr("Background service: %1").arg(size(used.daemon));
	if (used.helpers > 0) parts << tr("Drives and terminals: %1").arg(size(used.helpers));
	parts << tr("Thumbnails: %1 · reading and decoding now: %2")
				 .arg(size(Thumbnails::instance().bytes()), size(Budget::work().used()));
	m_memory->setToolTip(parts.join("\n"));
}
