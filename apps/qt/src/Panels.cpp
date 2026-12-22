#include "Panels.h"

#include "Drives.h"
#include "Platform.h"
#include "Theme.h"
#include "Thumbnails.h"
#include "Widgets.h"

#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QVBoxLayout>

using namespace Theme;

// ---- Sidebar ----------------------------------------------------------------

Sidebar::Sidebar(QWidget *parent) : QWidget(parent) {
	setFixedWidth(220);
	auto *column = new QVBoxLayout(this);
	// Room for the window's buttons, which sit on the sidebar.
	column->setContentsMargins(10, 40, 10, 10);
	column->setSpacing(0);

	m_library = new RaisedButton(QIcon(), tr("My Library"));
	m_library->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_library->setFixedHeight(36);
	m_library->setToolTip(tr("Library"));
	connect(m_library, &QAbstractButton::clicked, this,
			[this] { emit libraryMenu(m_library->mapToGlobal(QPoint(0, m_library->height() + 4))); });
	column->addWidget(m_library);
	column->addSpacing(16);

	auto *scroll = new QScrollArea;
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
	auto *content = new QWidget;
	auto *sections = new QVBoxLayout(content);
	sections->setContentsMargins(0, 0, 0, 0);
	sections->setSpacing(2);

	m_home = addItem(sections, QIcon(), tr("Home"), QDir::homePath());
	sections->addSpacing(14);

	auto *drivesHeading = new QHBoxLayout;
	drivesHeading->setContentsMargins(0, 0, 4, 0);
	drivesHeading->addWidget(new SidebarHeading(tr("Drives")), 1);
	auto *addDrive = new RaisedButton(QIcon());
	addDrive->setFixedSize(20, 20);
	addDrive->setToolTip(tr("Add a drive"));
	addDrive->setAccessibleName(tr("Add a drive"));
	m_addDrive = addDrive;
	connect(addDrive, &QAbstractButton::clicked, this, &Sidebar::addDriveClicked);
	drivesHeading->addWidget(addDrive, 0, Qt::AlignVCenter);
	sections->addLayout(drivesHeading);
	auto *drives = new QWidget;
	m_drives = new QVBoxLayout(drives);
	m_drives->setContentsMargins(0, 0, 0, 0);
	m_drives->setSpacing(2);
	sections->addWidget(drives);
	sections->addSpacing(14);

	sections->addWidget(new SidebarHeading(tr("Places")));
	const QList<QPair<QString, QStandardPaths::StandardLocation>> places = {
		{tr("Home"), QStandardPaths::HomeLocation},
		{tr("Desktop"), QStandardPaths::DesktopLocation},
		{tr("Documents"), QStandardPaths::DocumentsLocation},
		{tr("Downloads"), QStandardPaths::DownloadLocation},
		{tr("Pictures"), QStandardPaths::PicturesLocation},
		{tr("Movies"), QStandardPaths::MoviesLocation},
		{tr("Music"), QStandardPaths::MusicLocation},
	};
	for (const auto &[title, location] : places)
		addItem(sections, kind(location == QStandardPaths::HomeLocation ? "Home" : "Folder"), title,
				QStandardPaths::writableLocation(location));
	sections->addStretch();
	scroll->setWidget(content);
	column->addWidget(scroll, 1);

	auto *foot = new QHBoxLayout;
	foot->setContentsMargins(4, 8, 4, 0);
	m_jobs = new RaisedButton(QIcon());
	m_settings = new RaisedButton(QIcon());
	m_jobs->setFixedSize(36, 36);
	m_settings->setFixedSize(36, 36);
	m_jobs->setToolTip(tr("Jobs"));
	m_settings->setToolTip(tr("Settings"));
	connect(m_settings, &QAbstractButton::clicked, this, &Sidebar::settingsClicked);
	foot->addWidget(m_jobs);
	foot->addStretch();
	foot->addWidget(m_settings);
	column->addLayout(foot);
	retheme();
	connect(&notifier(), &Notifier::changed, this, &Sidebar::retheme);
}

void Sidebar::retheme() {
	m_library->setIcon(glyph("books", Color::accent, "fill"));
	m_library->setTrailing(glyph("caret-down", Color::sidebarInkFaint, "bold"));
	m_home->setIcon(glyph("house", Color::sidebarInkDull, "bold"));
	m_jobs->setIcon(glyph("list-bullets", Color::sidebarInkDull, "bold"));
	m_settings->setIcon(glyph("gear-six", Color::sidebarInkDull, "bold"));
	m_addDrive->setIcon(glyph("plus", Color::sidebarInkDull, "bold"));
	update();
}

