#include "Widgets.h"

#include "FileModel.h"
#include "Theme.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>

using namespace Theme;

RaisedButton::RaisedButton(const QIcon &icon, const QString &text, QWidget *parent) : QAbstractButton(parent) {
	setIcon(icon);
	setText(text);
	setCursor(Qt::PointingHandCursor);
	setFocusPolicy(Qt::NoFocus);
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize RaisedButton::sizeHint() const {
	if (text().isEmpty()) return {32, 32};
	if (icon().isNull()) {
		QFont medium = font();
		medium.setWeight(QFont::DemiBold);
		return {QFontMetrics(medium).horizontalAdvance(text()) + 36, 30};
	}
	// Measured in the weight it's drawn in.
	QFont medium = font();
	medium.setWeight(QFont::Medium);
	const int textWidth = QFontMetrics(medium).horizontalAdvance(text()) + 2;
	return {14 + 16 + 8 + textWidth + (m_trailing.isNull() ? 14 : 8 + 12 + 12), 32};
}

void RaisedButton::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	const qreal radius = area.height() / 2;
	const bool glossy = isChecked() || m_primary;
	if (glossy) paintSelection(painter, area, m_primary ? 8 : radius);
	else paintRaised(painter, area, radius, underMouse() && isEnabled(), isDown());
	if (m_primary && isDown()) {
		painter.setPen(Qt::NoPen);
		painter.setBrush(QColor(0, 0, 0, 40));
		painter.drawRoundedRect(area, 8, 8);
	}
	painter.setOpacity(isEnabled() ? 1.0 : 0.4);
	const int iconSize = 16;
	if (m_badge > 0) {
		// A small count over the top-right edge.
		const QString count = QString::number(m_badge);
		const QRectF badge(width() - 15, -1, 16, 14);
		paintSelection(painter, badge, 7);
		QFont small = painter.font();
		small.setPixelSize(9);
		small.setBold(true);
		painter.setFont(small);
		painter.setPen(Qt::white);
		painter.drawText(badge, Qt::AlignCenter, count);
		painter.setFont(font());
	}
	if (text().isEmpty()) {
		icon().paint(&painter, QRect((width() - iconSize) / 2, (height() - iconSize) / 2, iconSize, iconSize));
		return;
	}
	if (icon().isNull()) {
		// A text button: centred, embossed, white on the default one.
		QFont medium = painter.font();
		medium.setWeight(QFont::DemiBold);
		painter.setFont(medium);
		if (m_primary || isChecked()) {
			QColor shadow = Color::accentDeep;
			shadow.setAlpha(200);
			painter.setPen(shadow);
			painter.drawText(rect().translated(0, -1), Qt::AlignCenter, text());
			painter.setPen(Qt::white);
		} else {
			painter.setPen(dark() ? QColor(0, 0, 0, 150) : QColor(255, 255, 255, 200));
			painter.drawText(rect().translated(0, dark() ? -1 : 1), Qt::AlignCenter, text());
			painter.setPen(isEnabled() ? Color::ink : Color::inkFaint);
		}
		painter.drawText(rect(), Qt::AlignCenter, text());
		return;
	}
	int x = 14;
	icon().paint(&painter, QRect(x, (height() - iconSize) / 2, iconSize, iconSize));
	x += iconSize + 8;
	QFont font = painter.font();
	font.setWeight(QFont::Medium);
	painter.setFont(font);
	const int trailingSpace = m_trailing.isNull() ? 14 : 8 + 12 + 12;
	const QRect textArea(x, 0, width() - x - trailingSpace, height());
	const QString shown = QFontMetrics(font).elidedText(text(), Qt::ElideRight, textArea.width());
	painter.setPen(dark() ? QColor(0, 0, 0, 160) : QColor(255, 255, 255, 230));
	painter.drawText(textArea.translated(0, dark() ? -1 : 1), Qt::AlignVCenter | Qt::AlignLeft, shown);
	painter.setPen(isChecked() ? QColor(Qt::white) : Color::ink);
	painter.drawText(textArea, Qt::AlignVCenter | Qt::AlignLeft, shown);
	if (!m_trailing.isNull()) m_trailing.paint(&painter, QRect(width() - 12 - 12, (height() - 12) / 2, 12, 12));
}

namespace {

// One half of the segmented control: it only takes clicks; the pair paints.
class SegmentButton : public QAbstractButton {
public:
	using QAbstractButton::QAbstractButton;
protected:
	void paintEvent(QPaintEvent *) override {}
	void enterEvent(QEnterEvent *) override { parentWidget()->update(); }
	void leaveEvent(QEvent *) override { parentWidget()->update(); }
};

} // namespace

SegmentedPair::SegmentedPair(const QIcon &left, const QIcon &right, QWidget *parent) : QWidget(parent) {
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	m_left = new SegmentButton(this);
	m_right = new SegmentButton(this);
	m_left->setIcon(left);
	m_right->setIcon(right);
	for (QAbstractButton *button : {m_left, m_right}) {
		button->setCursor(Qt::PointingHandCursor);
		button->setFocusPolicy(Qt::NoFocus);
		connect(button, &QAbstractButton::pressed, this, qOverload<>(&QWidget::update));
		connect(button, &QAbstractButton::released, this, qOverload<>(&QWidget::update));
	}
	m_left->setGeometry(0, 0, 36, 32);
	m_right->setGeometry(36, 0, 36, 32);
	setFixedSize(72, 32);
}

