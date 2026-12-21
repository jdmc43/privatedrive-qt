#include "Settings.h"

#include "Platform.h"
#include "Privacy.h"
#include "Theme.h"
#include "Widgets.h"

#if defined(Q_OS_MACOS)
#include "MacWindow.h"
#endif

#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QPlainTextEdit>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSvgRenderer>
#include <QUrl>
#include <QVBoxLayout>

using namespace Theme;

namespace {

QPointer<SettingsWindow> g_window;

QLabel *text(const QString &content, const char *object) {
	auto *label = new QLabel(content);
	label->setObjectName(object);
	label->setWordWrap(true);
	return label;
}

// A row: what it is, a line on what it does, and its control at the right.
QWidget *row(const QString &label, const QString &description, QWidget *control = nullptr) {
	auto *row = new QWidget;
	auto *line = new QHBoxLayout(row);
	line->setContentsMargins(16, 12, 16, 12);
	line->setSpacing(16);
	auto *words = new QVBoxLayout;
	words->setSpacing(2);
	words->addWidget(text(label, "settingLabel"));
	if (!description.isEmpty()) words->addWidget(text(description, "settingDescription"));
	line->addLayout(words, 1);
	if (control) line->addWidget(control, 0, Qt::AlignVCenter);
	return row;
}

// A titled group of rows: the title and a line above, the rows in a card.
QWidget *section(const QString &title, const QString &description, const QList<QWidget *> &rows) {
	auto *section = new QWidget;
	auto *column = new QVBoxLayout(section);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(10);
	auto *header = new QVBoxLayout;
	header->setContentsMargins(4, 0, 4, 0);
	header->setSpacing(2);
	header->addWidget(text(title, "settingsTitle"));
	if (!description.isEmpty()) header->addWidget(text(description, "settingsDescription"));
	column->addLayout(header);
	auto *card = new QFrame;
	card->setObjectName("settingsCard");
	auto *inside = new QVBoxLayout(card);
	inside->setContentsMargins(0, 0, 0, 0);
	inside->setSpacing(0);
	for (int i = 0; i < rows.size(); ++i) {
		if (i > 0) {
			auto *rule = new QFrame;
			rule->setObjectName("rule");
			rule->setFixedHeight(1);
			inside->addWidget(rule);
		}
		inside->addWidget(rows.at(i));
	}
	column->addWidget(card);
	return section;
}

// A note under a section, in its own quiet box.
QWidget *note(const QString &content) {
	QLabel *label = text(content, "settingsNote");
	label->setTextFormat(Qt::PlainText);
	return label;
}

// A page: its sections, at most 672 px wide, scrolling.
QWidget *pageOf(const QList<QWidget *> &sections) {
	auto *scroll = new QScrollArea;
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setObjectName("settingsPage");
	auto *content = new QWidget;
	content->setObjectName("settingsPageContent");
	auto *across = new QHBoxLayout(content);
	across->setContentsMargins(24, 24, 24, 24);
	auto *column = new QVBoxLayout;
	column->setSpacing(28);
	for (QWidget *section : sections) column->addWidget(section);
	column->addStretch();
	auto *holder = new QWidget;
	holder->setMaximumWidth(672);
	holder->setLayout(column);
	across->addWidget(holder, 1);
	across->addStretch(0);
	scroll->setWidget(content);
	return scroll;
}

// A section in the column at the left.
class NavItem : public QAbstractButton {
public:
	NavItem(const QString &glyphName, const QString &title) : m_glyph(glyphName) {
		setText(title);
		setCheckable(true);
		setAutoExclusive(true);
		setFixedHeight(32);
		setCursor(Qt::PointingHandCursor);
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const bool black = window()->property("aboutPage").toBool();
		const QColor ink = black ? QColor(Qt::white) : Color::sidebarInk;
		const QColor dull = black ? QColor(255, 255, 255, 153) : Color::sidebarInkDull;
		if (isChecked() || underMouse()) {
			QColor fill = black ? QColor(255, 255, 255, isChecked() ? 51 : 26) : (isChecked() ? Color::sidebarSelected : Color::sidebarBox);
			painter.setPen(Qt::NoPen);
			painter.setBrush(fill);
			painter.drawRoundedRect(QRectF(rect()), 8, 8);
		}
		const QColor tone = isChecked() || underMouse() ? ink : dull;
		painter.setOpacity(0.6);
		glyph(m_glyph, tone, "bold").paint(&painter, QRect(8, (height() - 16) / 2, 16, 16));
		painter.setOpacity(1);
		QFont font = this->font();
		font.setPixelSize(13);
		painter.setFont(font);
		painter.setPen(tone);
		painter.drawText(rect().adjusted(30, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, text());
	}
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }

private:
	QString m_glyph;
};

// A theme to pick: a small picture of a window in its colours.
class ThemeTile : public QAbstractButton {
public:
	ThemeTile(const QString &title, QColor surface, QColor lines) : m_surface(surface), m_lines(lines) {
		setText(title);
		setCheckable(true);
		setAutoExclusive(true);
		setFixedSize(150, 104);
		setCursor(Qt::PointingHandCursor);
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const QRectF tile(1, 1, width() - 2, 78);
		painter.setPen(QPen(isChecked() ? Color::accent : (underMouse() ? Color::inkFaint : Color::appLine), 2));
		painter.setBrush(m_surface);
		painter.drawRoundedRect(tile, 8, 8);
		painter.setPen(Qt::NoPen);
		painter.setBrush(m_lines);
		painter.drawRoundedRect(QRectF(12, 12, 72, 4), 2, 2);
		QColor second = m_lines;
		second.setAlphaF(second.alphaF() * 0.6);
		painter.setBrush(second);
		painter.drawRoundedRect(QRectF(12, 22, 48, 4), 2, 2);
		QFont font = this->font();
		font.setPixelSize(12);
		font.setWeight(isChecked() ? QFont::DemiBold : QFont::Normal);
		painter.setFont(font);
		painter.setPen(isChecked() ? Color::ink : Color::inkDull);
		painter.drawText(QRect(0, 84, width(), 18), Qt::AlignCenter, text());
	}
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }

private:
	QColor m_surface;
	QColor m_lines;
};