void Sidebar::setLibrary(const QString &name) { m_library->setText(name); m_library->updateGeometry(); }

SidebarItem *Sidebar::addItem(QVBoxLayout *layout, const QIcon &icon, const QString &title, const QString &target) {
	auto *item = new SidebarItem(icon, title, target);
	connect(item, &QAbstractButton::clicked, this, [this, item] {
		item->setChecked(false); // the explorer marks where it went
		emit activated(item->target());
	});
	connect(item, &SidebarItem::dropped, this, [this, item](const QMimeData *data) { emit droppedOn(item->target(), data); });
	layout->addWidget(item);
	m_items.append(item);
	return item;
}

void Sidebar::setDrives(const QJsonArray &drives, const QJsonArray &containers, const QJsonArray &disks) {
	for (int i = m_items.size() - 1; i >= 0; --i) {
		const QString target = m_items.at(i)->target();
		if (!target.startsWith("drive:") && !target.startsWith("container:") && !target.startsWith("disk:")) continue;
		m_items.takeAt(i)->deleteLater();
	}
	for (const QJsonValue &value : drives) {
		const QJsonObject drive = value.toObject();
		const QString id = drive.value("id").toString();
		auto *item = addItem(m_drives, kind(Drives::iconOf(drive.value("backend").toString())), drive.value("name").toString(),
							 "drive:" + id);
		const bool open = drive.value("open").toBool();
		const QString mounted = drive.value("mounted_at").toString();
		if (!drive.value("encrypted").toBool(true)) {
			// Another computer's files as they are: no lock to show.
			item->setStatus(!mounted.isEmpty()
								? tr("Not encrypted, mounted for other apps at %1: every app on %2 can read its files.")
									  .arg(mounted, Platform::thisComputerInText())
							: open ? tr("Not encrypted: %1, shown in PrivateDrive only.").arg(drive.value("location").toString())
								   : tr("Not encrypted: %1. Click to connect.").arg(drive.value("location").toString()),
							!open && mounted.isEmpty());
			item->setMark(!mounted.isEmpty() ? glyph("warning", Color::warning, "fill")
						  : open			 ? glyph("plugs", Color::success, "bold")
											 : QIcon());
			item->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(item, &QWidget::customContextMenuRequested, this,
					[this, item](const QPoint &at) { emit itemMenu(item->target(), item->mapToGlobal(at)); });
			continue;
		}
		// The lock says what's decrypted: closed (nothing), open in
		// PrivateDrive only, or mounted for every app.
		item->setStatus(!mounted.isEmpty()
							? tr("Encrypted drive, mounted for other apps at %1: every app on %2 can read its files "
								 "decrypted until you unmount it.")
								  .arg(mounted, Platform::thisComputerInText())
						: open ? tr("Encrypted drive, open in PrivateDrive only: decrypted in its memory; no other program "
									"can see it.")
							   : tr("Encrypted drive, closed: stored encrypted at %1. Click to open it with its vault key.")
									 .arg(drive.value("location").toString()),
						!open && mounted.isEmpty());
		item->setMark(!mounted.isEmpty() ? glyph("warning", Color::warning, "fill")
					  : open			 ? glyph("lock-key-open", Color::accent, "fill")
										 : glyph("lock-key", Color::sidebarInkFaint, "fill"));
		item->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(item, &QWidget::customContextMenuRequested, this,
				[this, item](const QPoint &at) { emit itemMenu(item->target(), item->mapToGlobal(at)); });
	}
	for (const QJsonValue &value : containers) {
		const QJsonObject container = value.toObject();
		auto *item = addItem(m_drives, glyph(container.value("archive").toBool() ? "file-zip" : "lock", Color::sidebarInkDull, "fill"), container.value("name").toString(),
							 "container:" + container.value("id").toString());
		const bool disk = container.value("disk").toBool();
		if (container.value("archive").toBool()) {
			const bool reading = container.value("reading").isDouble();
			item->setMark(QIcon());
			item->setStatus((reading ? tr("%1, being read: %2% so far. %3").arg(container.value("format").toString())
										   .arg(int(container.value("reading").toDouble() * 100))
							 : container.value("incomplete").toBool()
								 ? tr("%1, not read to its end: what was found is shown. %2").arg(container.value("format").toString())
								 : tr("%1, browsed in PrivateDrive’s memory: nothing is unpacked to disk. %2")
									   .arg(container.value("format").toString()))
								.arg(Protection::containerPlace(container, drives, containers)),
							false);
			item->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(item, &QWidget::customContextMenuRequested, this,
					[this, item](const QPoint &at) { emit itemMenu(item->target(), item->mapToGlobal(at)); });
			continue;
		}
		item->setMark(glyph("lock-key-open", Color::accent, "fill"));
		item->setStatus(tr("%1 %2, open in PrivateDrive only (decrypted in its memory): %3, %4%5%6. %7%8")
							.arg(container.value("format").toString(), disk ? tr("disk") : tr("container"),
								 container.value("encryption").toString(), container.value("filesystem").toString(),
								 container.value("writable").toBool() ? QString() : tr(", read only"),
								 container.value("hidden").toBool() ? tr(", hidden volume") : QString(),
								 Protection::containerPlace(container, drives, containers),
								 disk ? tr(". Close it before unplugging the disk.") : QString()),
						false);
		item->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(item, &QWidget::customContextMenuRequested, this,
				[this, item](const QPoint &at) { emit itemMenu(item->target(), item->mapToGlobal(at)); });
	}
	for (const QJsonValue &value : disks) {
		const QJsonObject disk = value.toObject();
		auto *item = addItem(m_drives, glyph("hard-drive", Color::sidebarInkDull, "bold"), disk.value("name").toString(),
							 "disk:" + disk.value("device").toString());
		item->setStatus(tr("%1, %2 (%3). If it's encrypted with LUKS or VeraCrypt, click to open it with its password.")
							.arg(disk.value("kind").toString(),
								 QLocale().formattedDataSize(qint64(disk.value("size").toDouble()), 1, QLocale::DataSizeSIFormat),
								 disk.value("device").toString()),
						true);
	}
	if (!m_drivesNote) {
		m_drivesNote = new SidebarItem(QIcon(), QString(), QString());
		connect(m_drivesNote, &QAbstractButton::clicked, this, &Sidebar::addDriveClicked);
		m_drives->addWidget(m_drivesNote);
	}
	// With nothing in the section, a way to add the first drive.
	m_drives->removeWidget(m_drivesNote);
	m_drives->addWidget(m_drivesNote);
	if (drives.isEmpty() && containers.isEmpty() && disks.isEmpty()) {
		m_drivesNote->setText(tr("Add a drive…"));
		static_cast<SidebarItem *>(m_drivesNote)->setStatus(tr("Add a drive"), true);
		m_drivesNote->show();
	} else if (!m_drivesNote->property("error").toBool()) {
		m_drivesNote->hide();
	}
}

