#pragma once

#include <QColor>
#include <QIcon>
#include <QObject>
#include <QString>

class QApplication;
class QPainter;
class QRectF;

// The Tauri app's design tokens (dark theme, @spacedrive/tokens), drawn in
// an early-2010s manner: gradient fills with a light top edge, glossy
// selection, embossed captions.
namespace Theme {

namespace Color {
// Set by apply() for the scheme in use; painting reads them each time.
inline QColor accent, accentFaint, accentDeep, ink, inkDull, inkFaint, app, appBox, appDarkBox, appLine, appHover,
	appSelected, appDivider, sidebar, sidebarBox, sidebarInk, sidebarInkDull, sidebarInkFaint, sidebarSelected, menu,
	scrollbar, danger, warning, success;
} // namespace Color

// Whether the dark scheme is in use.
bool dark();

// Tells widgets the scheme changed, so they take new icons.
class Notifier : public QObject {
	Q_OBJECT
signals:
	void changed();
};
Notifier &notifier();

// Follow the system's light or dark appearance (or PRIVATEDRIVE_QT_THEME).
void apply(QApplication &app);

// The appearance chosen in Settings, for this session.
enum class Appearance { System, Light, Dark };
void setAppearance(Appearance appearance);
Appearance appearance();

// A Phosphor glyph (weight regular, bold or fill), tinted.
QIcon glyph(const QString &name, const QColor &color, const QString &weight = QStringLiteral("regular"));
// A Spacedrive file-kind icon (Folder, Image, Drive-GoogleDrive…).
QIcon kind(const QString &name);

// The glossy selection: a vertical accent gradient, a darker rim, a light
// line along the top.
void paintSelection(QPainter &painter, const QRectF &rect, qreal radius);
// A raised surface (buttons, pills): gradient, rim, top highlight.
void paintRaised(QPainter &painter, const QRectF &rect, qreal radius, bool hovered, bool pressed);
// Text with a one-pixel shadow under it, as captions were embossed.
void paintEmbossed(QPainter &painter, const QRectF &rect, int flags, const QString &text, const QColor &color);

} // namespace Theme