// PrivateDrive's icon, drawn from its SVG at any size.
class AppIcon : public QWidget {
public:
	AppIcon() { setFixedSize(176, 176); }

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		QSvgRenderer(QStringLiteral(":/PrivateDriveIcon.svg")).render(&painter, QRectF(rect()));
	}
};

} // namespace

Switch::Switch(const QString &setting, QWidget *parent) : QAbstractButton(parent) {
	setText(setting);
	setCheckable(true);
	setFixedSize(34, 20);
	setCursor(Qt::PointingHandCursor);
	setToolTip(setting);
}

void Switch::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF track = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	painter.setPen(Qt::NoPen);
	QColor fill = isChecked() ? Color::accent : Color::appLine;
	if (!isEnabled()) fill.setAlphaF(0.5);
	painter.setBrush(fill);
	painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);
	const qreal knob = height() - 6;
	const qreal x = isChecked() ? width() - knob - 3 : 3;
	painter.setBrush(Qt::white);
	painter.drawEllipse(QRectF(x, 3, knob, knob));
}

SettingsWindow::SettingsWindow(const SettingsHooks &hooks) : QWidget(nullptr, Qt::Window), m_hooks(hooks) {
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(tr("Settings"));
	setObjectName("settingsWindow");
	resize(900, 700);
	setMinimumSize(600, 400);
	build();
	connect(&notifier(), &Notifier::changed, this, [this] {
		// Pages are rebuilt in the new colours.
		const QString shown = page();
		for (const auto &[id, button] : std::as_const(m_nav)) button->update();
		update();
		showPage(shown);
	});
}

void SettingsWindow::show(QWidget *owner, const SettingsHooks &hooks, const QString &page) {
	if (!g_window) {
		g_window = new SettingsWindow(hooks);
		if (owner) {
			const QRect area = owner->window()->geometry();
			g_window->move(area.center() - QPoint(450, 350));
		}
		g_window->QWidget::show();
#if defined(Q_OS_MACOS)
		configureNativeWindow(g_window);
#endif
	}
	g_window->showPage(page);
	g_window->raise();
	g_window->activateWindow();
}

