#include "Theme.h"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QIconEngine>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmapCache>
#include <QGuiApplication>
#include <QStyleFactory>
#include <QStyleHints>
#include <QStyleOption>
#include <QSvgRenderer>

using namespace Theme;

namespace {

bool g_dark = true;

void useScheme(bool dark) {
	g_dark = dark;
	using namespace Color;
	accent = QColor(0x2499ff);
	accentDeep = QColor(0x0080f0);
	if (dark) {
		accentFaint = QColor(0x47a9ff);
		ink = QColor(0xe3e5f2); inkDull = QColor(0xabacba); inkFaint = QColor(0x818398);
		app = QColor(0x1c1d26); appBox = QColor(0x272835); appDarkBox = QColor(0x21212c); appLine = QColor(0x323343);
		appHover = QColor(0x292a38); appSelected = QColor(0x343646); appDivider = QColor(0x0b0b0f);
		sidebar = QColor(0x0f1015); sidebarBox = QColor(0x23242f); sidebarInk = QColor(0xe8e8ee);
		sidebarInkDull = QColor(0xabacba); sidebarInkFaint = QColor(0x818398); sidebarSelected = QColor(0x343646);
		menu = QColor(0x16161d); scrollbar = QColor(0x33354c);
		danger = QColor::fromHslF(0, 0.84, 0.60); // status_error
		warning = QColor::fromHslF(38 / 360.0, 0.92, 0.50); // status_warning
		success = QColor::fromHslF(142 / 360.0, 0.76, 0.36); // status_success
	} else {
		accentFaint = QColor(0x57b0ff);
		ink = QColor(0x3d3d43); inkDull = QColor(0x61626b); inkFaint = QColor(0x94959e);
		app = QColor(0xffffff); appBox = QColor(0xfafafa); appDarkBox = QColor(0xf7f7f8); appLine = QColor(0xe4e4e7);
		appHover = QColor(0xf3f3f5); appSelected = QColor(0xececee); appDivider = QColor(0xc9cacf);
		sidebar = QColor(0xf4f4f5); sidebarBox = QColor(0xffffff); sidebarInk = QColor(0x3d3d43);
		sidebarInkDull = QColor(0x55565e); sidebarInkFaint = QColor(0x6d6e78); sidebarSelected = QColor(0xc7c8d1);
		menu = QColor(0xfafafa); scrollbar = QColor(0xbcbdc2);
		danger = QColor::fromHslF(0, 0.84, 0.60);
		warning = QColor::fromHslF(38 / 360.0, 0.92, 0.50);
		success = QColor::fromHslF(142 / 360.0, 0.76, 0.36);
	}
}

QString hex(const QColor &color) { return color.name(QColor::HexRgb); }

QString styleSheet() {
	QString qss = QStringLiteral(R"(
		* { font-size: 13px; }
		QToolTip { background: %menu; color: %ink; border: 1px solid %line; padding: 4px 6px; border-radius: 6px; }
		QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
		QScrollBar::handle:vertical { background: %scroll; border-radius: 3px; min-height: 30px; }
		QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
		QScrollBar::handle:horizontal { background: %scroll; border-radius: 3px; min-width: 30px; }
		QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page { background: none; border: none; width: 0; height: 0; }
		QTreeView, QListView { background: %app; border: none; color: %ink; outline: 0;
			selection-background-color: transparent; selection-color: white; }
		QTreeView::item, QListView::item { border: none; }
		QTreeView::item:selected, QListView::item:selected { background: transparent; }
		QHeaderView { background: transparent; border: none; }
		QHeaderView::section {
			color: %inkFaint; font-size: 12px; font-weight: 600; padding: 0 8px; height: 32px;
			border: none; border-bottom: 1px solid %line; border-right: 1px solid %headRule;
			background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %headTop, stop:1 %headBottom);
		}
		QHeaderView::section:first { padding-left: 24px; }
		QHeaderView::section:last { border-right: none; }
		QHeaderView::down-arrow, QHeaderView::up-arrow { width: 0; height: 0; }
		QLabel#caption { color: %inkFaint; font-size: 11px; }
		QLabel#emptyNote { color: %inkDull; }
		QLabel#inspectorName { color: %ink; font-size: 14px; font-weight: 600; }
		QLabel#inspectorKind { color: %inkDull; font-size: 12px; }
		QLabel#detailLabel { color: %inkDull; font-size: 12px; }
		QLabel#detailValue { color: %ink; font-size: 12px; }
		QMenu { background: %menu; color: %ink; border: 1px solid %line; border-radius: 8px; padding: 4px; }
		QMenu::item { padding: 5px 18px 5px 10px; border-radius: 5px; }
		QMenu::item:selected { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %faint, stop:1 %deep); color: white; }
		QLineEdit { background: %appBox; color: %ink; border: 1px solid %line; border-radius: 6px; padding: 5px 8px;
			selection-background-color: %accent; }
		QLineEdit:focus { border: 1px solid %accent; }
		QLabel#heading { color: %ink; font-weight: 600; }
		QLabel#sheetTitle { color: %ink; font-size: 14px; font-weight: 600; }
		QLabel#sheetMessage { color: %inkDull; font-size: 12px; }
		QLabel#sectionTitle { color: %inkDull; font-weight: 600; }
		QLabel#rowTitle { color: %ink; font-size: 12px; font-weight: 500; }
		QLabel#rowDetail { color: %inkDull; font-size: 11px; }
		QLabel#rowFailed { color: %danger; font-size: 11px; }
		QLabel#smallNote { color: %inkDull; font-size: 12px; }
		QLabel#storageNote { color: %inkDull; font-size: 11px; }
		QLabel#settingsHeading { color: %sidebarInkBright; font-size: 20px; font-weight: 600; }
		QLabel#settingsVersion { color: %sidebarInkDull; font-size: 12px; }
		QLabel#settingsTitle { color: %ink; font-size: 13px; font-weight: 600; }
		QLabel#settingsDescription { color: %inkFaint; font-size: 12px; }
		QLabel#settingLabel { color: %ink; font-size: 13px; }
		QLabel#settingDescription { color: %inkFaint; font-size: 11px; }
		QFrame#settingsCard { background: %appBox; border: 1px solid %line; border-radius: 12px; }
		QFrame#settingsCard QFrame#rule { background: %line; border: none; }
		QFrame#settingsCard QLabel, QFrame#settingsCard QWidget { background: transparent; border: none; }
		QFrame#formCard { background: %app; border: 1px solid %line; border-radius: 10px; }
		QFrame#formCard QWidget#qt_scrollarea_viewport { background: transparent; }
		QLabel#plainNote { background: %warningFaint; border: 1px solid %warningLine; border-radius: 10px;
			padding: 10px 12px; color: %ink; font-size: 12px; }
		QLabel#settingsNote { background: %appBox; border: 1px solid %line; border-radius: 10px; padding: 10px 12px;
			color: %inkFaint; font-size: 12px; }
		QScrollArea#settingsPage, QWidget#settingsPageContent { background: transparent; }
		QWidget#aboutPage { background: black; }
		QLabel#aboutName { color: white; }
		QLabel#aboutTagline { color: rgba(255, 255, 255, 153); }
		QLabel#aboutText { color: rgba(255, 255, 255, 178); }
		QLabel#aboutCredits { color: rgba(255, 255, 255, 102); }
		QLabel#goodNote { color: %success; font-size: 12px; font-weight: 500; }
		QLabel#warningNote { color: %warning; font-size: 12px; font-weight: 500; }
		QLabel#folderNote { color: %inkDull; font-size: 13px; }
		QFrame#rule { background: %line; }
		QFrame#panel { background: %appBox; border: 1px solid %line; border-radius: 8px; }
		QPlainTextEdit#previewText { background: %app; color: %ink; border: none; font-family: Menlo; font-size: 12px;
			padding: 16px 24px; }
		QPdfView#previewPdf { background: %darkBox; border: none; }
		QCheckBox { color: %ink; spacing: 8px; }
	)");
	return qss.replace("%headTop", dark() ? "#262734" : "#fbfbfc")
		.replace("%headBottom", dark() ? "#1f202a" : "#ececf0")
		.replace("%headRule", dark() ? "#2a2b39" : "#dcdce2")
		.replace("%menu", hex(Color::menu))
		.replace("%sidebarInkBright", hex(Color::sidebarInk))
		.replace("%sidebarInkDull", hex(Color::sidebarInkDull))
		.replace("%inkFaint", hex(Color::inkFaint))
		.replace("%inkDull", hex(Color::inkDull))
		.replace("%ink", hex(Color::ink))
		.replace("%line", hex(Color::appLine))
		.replace("%scroll", hex(Color::scrollbar))
		.replace("%appBox", hex(Color::appBox))
		.replace("%darkBox", hex(Color::appDarkBox))
		.replace("%danger", hex(Color::danger))
		.replace("%success", hex(Color::success))
		.replace("%warningFaint", QStringLiteral("rgba(%1, %2, %3, 28)").arg(Color::warning.red()).arg(Color::warning.green()).arg(Color::warning.blue()))
		.replace("%warningLine", QStringLiteral("rgba(%1, %2, %3, 110)").arg(Color::warning.red()).arg(Color::warning.green()).arg(Color::warning.blue()))
		.replace("%warning", hex(Color::warning))
		.replace("%app", hex(Color::app))
		.replace("%faint", hex(Color::accentFaint))
		.replace("%deep", hex(Color::accentDeep))
		.replace("%accent", hex(Color::accent));
}

} // namespace