void SegmentedPair::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	paintRaised(painter, area, area.height() / 2, false, false);
	// The half under the pointer or pressed, lit or sunk.
	for (QAbstractButton *button : {m_left, m_right}) {
		if (!button->isEnabled() || !(button->underMouse() || button->isDown())) continue;
		painter.save();
		QPainterPath clip;
		clip.addRoundedRect(area, area.height() / 2, area.height() / 2);
		painter.setClipPath(clip);
		painter.fillRect(button->geometry(), button->isDown() ? QColor(0, 0, 0, dark() ? 70 : 30)
															 : dark() ? QColor(255, 255, 255, 14) : QColor(255, 255, 255, 120));
		painter.restore();
	}
	painter.setPen(dark() ? QColor(0x0b0b10) : QColor(0xb4b5bf));
	painter.drawLine(QPointF(36, 6), QPointF(36, 26));
	painter.setPen(dark() ? QColor(255, 255, 255, 18) : QColor(255, 255, 255, 230));
	painter.drawLine(QPointF(37, 6), QPointF(37, 26));
	for (QAbstractButton *button : {m_left, m_right}) {
		painter.setOpacity(button->isEnabled() ? 1.0 : 0.35);
		const QRect place = button->geometry();
		button->icon().paint(&painter, QRect(place.center().x() - 7, place.center().y() - 7, 15, 15));
	}
}

SidebarItem::SidebarItem(const QIcon &icon, const QString &title, const QString &target, QWidget *parent)
	: QAbstractButton(parent), m_target(target) {
	setIcon(icon);
	setText(title);
	setCheckable(true);
	setAutoExclusive(false);
	setCursor(Qt::PointingHandCursor);
	setFocusPolicy(Qt::NoFocus);
	setFixedHeight(32);
	setAcceptDrops(!target.isEmpty());
}

void SidebarItem::dragEnterEvent(QDragEnterEvent *event) {
	const QMimeData *data = event->mimeData();
	if (!data || data->formats().isEmpty()) return event->ignore();
	event->acceptProposedAction();
	m_dropping = true;
	update();
}

void SidebarItem::dragLeaveEvent(QDragLeaveEvent *) {
	m_dropping = false;
	update();
}

void SidebarItem::dropEvent(QDropEvent *event) {
	m_dropping = false;
	update();
	event->acceptProposedAction();
	emit dropped(event->mimeData());
}

void SidebarItem::setStatus(const QString &tooltip, bool dim) {
	setToolTip(tooltip);
	m_dim = dim;
	update();
}

void SidebarItem::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	if (isChecked() || m_dropping) {
		paintSelection(painter, area, 7);
	} else if (underMouse()) {
		painter.setPen(Qt::NoPen);
		painter.setBrush(dark() ? QColor(255, 255, 255, 12) : QColor(0, 0, 0, 12));
		painter.drawRoundedRect(area, 7, 7);
	}
	icon().paint(&painter, QRect(8, (height() - 18) / 2, 18, 18));
	const int markRoom = m_mark.isNull() ? 0 : 18;
	if (!m_mark.isNull()) {
		// On the selection, white like the title.
		QPixmap mark = m_mark.pixmap(QSize(12, 12), devicePixelRatio());
		if (isChecked() || m_dropping) {
			QPainter tint(&mark);
			tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
			tint.fillRect(mark.rect(), Qt::white);
		}
		painter.drawPixmap(QRect(width() - 8 - 12, (height() - 12) / 2, 12, 12), mark);
	}
	QFont font = painter.font();
	font.setWeight(QFont::Medium);
	painter.setFont(font);
	const QRect textArea(8 + 18 + 8, 0, width() - 8 - 18 - 8 - 8 - markRoom, height());
	const QString title = fontMetrics().elidedText(text(), Qt::ElideRight, textArea.width());
	if (isChecked() || m_dropping) {
		QColor shadow = Color::accentDeep;
		shadow.setAlpha(200);
		painter.setPen(shadow);
		painter.drawText(textArea.translated(0, -1), Qt::AlignVCenter | Qt::AlignLeft, title);
		painter.setPen(Qt::white);
		painter.drawText(textArea, Qt::AlignVCenter | Qt::AlignLeft, title);
	} else {
		paintEmbossed(painter, textArea, Qt::AlignVCenter | Qt::AlignLeft, title,
					  m_dim ? Color::sidebarInkFaint : Color::sidebarInkDull);
	}
}

SidebarHeading::SidebarHeading(const QString &title, QWidget *parent) : QWidget(parent), m_title(title.toUpper()) {
	setFixedHeight(24);
}

void SidebarHeading::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	QFont font = painter.font();
	font.setPixelSize(11);
	font.setWeight(QFont::DemiBold);
	font.setLetterSpacing(QFont::PercentageSpacing, 108);
	painter.setFont(font);
	paintEmbossed(painter, QRectF(rect()).adjusted(8, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, m_title, Color::sidebarInkFaint);
}