SettingsWindow *SettingsWindow::open() { return g_window && g_window->isVisible() ? g_window.data() : nullptr; }

void SettingsWindow::build() {
	auto *across = new QHBoxLayout(this);
	across->setContentsMargins(0, 0, 0, 0);
	across->setSpacing(0);

	m_navColumn = new QWidget;
	m_navColumn->setFixedWidth(192);
	auto *nav = new QVBoxLayout(m_navColumn);
	nav->setContentsMargins(10, 52, 10, 10);
	nav->setSpacing(4);
	auto *heading = new QLabel(tr("Settings"));
	heading->setObjectName("settingsHeading");
	heading->setContentsMargins(4, 0, 0, 12);
	nav->addWidget(heading);
	const QList<std::tuple<QString, QString, QString>> sections = {
		{"general", "gear", tr("General")},
		{"appearance", "palette", tr("Appearance")},
		{"privacy", "shield-check", tr("Privacy")},
		{"about", "info", tr("About")},
	};
	for (const auto &[id, icon, title] : sections) {
		auto *item = new NavItem(icon, title);
		nav->addWidget(item);
		m_nav.append({id, item});
		connect(item, &QAbstractButton::clicked, this, [this, id] { showPage(id); });
	}
	nav->addStretch();
	auto *version = new QLabel(QStringLiteral("v%1").arg(QStringLiteral(PD_VERSION)));
	version->setObjectName("settingsVersion");
	version->setContentsMargins(4, 8, 0, 0);
	nav->addWidget(version);
	across->addWidget(m_navColumn);

	m_pages = new QStackedWidget;
	across->addWidget(m_pages, 1);
}

void SettingsWindow::showPage(const QString &id) {
	// Built afresh each time: what it shows is always current.
	while (m_pages->count() > 0) {
		QWidget *old = m_pages->widget(0);
		m_pages->removeWidget(old);
		old->deleteLater();
	}
	QWidget *shown = id == "appearance" ? appearance() : id == "privacy" ? privacy() : id == "about" ? about() : general();
	shown->setProperty("pageId", id == "appearance" || id == "privacy" || id == "about" ? id : QStringLiteral("general"));
	m_pages->addWidget(shown);
	for (const auto &[each, button] : std::as_const(m_nav)) button->setChecked(each == shown->property("pageId").toString());
	setProperty("aboutPage", id == "about");
	// The heading and version follow the page's ground (black for About).
	for (QLabel *label : m_navColumn->findChildren<QLabel *>())
		label->setStyleSheet(id == "about" ? QStringLiteral("color: white;") : QString());
	update();
	for (const auto &[each, button] : std::as_const(m_nav)) button->update();
}

QString SettingsWindow::page() const {
	return m_pages->count() > 0 ? m_pages->widget(0)->property("pageId").toString() : QString();
}

QWidget *SettingsWindow::general() {
	auto *hidden = new Switch(tr("Show Hidden Files"));
	hidden->setChecked(m_hooks.showHidden());
	connect(hidden, &QAbstractButton::toggled, this, [this](bool on) { m_hooks.setShowHidden(on); });
	auto *folders = new Switch(tr("Keep Folders on Top"));
	folders->setChecked(m_hooks.foldersFirst());
	connect(folders, &QAbstractButton::toggled, this, [this](bool on) { m_hooks.setFoldersFirst(on); });
	return pageOf({
		section(tr("Files"), tr("How folders list what's in them."),
				{row(tr("Show Hidden Files"), tr("Files whose names begin with a dot, and others the system hides."), hidden),
				 row(tr("Keep Folders on Top"), tr("Folders first, then files, in each sort order."), folders)}),
		note(tr("Settings last until PrivateDrive quits: nothing about how you use it is saved to disk.")),
	});
}