void Sidebar::setDrivesError(const QString &error) {
	if (!m_drivesNote) setDrives({}, {}, {});
	m_drivesNote->setProperty("error", !error.isEmpty());
	if (error.isEmpty()) return;
	m_drivesNote->setText(error.contains("keychain", Qt::CaseInsensitive)
							  ? tr("%1 refused access to your drives. Allow it, then click to retry.").arg(Platform::keyring())
							  : tr("Could not load drives. Click to retry."));
	static_cast<SidebarItem *>(m_drivesNote)->setStatus(error, true);
	m_drivesNote->show();
}

void Sidebar::select(const QString &target) {
	for (SidebarItem *item : std::as_const(m_items)) item->setChecked(item->target() == target);
	// Home is in two places; the upper one stands for it.
	bool marked = false;
	for (SidebarItem *item : std::as_const(m_items)) {
		if (item->isChecked() && marked) item->setChecked(false);
		marked = marked || item->isChecked();
	}
}

void Sidebar::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.fillRect(rect(), Color::sidebar);
}

// ---- Top bar ----------------------------------------------------------------

TopBar::TopBar(QWidget *parent) : QWidget(parent) {
	setFixedHeight(52);
	auto *row = new QHBoxLayout(this);
	row->setContentsMargins(12, 10, 12, 10);
	row->setSpacing(8);

	m_history = new SegmentedPair(QIcon(), QIcon());
	m_history->left()->setToolTip(tr("Back"));
	m_history->right()->setToolTip(tr("Forward"));
	connect(m_history->left(), &QAbstractButton::clicked, this, &TopBar::back);
	connect(m_history->right(), &QAbstractButton::clicked, this, &TopBar::forward);
	row->addWidget(m_history);

	m_location = new RaisedButton(kind("Folder"), QString());

	m_location->setMinimumWidth(150);
	m_location->setToolTip(tr("Enclosing folders"));
	connect(m_location, &QAbstractButton::clicked, this, [this] {
		if (m_ancestors.isEmpty()) return;
		QMenu menu(this);
		for (int i = 0; i < m_ancestors.size(); ++i)
			menu.addAction(kind("Folder"), m_ancestors.at(i), this, [this, i] { emit ancestor(i + 1); });
		menu.exec(m_location->mapToGlobal(QPoint(0, m_location->height() + 4)));
	});
	row->addWidget(m_location);
	auto *more = new RaisedButton(QIcon());
	m_glyphs.append({more, "dots-three"});
	more->setToolTip(tr("This folder"));
	connect(more, &QAbstractButton::clicked, this, [this, more] { emit folderMenu(more->mapToGlobal(QPoint(0, more->height() + 4))); });
	row->addWidget(more);
	// Encrypted or not, always said: the place shown, and so its files.
	m_protection = new ProtectionBadge;
	m_protection->setObjectName("topProtection");
	row->addSpacing(2);
	row->addWidget(m_protection, 0, Qt::AlignVCenter);
	row->addStretch();

	// Search: a field that opens beside its button and filters the folder.
	m_search = new QLineEdit;
	m_search->setPlaceholderText(tr("Search this folder"));
	m_search->setFixedWidth(200);
	m_search->hide();
	m_search->installEventFilter(this);
	connect(m_search, &QLineEdit::textChanged, this, &TopBar::search);
	// Where it looks: this folder, inside it, or everywhere.
	m_scopeButton = new RaisedButton(QIcon(), tr("This Folder"));
	m_scopeButton->setObjectName("searchScope");
	m_scopeButton->setToolTip(tr("Where to search"));
	m_scopeButton->hide();
	connect(m_scopeButton, &QAbstractButton::clicked, this, [this] {
		QMenu menu(this);
		const QStringList scopes{tr("This Folder"), tr("Inside This Folder"), tr("Everywhere")};
		for (int i = 0; i < scopes.size(); ++i) {
			QAction *action = menu.addAction(scopes.at(i), this, [this, i] { setScope(i); });
			action->setCheckable(true);
			action->setChecked(m_scope == i);
		}
		menu.addSeparator();
		menu.addAction(tr("Everywhere: your home folder and every open drive and container"))->setEnabled(false);
		menu.exec(m_scopeButton->mapToGlobal(QPoint(0, m_scopeButton->height() + 4)));
	});
	row->addWidget(m_scopeButton);
	row->addWidget(m_search);
	auto *search = new RaisedButton(QIcon());
	m_searchButton = search;
	search->setToolTip(tr("Search"));
	connect(search, &QAbstractButton::clicked, this, [this] {
		if (m_search->isVisible()) return endSearch();
		m_search->show();
		m_scopeButton->show();
		m_search->setFocus();
	});
	m_views = new RaisedButton(QIcon(), tr("Views"));
	m_views->setToolTip(tr("Show as a list, icons or columns"));
	connect(m_views, &QAbstractButton::clicked, this, &TopBar::toggleGrid);
	auto *settings = new RaisedButton(QIcon());
	settings->setToolTip(tr("View options"));
	connect(settings, &QAbstractButton::clicked, this,
			[this, settings] { emit viewMenu(settings->mapToGlobal(QPoint(0, settings->height() + 4))); });
	m_info = new RaisedButton(QIcon());
	m_info->setCheckable(true);
	m_info->setChecked(true);
	m_info->setToolTip(tr("Inspector"));
	connect(m_info, &QAbstractButton::clicked, this, &TopBar::toggleInspector);
	auto *menu = new RaisedButton(QIcon());
	menu->setToolTip(tr("More"));
	connect(menu, &QAbstractButton::clicked, this, [this, menu] { emit moreMenu(menu->mapToGlobal(QPoint(0, menu->height() + 4))); });
	for (QWidget *widget : {static_cast<QWidget *>(search), static_cast<QWidget *>(m_views),
							static_cast<QWidget *>(settings), static_cast<QWidget *>(m_info), static_cast<QWidget *>(menu)})
		row->addWidget(widget);
	m_glyphs.append({search, "magnifying-glass"});
	m_glyphs.append({settings, "sliders-horizontal"});
	m_glyphs.append({m_info, "info"});
	m_glyphs.append({menu, "dots-three"});
	retheme();
	connect(&notifier(), &Notifier::changed, this, &TopBar::retheme);
}

