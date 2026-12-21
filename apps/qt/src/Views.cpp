#include "Views.h"

#include "FileModel.h"
#include "Theme.h"

#include <QDragMoveEvent>
#include <QDropEvent>
#include <QHeaderView>
#include <QLineEdit>
#include <QTimer>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

using namespace Theme;

namespace {
constexpr int SidePadding = 16;
constexpr int CellPadding = 8;
} // namespace

ListView::ListView(QWidget *parent) : QTreeView(parent) {
	setRootIsDecorated(false);
	setItemsExpandable(false);
	setUniformRowHeights(true);
	setIndentation(0);
	setAllColumnsShowFocus(true);
	setSelectionBehavior(QAbstractItemView::SelectRows);
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	setMouseTracking(true);
	setSortingEnabled(true);
	setItemDelegate(new ListDelegate(this));
	// Names are edited in place only when asked (Return, Rename): a
	// double-click opens. What's typed (a name, a type-ahead) is private.
	setEditTriggers(QAbstractItemView::NoEditTriggers);
	setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
	header()->setStretchLastSection(false);
	header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	header()->setHighlightSections(false);
	header()->setFixedHeight(32);
	header()->setMinimumSectionSize(60);
	// Files drag out (to a folder here, the sidebar, or another app) and
	// drop in; the landing folder is ringed rather than marked with a line.
	setDragEnabled(true);
	setAcceptDrops(true);
	setDragDropMode(QAbstractItemView::DragDrop);
	setDefaultDropAction(Qt::MoveAction);
	setDropIndicatorShown(false);
}

namespace {

// The folder under a drag, if it's one a drop would go into.
QModelIndex folderAt(QAbstractItemView *view, const QPoint &at) {
	const QModelIndex index = view->indexAt(at);
	if (!index.isValid() || !(view->model()->flags(index) & Qt::ItemIsDropEnabled)) return {};
	return index.siblingAtColumn(0);
}

void ringDropTarget(QPainter *painter, const QRectF &band) {
	painter->save();
	painter->setRenderHint(QPainter::Antialiasing);
	painter->setPen(QPen(Color::accent, 2));
	QColor fill = Color::accent;
	fill.setAlpha(40);
	painter->setBrush(fill);
	painter->drawRoundedRect(band.adjusted(1, 1, -1, -1), 6, 6);
	painter->restore();
}

} // namespace

void ListView::dragMoveEvent(QDragMoveEvent *event) {
	QTreeView::dragMoveEvent(event);
	const QModelIndex target = folderAt(this, event->position().toPoint());
	if (target != m_dropTarget) {
		m_dropTarget = target;
		viewport()->update();
	}
}

void ListView::dragLeaveEvent(QDragLeaveEvent *event) {
	m_dropTarget = QModelIndex();
	viewport()->update();
	QTreeView::dragLeaveEvent(event);
}

void ListView::dropEvent(QDropEvent *event) {
	m_dropTarget = QModelIndex();
	viewport()->update();
	QTreeView::dropEvent(event);
}

void ListView::drawRow(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
	const QRectF band = QRectF(option.rect).adjusted(SidePadding - 8, 2, -(SidePadding - 8), -2);
	if (selectionModel() && selectionModel()->isSelected(index)) {
		paintSelection(*painter, band, 6);
	} else if (index.row() == m_hovered.row() && m_hovered.isValid()) {
		painter->save();
		painter->setRenderHint(QPainter::Antialiasing);
		painter->setPen(Qt::NoPen);
		painter->setBrush(Color::appHover);
		painter->drawRoundedRect(band, 6, 6);
		painter->restore();
	}
	if (m_dropTarget.isValid() && index.row() == m_dropTarget.row()) ringDropTarget(painter, band);
	QTreeView::drawRow(painter, option, index);
}

void ListView::mouseMoveEvent(QMouseEvent *event) {
	const QModelIndex at = indexAt(event->pos());
	if (at.row() != m_hovered.row()) {
		m_hovered = at;
		viewport()->update();
	}
	QTreeView::mouseMoveEvent(event);
}

void ListView::leaveEvent(QEvent *event) {
	m_hovered = QModelIndex();
	viewport()->update();
	QTreeView::leaveEvent(event);
}

void ListDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
	painter->save();
	const bool selected = option.state & QStyle::State_Selected;
	QRect area = option.rect;
	if (index.column() == FileModel::Name) {
		area.setLeft(area.left() + SidePadding + CellPadding);
		const QVariant decoration = index.data(Qt::DecorationRole);
		const QRect iconArea(area.left(), area.center().y() - 10, 20, 20);
		painter->setRenderHint(QPainter::SmoothPixmapTransform);
		if (decoration.canConvert<QPixmap>() && !decoration.value<QPixmap>().isNull()) {
			const QPixmap thumbnail = decoration.value<QPixmap>();
			const QSize fitted = thumbnail.size().scaled(iconArea.size(), Qt::KeepAspectRatio);
			const QRect place(iconArea.center().x() - fitted.width() / 2, iconArea.center().y() - fitted.height() / 2,
							  fitted.width(), fitted.height());
			painter->drawPixmap(place, thumbnail);
		} else {
			decoration.value<QIcon>().paint(painter, iconArea);
		}
		area.setLeft(iconArea.right() + 1 + CellPadding);
		painter->setPen(selected ? QColor(Qt::white) : Color::ink);
	} else {
		area.adjust(CellPadding, 0, -CellPadding, 0);
		painter->setPen(selected ? QColor(255, 255, 255, 220) : Color::inkDull);
	}
	if (index.column() == FileModel::ColumnCount - 1) area.setRight(area.right() - SidePadding);
	// Tags: a dot each after the name, as labels were.
	const QStringList tags = index.column() == FileModel::Name ? index.data(FileModel::TagColorsRole).toStringList() : QStringList();
	const int dots = tags.isEmpty() ? 0 : 10 + 11 * int(tags.size());
	const QString text = option.fontMetrics.elidedText(index.data().toString(), Qt::ElideRight, area.width() - dots);
	painter->drawText(area, Qt::AlignVCenter | Qt::AlignLeft, text);
	if (!tags.isEmpty()) {
		painter->setRenderHint(QPainter::Antialiasing);
		int x = area.left() + option.fontMetrics.horizontalAdvance(text) + 10;
		for (const QString &color : tags) {
			QRadialGradient shine(QPointF(x + 3.5, area.center().y() - 1.5), 6);
			shine.setColorAt(0, QColor(color).lighter(140));
			shine.setColorAt(1, QColor(color));
			painter->setBrush(shine);
			painter->setPen(QPen(QColor(color).darker(150), 1));
			painter->drawEllipse(QPointF(x + 4.5, area.center().y() + 0.5), 4.5, 4.5);
			x += 11;
		}
	}
	painter->restore();
}

GridView::GridView(QWidget *parent) : QListView(parent) {
	setViewMode(QListView::IconMode);
	setResizeMode(QListView::Adjust);
	setMovement(QListView::Static);
	setUniformItemSizes(true);
	setGridSize(QSize(140, 150));
	setSpacing(0);
	setWordWrap(false);
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	setMouseTracking(true);
	setItemDelegate(new GridDelegate(this));
	setEditTriggers(QAbstractItemView::NoEditTriggers);
	setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
	setViewportMargins(12, 8, 12, 8);
	setDragEnabled(true);
	setAcceptDrops(true);
	setDragDropMode(QAbstractItemView::DragDrop);
	setDefaultDropAction(Qt::MoveAction);
	setDropIndicatorShown(false);
}

void GridView::dragMoveEvent(QDragMoveEvent *event) {
	QListView::dragMoveEvent(event);
	const QModelIndex target = folderAt(this, event->position().toPoint());
	if (target != m_dropTarget) {
		m_dropTarget = target;
		viewport()->update();
	}
}

void GridView::dragLeaveEvent(QDragLeaveEvent *event) {
	m_dropTarget = QModelIndex();
	viewport()->update();
	QListView::dragLeaveEvent(event);
}

void GridView::dropEvent(QDropEvent *event) {
	m_dropTarget = QModelIndex();
	viewport()->update();
	QListView::dropEvent(event);
}

void GridDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
	painter->save();
	painter->setRenderHint(QPainter::Antialiasing);
	painter->setRenderHint(QPainter::SmoothPixmapTransform);
	const bool selected = option.state & QStyle::State_Selected;
	const bool hovered = option.state & QStyle::State_MouseOver;
	const QRect cell = option.rect;
	const QRect well(cell.center().x() - 52, cell.top() + 6, 104, 96);

	if (selected || hovered) {
		painter->setPen(Qt::NoPen);
		painter->setBrush(selected ? Color::appSelected : Color::appHover);
		painter->drawRoundedRect(well, 10, 10);
	}
	if (const auto *grid = qobject_cast<const GridView *>(option.widget); grid && grid->dropTarget().row() == index.row() &&
																		  grid->dropTarget().isValid())
		ringDropTarget(painter, well);
	const QVariant decoration = index.data(Qt::DecorationRole);
	if (decoration.canConvert<QPixmap>() && !decoration.value<QPixmap>().isNull()) {
		// A photo, as photos were shown then: a white edge and a soft shadow.
		const QPixmap thumbnail = decoration.value<QPixmap>();
		const QSize fitted = thumbnail.size().scaled(QSize(84, 72), Qt::KeepAspectRatio);
		const QRect place(well.center().x() - fitted.width() / 2, well.center().y() - fitted.height() / 2,
						  fitted.width(), fitted.height());
		painter->setPen(Qt::NoPen);
		painter->setBrush(QColor(0, 0, 0, 90));
		painter->drawRoundedRect(place.adjusted(-2, 0, 2, 4), 3, 3);
		painter->setBrush(QColor(0xf4, 0xf4, 0xf6));
		painter->drawRoundedRect(place.adjusted(-3, -3, 3, 3), 3, 3);
		painter->drawPixmap(place, thumbnail);
	} else {
		decoration.value<QIcon>().paint(painter, QRect(well.center().x() - 36, well.center().y() - 36, 72, 72));
	}

	QFont font = option.font;
	font.setPixelSize(12);
	painter->setFont(font);
	const QFontMetrics metrics(font);
	const QString name = metrics.elidedText(index.data().toString(), Qt::ElideMiddle, cell.width() - 16);
	const int nameWidth = metrics.horizontalAdvance(name) + 14;
	const QRect nameArea(cell.center().x() - nameWidth / 2, well.bottom() + 6, nameWidth, 20);
	if (selected) paintSelection(*painter, nameArea, 6);
	painter->setPen(selected ? QColor(Qt::white) : Color::ink);
	painter->drawText(nameArea, Qt::AlignCenter, name);

	font.setPixelSize(11);
	painter->setFont(font);
	painter->setPen(Color::inkDull);
	const QString size = index.data(FileModel::SizeTextRole).toString();
	painter->drawText(QRect(cell.left(), nameArea.bottom() + 2, cell.width(), 16), Qt::AlignHCenter | Qt::AlignTop, size);
	painter->restore();
}

QWidget *RenameDelegate::createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const {
	auto *editor = new QLineEdit(parent);
	editor->setObjectName("inlineRename");
	editor->setFrame(false);
	editor->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase);
	return editor;
}

void RenameDelegate::setEditorData(QWidget *editor, const QModelIndex &index) const {
	auto *field = static_cast<QLineEdit *>(editor);
	const QString name = index.data(Qt::EditRole).toString();
	field->setText(name);
	// The name without its extension, as Finder selects it (a folder's, or
	// a name starting with a dot, whole).
	const qsizetype dot = name.lastIndexOf('.');
	const bool folder = index.model()->flags(index) & Qt::ItemIsDropEnabled;
	const int stem = int(dot > 0 && !folder ? dot : name.size());
	field->setSelection(0, stem);
	// Again once it has focus: taking focus (as a menu closes) selects all.
	QTimer::singleShot(0, field, [field, stem] { field->setSelection(0, stem); });
}

void RenameDelegate::setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const {
	model->setData(index, static_cast<QLineEdit *>(editor)->text(), Qt::EditRole);
}

void ListDelegate::updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &) const {
	// Over the name, after the icon.
	QRect area = option.rect;
	area.setLeft(area.left() + SidePadding + CellPadding + 20 + CellPadding - 4);
	area.setRight(area.right() - CellPadding);
	editor->setGeometry(area.adjusted(0, 5, 0, -5));
}

void GridDelegate::updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &) const {
	// Under the icon, where the name is.
	const QRect cell = option.rect;
	editor->setGeometry(QRect(cell.left() + 6, cell.top() + 6 + 96 + 4, cell.width() - 12, 24));
}