QWidget *SettingsWindow::appearance() {
	auto *tiles = new QWidget;
	auto *grid = new QHBoxLayout(tiles);
	grid->setContentsMargins(16, 16, 16, 16);
	grid->setSpacing(14);
	const QList<std::tuple<Appearance, QString, QColor, QColor>> themes = {
		{Appearance::System, tr("System"), Color::app, Color::inkFaint},
		{Appearance::Light, tr("Light"), QColor(Qt::white), QColor(0xc8, 0xc9, 0xd0)},
		{Appearance::Dark, tr("Dark"), QColor::fromHsl(235, 38, 33), QColor(0x55, 0x56, 0x66)},
	};
	for (const auto &[choice, title, surface, lines] : themes) {
		auto *tile = new ThemeTile(title, surface, lines);
		tile->setChecked(Theme::appearance() == choice);
		connect(tile, &QAbstractButton::clicked, this, [choice] { setAppearance(choice); });
		grid->addWidget(tile);
	}
	grid->addStretch();
	auto *card = new QWidget;
	auto *holder = new QVBoxLayout(card);
	holder->setContentsMargins(0, 0, 0, 0);
	holder->addWidget(tiles);
	return pageOf({
		section(tr("Theme"), tr("Match PrivateDrive to your system theme or pick a fixed look."), {card}),
	});
}

QWidget *SettingsWindow::privacy() {
	QList<QWidget *> capture;
	if (Privacy::canHideFromCapture()) {
		auto *hide = new Switch(tr("Hide from Screenshots and Screen Recording"));
		hide->setChecked(Privacy::hiddenFromCapture());
		connect(hide, &QAbstractButton::toggled, this, [](bool on) { Privacy::setHiddenFromCapture(on); });
		capture << row(tr("Hide from Screenshots and Screen Recording"),
					   tr("PrivateDrive's windows are left out of screenshots, recordings and screen sharing. Turn off "
						  "to share PrivateDrive on purpose; it's on again when PrivateDrive starts."),
					   hide);
	} else {
		const Privacy::CaptureStatus status = Privacy::captureStatus();
		QLabel *state = text(status.protectedNow ? tr("Protected") : tr("Not protected"),
							 status.protectedNow ? "goodNote" : "warningNote");
		capture << row(status.protectedNow ? tr("Screenshots: protected by this session") : tr("Screenshots: not protected here"),
					   status.detail + " " +
						   tr("Linux has no way for an app to hide its windows from capture; covering them while in the "
							  "background, below, works everywhere."),
					   state);
	}
	auto *cover = new Switch(tr("Hide When PrivateDrive Isn't in Front"));
	cover->setChecked(Privacy::coverWhenInactive());
	connect(cover, &QAbstractButton::toggled, this, [](bool on) { Privacy::setCoverWhenInactive(on); });
	capture << row(tr("Hide When PrivateDrive Isn't in Front"),
				   tr("While you're in another app, PrivateDrive's windows show a plain panel instead of your files, so a "
					  "screenshot taken meanwhile shows nothing of them. Click a window to see it again. Off when "
					  "PrivateDrive starts."),
				   cover);
	auto *reading = new Switch(tr("Hide from Accessibility Apps"));
	reading->setChecked(Privacy::hiddenFromAccessibility());
	connect(reading, &QAbstractButton::toggled, this, [](bool on) { Privacy::setHiddenFromAccessibility(on); });
	capture << row(tr("Hide from Accessibility Apps"),
				   tr("Apps with accessibility access, some AI assistants among them, can read the text in PrivateDrive's "
					  "windows without a screenshot. This hides it from them, and from screen readers such as VoiceOver "
					  "too. On when PrivateDrive starts, unless a screen reader is running then."),
				   reading);

	auto info = [](const QString &glyphName, const QColor &tone) {
		auto *mark = new QLabel;
		mark->setPixmap(glyph(glyphName, tone, "fill").pixmap(18, 18));
		return mark;
	};
	return pageOf({
		section(tr("Screen Capture"),
				tr("AI assistants and other apps often take screenshots of the whole screen, or read what's in windows."),
				capture),
		section(tr("What's Encrypted"), tr("Where your files are stored encrypted, and where they're seen decrypted."),
				{row(tr("Encrypted drives"),
					 tr("Encrypted on %1 before anything is stored (rclone crypt: XSalsa20-Poly1305 for contents, "
						"AES-256 for names). The storage sees only encrypted names and contents, sizes and dates. The "
						"key or passphrase is never stored: you enter it each time.")
						 .arg(Platform::thisComputerInText()),
					 info("lock-key", Color::accent)),
				 row(tr("Open drives and containers"),
					 tr("Decrypted only inside PrivateDrive, in its memory, and served to it alone over a private socket "
						"that needs a password only PrivateDrive's processes hold. Mounting a drive for other apps is "
						"the one exception, and asks first."),
					 info("lock-key-open", Color::accent)),
				 row(tr("Drives that aren't encrypted"),
					 tr("Another computer's files, a share or a bucket, added as they are: PrivateDrive encrypts "
						"nothing there. They're read over the connection into its memory only; anyone with access "
						"to that storage can read them."),
					 info("lock-key-open", Color::warning)),
				 row(Platform::thisComputer(),
					 tr("Folders on %1 are shown as they are: PrivateDrive doesn't encrypt them. Files copied out "
						"of an encrypted drive are stored here decrypted; PrivateDrive asks first.")
						 .arg(Platform::thisComputerInText()),
					 info("lock-key-open", Color::danger)),
				 row(tr("What PrivateDrive keeps"),
					 tr("Nothing about what you browse: listings, thumbnails and previews stay in memory and are gone "
						"when PrivateDrive quits. It sends nothing anywhere and opens no network port."),
					 info("shield-check", Color::success))}),
	});
}