void TopBar::retheme() {
	m_history->left()->setIcon(glyph("arrow-left", Color::ink, "bold"));
	m_history->right()->setIcon(glyph("arrow-right", Color::ink, "bold"));
	m_location->setTrailing(glyph("caret-down", Color::inkFaint, "bold"));
	for (const auto &[button, name] : std::as_const(m_glyphs))
		button->setIcon(glyph(name, button == m_info && m_info->isChecked() ? QColor(Qt::white) : Color::ink, "bold"));
	setViewMode(m_viewMode);
	update();
}

void TopBar::setLocation(const QIcon &icon, const QString &name, const QStringList &ancestors) {
	m_location->setIcon(icon);
	m_location->setText(name);
	m_location->updateGeometry();
	m_ancestors = ancestors;
}

void TopBar::setProtection(const Protection &protection) { m_protection->setProtection(protection); }

QString TopBar::location() const { return m_location->text(); }

bool TopBar::eventFilter(QObject *watched, QEvent *event) {
	if (watched == m_search && event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
		endSearch();
		return true;
	}
	return QWidget::eventFilter(watched, event);
}

void TopBar::startSearch(const QString &text) {
	m_search->show();
	m_scopeButton->show();
	m_search->setText(text);
}

QString TopBar::searchText() const { return m_search->isVisible() ? m_search->text() : QString(); }