bool Theme::dark() { return g_dark; }

Notifier &Theme::notifier() {
	static Notifier notifier;
	return notifier;
}

namespace {

void applyScheme(QApplication &app, bool dark) {
	useScheme(dark);
	QPalette palette;
	palette.setColor(QPalette::Window, Color::sidebar);
	palette.setColor(QPalette::WindowText, Color::ink);
	palette.setColor(QPalette::Base, Color::app);
	palette.setColor(QPalette::AlternateBase, Color::appDarkBox);
	palette.setColor(QPalette::Text, Color::ink);
	palette.setColor(QPalette::PlaceholderText, Color::inkFaint);
	palette.setColor(QPalette::Button, Color::appBox);
	palette.setColor(QPalette::ButtonText, Color::ink);
	palette.setColor(QPalette::Highlight, Color::accent);
	palette.setColor(QPalette::HighlightedText, Qt::white);
	palette.setColor(QPalette::ToolTipBase, Color::menu);
	palette.setColor(QPalette::ToolTipText, Color::ink);
	palette.setColor(QPalette::Mid, Color::appLine);
	palette.setColor(QPalette::Disabled, QPalette::Text, Color::inkFaint);
	palette.setColor(QPalette::Disabled, QPalette::ButtonText, Color::inkFaint);
	app.setPalette(palette);
	app.setStyleSheet(styleSheet());
	emit Theme::notifier().changed();
}

Theme::Appearance g_appearance = Theme::Appearance::System;

bool systemIsDark() {
	if (g_appearance != Theme::Appearance::System) return g_appearance == Theme::Appearance::Dark;
	const QString chosen = qEnvironmentVariable("PRIVATEDRIVE_QT_THEME");
	if (chosen == "light") return false;
	if (chosen == "dark") return true;
	return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
}

} // namespace