namespace {
// A label at a pixel size set on its font: its height for its width is then
// measured in that size (a style sheet's size comes too late for that).
void sized(QLabel *label, int pixels, QFont::Weight weight = QFont::Normal) {
	label->setStyleSheet(QStringLiteral("font-size: %1px; font-weight: %2;").arg(pixels).arg(int(weight)));
	label->ensurePolished();
	if (!label->wordWrap()) return;
	// As tall as its lines at its width.
	const int width = label->maximumWidth() < QWIDGETSIZE_MAX ? label->maximumWidth() : 440;
	const QRect needed = label->fontMetrics().boundingRect(QRect(0, 0, width, 2000), Qt::TextWordWrap | Qt::AlignCenter,
														   label->text());
	label->setFixedHeight(needed.height() + 6);
}
} // namespace

void SettingsWindow::showDiagnostics() {
	auto *window = new QWidget(this, Qt::Window);
	window->setAttribute(Qt::WA_DeleteOnClose);
	window->setObjectName("diagnostics");
	window->setWindowTitle(tr("Diagnostics"));
	window->resize(760, 460);
	auto *column = new QVBoxLayout(window);
	auto *note = new QLabel(tr("The background service's recent warnings and errors, newest last. They're kept in its "
							   "memory only, and go when PrivateDrive quits. They may name files and folders."));
	note->setWordWrap(true);
	column->addWidget(note);
	auto *text = new QPlainTextEdit;
	text->setObjectName("diagnosticsText");
	text->setReadOnly(true);
	text->setLineWrapMode(QPlainTextEdit::NoWrap);
	text->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
	text->setPlainText(tr("Reading…"));
	column->addWidget(text, 1);
	auto *buttons = new QHBoxLayout;
	buttons->addStretch();
	// Copied only when asked: the system clipboard is never touched otherwise.
	auto *copy = new RaisedButton(QIcon(), tr("Copy"));
	connect(copy, &QAbstractButton::clicked, window, [text] { QGuiApplication::clipboard()->setText(text->toPlainText()); });
	auto *close = new RaisedButton(QIcon(), tr("Close"));
	connect(close, &QAbstractButton::clicked, window, &QWidget::close);
	buttons->addWidget(copy);
	buttons->addWidget(close);
	column->addLayout(buttons);
	window->show();
	if (!m_hooks.diagnostics) return text->setPlainText(tr("Not available."));
	QPointer<QPlainTextEdit> shown(text);
	m_hooks.diagnostics([shown](const QStringList &lines, const QString &error) {
		if (!shown) return;
		if (!error.isEmpty()) return shown->setPlainText(tr("They couldn't be read: %1").arg(error));
		shown->setPlainText(lines.isEmpty() ? tr("No warnings or errors since PrivateDrive started.") : lines.join('\n'));
		shown->moveCursor(QTextCursor::End);
	});
}