void TopBar::setScope(int scope) {
	if (scope == m_scope) return;
	m_scope = scope;
	const QStringList names{tr("This Folder"), tr("Inside"), tr("Everywhere")};
	m_scopeButton->setText(names.value(scope));
	m_search->setPlaceholderText(scope == 0 ? tr("Search this folder") : scope == 1 ? tr("Search inside this folder") : tr("Search everywhere"));
	emit searchScopeChanged(scope);
}

void TopBar::focusSearch() {
	m_search->show();
	m_search->setFocus();
	m_search->selectAll();
}

void TopBar::endSearch() {
	m_search->clear();
	m_search->hide();
	m_scopeButton->hide();
	setScope(0);
}

void TopBar::setNavigation(bool back, bool forward) {
	m_history->left()->setEnabled(back);
	m_history->right()->setEnabled(forward);
	m_history->update();
}

void TopBar::setViewMode(int mode) {
	m_viewMode = mode;
	m_views->setIcon(glyph(mode == 1 ? "squares-four" : mode == 2 ? "columns" : "rows", Color::ink, "bold"));
}

void TopBar::setInspector(bool shown) {
	m_info->setChecked(shown);
	retheme();
}

// ---- Inspector --------------------------------------------------------------

namespace {

QLabel *label(const QString &name, const QString &text = {}) {
	auto *label = new QLabel(text);
	label->setObjectName(name);
	return label;
}

} // namespace