void Theme::setAppearance(Appearance appearance) {
	g_appearance = appearance;
	if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance()); app && systemIsDark() != dark())
		applyScheme(*app, systemIsDark());
}

Theme::Appearance Theme::appearance() { return g_appearance; }

void Theme::apply(QApplication &app) {
	app.setStyle(QStyleFactory::create("Fusion"));
	applyScheme(app, systemIsDark());
	QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &app,
					 [&app] { if (systemIsDark() != dark()) applyScheme(app, systemIsDark()); });
}

QIcon Theme::glyph(const QString &name, const QColor &color, const QString &weight) {
	static QHash<QString, QIcon> cache;
	const QString key = weight + '/' + name + '/' + color.name(QColor::HexArgb);
	if (auto found = cache.constFind(key); found != cache.constEnd()) return *found;
	QFile file(QStringLiteral(":/phosphor/%1/%2.svg").arg(weight, name));
	// Not every glyph exists in every weight: fall back to regular.
	if (!file.exists()) file.setFileName(QStringLiteral(":/phosphor/regular/%1.svg").arg(name));
	if (!file.open(QIODevice::ReadOnly)) return {};
	// The glyphs draw in currentColor: give them the color first.
	QByteArray svg = file.readAll();
	svg.replace("currentColor", color.name(QColor::HexRgb).toLatin1());
	if (color.alpha() < 255) svg.replace("<svg ", QStringLiteral("<svg opacity=\"%1\" ").arg(color.alphaF()).toLatin1());
	QSvgRenderer renderer(svg);
	QIcon icon;
	for (int size : {16, 18, 20, 24, 32, 48}) {
		QPixmap pixmap(size * 2, size * 2);
		pixmap.fill(Qt::transparent);
		QPainter painter(&pixmap);
		renderer.render(&painter);
		painter.end();
		pixmap.setDevicePixelRatio(2);
		icon.addPixmap(pixmap);
	}
	cache.insert(key, icon);
	return icon;
}