QWidget *SettingsWindow::about() {
	auto *page = new QWidget;
	page->setObjectName("aboutPage");
	auto *column = new QVBoxLayout(page);
	column->setContentsMargins(40, 40, 40, 40);
	column->setSpacing(0);
	column->addStretch();
	auto *icon = new AppIcon;
	column->addWidget(icon, 0, Qt::AlignHCenter);
	column->addSpacing(24);
	auto *name = new QLabel(QStringLiteral("PrivateDrive"));
	name->setObjectName("aboutName");
	name->setAlignment(Qt::AlignCenter);
	sized(name, 24, QFont::Bold);
	column->addWidget(name);
	column->addSpacing(6);
	auto *tagline = new QLabel(tr("A private file explorer."));
	tagline->setObjectName("aboutTagline");
	tagline->setAlignment(Qt::AlignCenter);
	sized(tagline, 13);
	column->addWidget(tagline);
	column->addSpacing(22);
	auto *manifesto = new QLabel(tr("Your files, seen by you alone. Nothing about what you browse is written to disk or "
									"sent anywhere, and encrypted drives, VeraCrypt containers and LUKS disks open "
									"inside PrivateDrive without being mounted for other programs."));
	manifesto->setObjectName("aboutText");
	manifesto->setAlignment(Qt::AlignCenter);
	manifesto->setWordWrap(true);
	manifesto->setFixedWidth(440);
	sized(manifesto, 13);
	column->addWidget(manifesto, 0, Qt::AlignHCenter);
	column->addSpacing(26);
	auto *links = new QHBoxLayout;
	links->addStretch();
	for (const auto &[title, url] : {std::pair{tr("GitHub"), QStringLiteral("https://github.com/jdmc43/privatedrive-qt")},
									 std::pair{tr("Privacy"), QStringLiteral("https://github.com/jdmc43/privatedrive-qt/blob/main/PRIVACY.md")}}) {
		auto *link = new RaisedButton(QIcon(), title);
		link->setToolTip(tr("Opens %1 in your browser").arg(url));
		connect(link, &QAbstractButton::clicked, this, [url] { QDesktopServices::openUrl(QUrl(url)); });
		links->addWidget(link);
	}
	// What went wrong lately, kept in memory only (no log file): shown when
	// asked, to look into a problem.
	auto *diagnostics = new RaisedButton(QIcon(), tr("Diagnostics"));
	diagnostics->setToolTip(tr("The background service's recent warnings and errors, kept in memory only"));
	connect(diagnostics, &QAbstractButton::clicked, this, [this] { showDiagnostics(); });
	links->addWidget(diagnostics);
	links->addStretch();
	column->addLayout(links);
	column->addSpacing(26);
	auto *credits = new QLabel(tr("Version %1. Based on Spacedrive (Apache License 2.0). Made with Qt %2, used under the "
								  "GNU Lesser General Public License v3.")
								   .arg(QStringLiteral(PD_VERSION), QString::fromLatin1(qVersion())));
	credits->setObjectName("aboutCredits");
	credits->setAlignment(Qt::AlignCenter);
	credits->setWordWrap(true);
	credits->setFixedWidth(440);
	sized(credits, 11);
	column->addWidget(credits, 0, Qt::AlignHCenter);
	column->addStretch();
	return page;
}

void SettingsWindow::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	const bool black = property("aboutPage").toBool();
	painter.fillRect(rect(), black ? QColor(Qt::black) : Color::app);
	const QRect nav(0, 0, m_navColumn->width(), height());
	painter.fillRect(nav, black ? QColor(Qt::black) : Color::sidebar);
	painter.fillRect(QRect(nav.right(), 0, 1, height()), black ? QColor(Qt::black) : Color::appLine);
}

void SettingsWindow::keyPressEvent(QKeyEvent *event) {
	if (event->key() == Qt::Key_Escape || event->matches(QKeySequence::Close)) {
		close();
		return;
	}
	QWidget::keyPressEvent(event);
}