Inspector::Inspector(QWidget *parent) : QWidget(parent) {
	setFixedWidth(280);
	auto *column = new QVBoxLayout(this);
	column->setContentsMargins(1, 0, 0, 0);
	column->setSpacing(0);
	// Tabs: the details, or the picture as large as it fits.
	auto *tabs = new QHBoxLayout;
	tabs->setContentsMargins(12, 10, 12, 4);
	tabs->setSpacing(6);
	m_detailsTab = new RaisedButton(QIcon());
	m_pictureTab = new RaisedButton(QIcon());
	m_detailsTab->setToolTip(tr("Details"));
	m_pictureTab->setToolTip(tr("Picture"));
	for (RaisedButton *tab : {m_detailsTab, m_pictureTab}) {
		tab->setCheckable(true);
		tab->setAutoExclusive(true);
		tabs->addWidget(tab);
		connect(tab, &QAbstractButton::clicked, this, [this] {
			retheme();
			if (m_showing) {
				const Entry shown = m_entry;
				show(&shown, 1);
			}
		});
	}
	m_detailsTab->setChecked(true);
	tabs->addStretch();
	column->addLayout(tabs);
	m_pages = new QStackedWidget;
	column->addWidget(m_pages, 1);

	m_empty = label("emptyNote", tr("Select an item to view details"));
	m_empty->setAlignment(Qt::AlignCenter);
	m_pages->addWidget(m_empty);

	auto *details = new QWidget;
	auto *layout = new QVBoxLayout(details);
	layout->setContentsMargins(18, 24, 18, 18);
	layout->setSpacing(6);
	m_preview = new QLabel;
	m_preview->setAlignment(Qt::AlignCenter);
	m_preview->setFixedHeight(180);
	layout->addWidget(m_preview);
	m_name = label("inspectorName");
	m_name->setAlignment(Qt::AlignCenter);
	m_name->setWordWrap(true);
	m_kind = label("inspectorKind");
	m_kind->setAlignment(Qt::AlignCenter);
	layout->addWidget(m_name);
	layout->addWidget(m_kind);
	m_tags = label("inspectorKind");
	m_tags->setAlignment(Qt::AlignCenter);
	m_tags->setTextFormat(Qt::RichText);
	layout->addWidget(m_tags);
	m_badge = new ProtectionBadge;
	m_badge->setObjectName("inspectorProtection");
	layout->addSpacing(4);
	layout->addWidget(m_badge, 0, Qt::AlignHCenter);
	layout->addSpacing(14);

	auto *rule = new QFrame;
	rule->setFixedHeight(1);
	rule->setObjectName("rule");
	layout->addWidget(rule);
	layout->addSpacing(10);

	auto *heading = new QHBoxLayout;
	heading->setSpacing(6);
	m_infoIcon = new QLabel;
	auto *infoIcon = m_infoIcon;
	auto *title = label("caption", tr("DETAILS"));
	title->setObjectName("sectionTitle");
	heading->addWidget(infoIcon);
	heading->addWidget(title);
	heading->addStretch();
	layout->addLayout(heading);
	layout->addSpacing(4);

	auto *grid = new QGridLayout;
	grid->setVerticalSpacing(8);
	for (const QString &name : {tr("Size"), tr("Extension"), tr("Kind"), tr("Modified")}) {
		auto *key = label("detailLabel", name);
		auto *value = label("detailValue");
		value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		value->setTextInteractionFlags(Qt::TextSelectableByMouse);
		const int row = grid->rowCount();
		grid->addWidget(key, row, 0);
		grid->addWidget(value, row, 1);
		m_details.append(qMakePair(key, value));
	}
	layout->addLayout(grid);

	// Storage: where the file is kept and whether encrypted there, as the
	// Tauri app's inspector says.
	layout->addSpacing(14);
	auto *storageRule = new QFrame;
	storageRule->setFixedHeight(1);
	storageRule->setObjectName("rule");
	layout->addWidget(storageRule);
	layout->addSpacing(10);
	auto *storageHeading = new QHBoxLayout;
	storageHeading->setSpacing(6);
	m_storageIcon = new QLabel;
	storageHeading->addWidget(m_storageIcon);
	auto *storageTitle = label("sectionTitle", tr("STORAGE"));
	storageHeading->addWidget(storageTitle);
	storageHeading->addStretch();
	layout->addLayout(storageHeading);
	layout->addSpacing(4);
	auto *storage = new QGridLayout;
	storage->setVerticalSpacing(8);
	for (const QString &name : {tr("Protection"), tr("Where"), tr("Stored at"), tr("Contents"), tr("Names")}) {
		auto *key = label("detailLabel", name);
		auto *value = label("detailValue");
		value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		value->setWordWrap(true);
		// The column's width decides; a long value wraps within it.
		value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		value->setTextInteractionFlags(Qt::TextSelectableByMouse);
		const int row = storage->rowCount();
		storage->addWidget(key, row, 0, Qt::AlignTop);
		storage->addWidget(value, row, 1);
		m_storage.append(qMakePair(key, value));
	}
	storage->setColumnStretch(1, 1);
	layout->addLayout(storage);
	m_storageNote = label("storageNote");
	m_storageNote->setWordWrap(true);
	layout->addSpacing(6);
	layout->addWidget(m_storageNote);
	layout->addStretch();
	m_open = new RaisedButton(QIcon());
	m_open->setToolTip(tr("Open"));
	connect(m_open, &QAbstractButton::clicked, this, &Inspector::open);
	layout->addWidget(m_open, 0, Qt::AlignHCenter);
	// Details and storage are taller than a short window: they scroll.
	auto *detailsScroll = new QScrollArea;
	detailsScroll->setFrameShape(QFrame::NoFrame);
	detailsScroll->setWidgetResizable(true);
	detailsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	detailsScroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
	detailsScroll->setWidget(details);
	m_pages->addWidget(detailsScroll);
	m_picture = new QLabel;
	m_picture->setAlignment(Qt::AlignCenter);
	m_pages->addWidget(m_picture);
	// The photo replaces the kind's icon once its thumbnail is made.
	connect(&Thumbnails::instance(), &Thumbnails::ready, this, [this](const QString &key) {
		if (key != m_shownPath || m_pages->currentIndex() == 0) return;
		const QPixmap picture = Thumbnails::instance().cached(key);
		if (picture.isNull()) return;
		QPixmap scaled = picture.scaled(QSize(240, 170) * devicePixelRatio(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
		scaled.setDevicePixelRatio(devicePixelRatio());
		m_preview->setPixmap(scaled);
		QPixmap large = picture.scaled(QSize(250, 420) * devicePixelRatio(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
		large.setDevicePixelRatio(devicePixelRatio());
		m_picture->setPixmap(large);
	});
	retheme();
	connect(&notifier(), &Notifier::changed, this, &Inspector::retheme);
}

void Inspector::retheme() {
	m_detailsTab->setIcon(glyph("info", m_detailsTab->isChecked() ? QColor(Qt::white) : Color::ink, "bold"));
	m_pictureTab->setIcon(glyph("image", m_pictureTab->isChecked() ? QColor(Qt::white) : Color::ink, "bold"));
	m_infoIcon->setPixmap(glyph("info", Color::accent, "bold").pixmap(14, 14));
	m_open->setIcon(glyph("arrow-square-out", Color::ink, "bold"));
	update();
}

void Inspector::show(const Entry *entry, int selectedCount) {
	m_showing = entry != nullptr;
	if (entry) m_entry = *entry;
	if (!entry) {
		m_shownPath.clear();
		m_empty->setText(selectedCount > 1 ? tr("%1 items selected").arg(selectedCount) : tr("Select an item to view details"));
		m_pages->setCurrentIndex(0);
		return;
	}
	m_pages->setCurrentIndex(m_pictureTab->isChecked() ? 2 : 1);
	m_shownPath = Thumbnails::handles(*entry) ? Thumbnails::keyOf(*entry) : QString();
	QPixmap picture = Thumbnails::handles(*entry) ? Thumbnails::instance().get(*entry) : QPixmap();
	if (picture.isNull()) picture = kind(FileModel::kindOf(*entry)).pixmap(QSize(128, 128), devicePixelRatio());
	else picture = picture.scaled(QSize(240, 170) * devicePixelRatio(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
	picture.setDevicePixelRatio(devicePixelRatio());
	m_preview->setPixmap(picture);
	m_picture->setPixmap(picture.scaled(QSize(250, 420) * devicePixelRatio(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
	m_name->setText(entry->name);
	m_kind->setText(FileModel::kindName(*entry).toLower());
	QStringList tags;
	for (const TagRef &tag : entry->tags)
		tags << QStringLiteral("<span style='color:%1'>●</span> %2").arg(tag.color.isEmpty() ? "#8e8f9e" : tag.color, tag.name.toHtmlEscaped());
	m_tags->setText(tags.join("&nbsp;&nbsp;"));
	m_tags->setVisible(!tags.isEmpty());
	const QString extension = QFileInfo(entry->name).suffix().toLower();
	const QStringList values = {
		entry->directory ? QStringLiteral("\u2014") : QLocale().formattedDataSize(entry->size, 1, QLocale::DataSizeSIFormat),
		entry->directory || extension.isEmpty() ? QStringLiteral("\u2014") : extension,
		FileModel::kindName(*entry),
		entry->modified.isValid() ? QLocale().toString(entry->modified.toLocalTime(), QLocale::ShortFormat) : QStringLiteral("\u2014"),
	};
	for (int i = 0; i < m_details.size(); ++i) m_details[i].second->setText(values.at(i));
	showStorage(*entry);
}

void Inspector::showStorage(const Entry &entry) {
	const Protection protection = m_protectionOf ? m_protectionOf(entry) : Protection{};
	m_badge->setProtection(protection);
	m_storageIcon->setPixmap(glyph(protection.encrypted ? "lock-key" : "hard-drive",
								   protection.encrypted ? Color::accent : Color::inkDull, protection.encrypted ? "fill" : "bold")
								 .pixmap(14, 14));
	// A long path shortened in its middle; all of it in the tooltip.
	const QString stored = !protection.storedAt.isEmpty() ? protection.storedAt : entry.localPath;
	const QStringList values = {
		protection.encrypted ? tr("Encrypted") : tr("Not encrypted"),
		protection.where,
		fontMetrics().elidedText(stored, Qt::ElideMiddle, 150),
		protection.contents,
		protection.names,
	};
	m_storage[2].second->setToolTip(stored);
	for (int i = 0; i < m_storage.size(); ++i) {
		m_storage[i].second->setText(values.at(i));
		m_storage[i].first->setVisible(!values.at(i).isEmpty());
		m_storage[i].second->setVisible(!values.at(i).isEmpty());
	}
	m_storage[0].second->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;")
										   .arg((protection.encrypted ? Color::accent : Color::danger).name()));
	m_storageNote->setText(protection.note);
}

void Inspector::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.fillRect(rect(), Color::app);
	painter.setPen(Color::appLine);
	painter.drawLine(0, 0, 0, height());
}

TabStrip::TabStrip(QWidget *parent) : QWidget(parent) {
	setFixedHeight(44);
	setMouseTracking(true);
	setObjectName("tabs");
}

void TabStrip::setTabs(const QStringList &titles, int current) {
	m_titles = titles;
	m_current = current;
	setVisible(titles.size() > 1);
	update();
}

QRect TabStrip::bar() const { return QRect(8, 4, width() - 16 - 28 - 8, 36); }

QRect TabStrip::tabRect(int index) const {
	const QRect area = bar().adjusted(4, 4, -4, -4);
	const int count = std::max<int>(1, int(m_titles.size()));
	const int gap = 4;
	const int each = (area.width() - gap * (count - 1)) / count;
	return QRect(area.left() + index * (each + gap), area.top(), each, area.height());
}

QRect TabStrip::closeRect() const {
	const QRect tab = tabRect(m_current);
	return QRect(tab.left() + 6, tab.center().y() - 10, 20, 20);
}

QRect TabStrip::plusRect() const { return QRect(width() - 8 - 28, 8, 28, 28); }

void TabStrip::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(Qt::NoPen);
	QColor box = Color::appBox;
	box.setAlphaF(0.8);
	painter.setBrush(box);
	painter.drawRoundedRect(bar(), 18, 18);
	QFont font = this->font();
	font.setPixelSize(13);
	painter.setFont(font);
	for (int i = 0; i < m_titles.size(); ++i) {
		const QRect tab = tabRect(i);
		if (i == m_current || i == m_hover) {
			QColor fill = i == m_current ? Color::appSelected : Color::appHover;
			if (i != m_current) fill.setAlphaF(0.5);
			painter.setBrush(fill);
			painter.drawRoundedRect(tab, tab.height() / 2.0, tab.height() / 2.0);
		}
		painter.setPen(i == m_current || i == m_hover ? Color::ink : Color::inkDull);
		const QRect text = tab.adjusted(24, 0, -24, 0);
		painter.drawText(text, Qt::AlignCenter, painter.fontMetrics().elidedText(m_titles.at(i), Qt::ElideRight, text.width()));
		painter.setPen(Qt::NoPen);
	}
	if (!m_titles.isEmpty()) {
		const QRect close = closeRect();
		if (m_hover == -2) {
			painter.setBrush(Color::appHover);
			painter.drawEllipse(close);
		}
		painter.setOpacity(m_hover == -2 ? 1.0 : 0.6);
		glyph("x", Color::ink, "bold").paint(&painter, close.adjusted(5, 5, -5, -5));
		painter.setOpacity(1.0);
	}
	const QRect plus = plusRect();
	if (m_hover == -3) {
		painter.setBrush(Color::appHover);
		painter.drawEllipse(plus);
	}
	glyph("plus", m_hover == -3 ? Color::ink : Color::inkDull, "bold").paint(&painter, plus.adjusted(7, 7, -7, -7));
}

void TabStrip::mousePressEvent(QMouseEvent *event) {
	const QPoint at = event->position().toPoint();
	if (event->button() != Qt::LeftButton) return QWidget::mousePressEvent(event);
	if (plusRect().contains(at)) return emit newTab();
	if (!m_titles.isEmpty() && closeRect().contains(at)) return emit closeRequested(m_current);
	for (int i = 0; i < m_titles.size(); ++i)
		if (tabRect(i).contains(at)) return emit activated(i);
}

void TabStrip::mouseMoveEvent(QMouseEvent *event) {
	const QPoint at = event->position().toPoint();
	int hover = -1;
	if (plusRect().contains(at)) hover = -3;
	else if (!m_titles.isEmpty() && closeRect().contains(at)) hover = -2;
	else
		for (int i = 0; i < m_titles.size(); ++i)
			if (tabRect(i).contains(at)) hover = i;
	if (hover != m_hover) {
		m_hover = hover;
		setToolTip(hover == -3 ? tr("New tab (%1)").arg(QKeySequence(Qt::CTRL | Qt::Key_T).toString(QKeySequence::NativeText)) : hover == -2 ? tr("Close tab") : hover >= 0 ? m_titles.at(hover) : QString());
		update();
	}
}

void TabStrip::leaveEvent(QEvent *) {
	m_hover = -1;
	update();
}