// A kind's icon, drawn at the size asked for and kept at that size alone
// (in Qt's pixmap cache, which has a limit): its picture is 384 pixels
// across, over half a megabyte for each kind kept whole.
namespace {
class KindIcon : public QIconEngine {
public:
	explicit KindIcon(const QString &file) : m_file(file) {}
	QIconEngine *clone() const override { return new KindIcon(m_file); }
	bool isNull() override { return false; }
	QString key() const override { return QStringLiteral("KindIcon"); }
	QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override {
		const int side = std::min({size.width(), size.height(), 384});
		return {side, side};
	}
	QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
		const QSize at = actualSize(size, mode, state);
		if (at.isEmpty()) return {};
		const QString key = QStringLiteral("kind:%1:%2:%3").arg(m_file).arg(at.width()).arg(int(mode));
		QPixmap found;
		if (QPixmapCache::find(key, &found)) return found;
		const QImage whole(m_file);
		found = QPixmap::fromImage(whole.scaled(at, Qt::KeepAspectRatio, Qt::SmoothTransformation));
		if (mode == QIcon::Disabled || mode == QIcon::Selected) {
			QStyleOption option;
			option.palette = QGuiApplication::palette();
			found = QApplication::style()->generatedIconPixmap(mode, found, &option);
		}
		QPixmapCache::insert(key, found);
		return found;
	}
	void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override {
		const qreal ratio = painter->device()->devicePixelRatio();
		const QSize drawn = actualSize(rect.size(), mode, state);
		QRect place(QPoint(), drawn);
		place.moveCenter(rect.center());
		painter->drawPixmap(place, pixmap(drawn * ratio, mode, state));
	}

private:
	QString m_file;
};
} // namespace

QIcon Theme::kind(const QString &name) {
	static QHash<QString, QIcon> cache;
	if (auto found = cache.constFind(name); found != cache.constEnd()) return *found;
	QString file = QStringLiteral(":/kinds/%1.webp").arg(name);
	if (!QFile::exists(file)) file = QStringLiteral(":/kinds/Document.webp");
	const QIcon icon(new KindIcon(file));
	cache.insert(name, icon);
	return icon;
}

void Theme::paintSelection(QPainter &painter, const QRectF &rect, qreal radius) {
	painter.save();
	painter.setRenderHint(QPainter::Antialiasing);
	QLinearGradient fill(rect.topLeft(), rect.bottomLeft());
	fill.setColorAt(0, Color::accentFaint);
	fill.setColorAt(1, Color::accentDeep);
	painter.setPen(QPen(QColor(0x00, 0x5f, 0xb8), 1));
	painter.setBrush(fill);
	painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
	painter.setPen(QPen(QColor(255, 255, 255, 70), 1));
	painter.drawLine(QPointF(rect.left() + radius, rect.top() + 1.5), QPointF(rect.right() - radius, rect.top() + 1.5));
	painter.restore();
}

void Theme::paintRaised(QPainter &painter, const QRectF &rect, qreal radius, bool hovered, bool pressed) {
	painter.save();
	painter.setRenderHint(QPainter::Antialiasing);
	QLinearGradient fill(rect.topLeft(), rect.bottomLeft());
	QColor top, bottom, rim, highlight;
	if (dark()) {
		top = pressed ? QColor(0x1d1e28) : hovered ? QColor(0x36384a) : QColor(0x2f3040);
		bottom = pressed ? QColor(0x262734) : hovered ? QColor(0x292a39) : QColor(0x22232e);
		rim = QColor(0x0b0b10);
		highlight = QColor(255, 255, 255, 22);
	} else {
		// Brushed white, as light controls were.
		top = pressed ? QColor(0xd9dae0) : hovered ? QColor(0xffffff) : QColor(0xfdfdfe);
		bottom = pressed ? QColor(0xe8e9ee) : hovered ? QColor(0xeeeef2) : QColor(0xe6e7ec);
		rim = QColor(0xb4b5bf);
		highlight = QColor(255, 255, 255, 230);
	}
	fill.setColorAt(0, top);
	fill.setColorAt(1, bottom);
	painter.setPen(QPen(rim, 1));
	painter.setBrush(fill);
	painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
	if (!pressed) {
		painter.setPen(QPen(highlight, 1));
		painter.drawLine(QPointF(rect.left() + radius * 0.8, rect.top() + 1.5), QPointF(rect.right() - radius * 0.8, rect.top() + 1.5));
	}
	painter.restore();
}

void Theme::paintEmbossed(QPainter &painter, const QRectF &rect, int flags, const QString &text, const QColor &color) {
	painter.save();
	// Dark ground: a shadow under the letters; light ground: a white edge.
	painter.setPen(dark() ? QColor(0, 0, 0, 200) : QColor(255, 255, 255, 220));
	painter.drawText(rect.translated(0, 1), flags, text);
	painter.setPen(color);
	painter.drawText(rect, flags, text);
	painter.restore();
}
