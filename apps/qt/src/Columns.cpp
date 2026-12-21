#include "Columns.h"

#include "Theme.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTimer>

using namespace Theme;

namespace {
constexpr int ColumnWidth = 256;
} // namespace

void ColumnDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
	if (index.column() != FileModel::Name) return;
	painter->save();
	painter->setRenderHint(QPainter::Antialiasing);
	painter->setRenderHint(QPainter::SmoothPixmapTransform);
	const bool selected = option.state & QStyle::State_Selected;
	const QRect row = option.rect.adjusted(8, 1, -8, -1);
	if (selected) {
		painter->setPen(Qt::NoPen);
		painter->setBrush(Color::accent);
		painter->drawRoundedRect(row, 6, 6);
	} else if (option.state & QStyle::State_MouseOver) {
		painter->setPen(Qt::NoPen);
		painter->setBrush(Color::appHover);
		painter->drawRoundedRect(row, 6, 6);
	}
	const QRect icon(row.left() + 12, row.center().y() - 10, 20, 20);
	const QVariant decoration = index.data(Qt::DecorationRole);
	if (decoration.canConvert<QPixmap>() && !decoration.value<QPixmap>().isNull()) {
		const QPixmap thumbnail = decoration.value<QPixmap>();
		const QSize fitted = thumbnail.size().scaled(icon.size(), Qt::KeepAspectRatio);
		QPainterPath clip;
		const QRect place(icon.center().x() - fitted.width() / 2, icon.center().y() - fitted.height() / 2, fitted.width(),
						  fitted.height());
		clip.addRoundedRect(place, 3, 3);
		painter->setClipPath(clip);
		painter->drawPixmap(place, thumbnail);
		painter->setClipping(false);
	} else {
		decoration.value<QIcon>().paint(painter, icon);
	}
	const bool folder = index.model()->flags(index) & Qt::ItemIsDropEnabled;
	QRect text(icon.right() + 8, row.top(), row.right() - icon.right() - 8 - (folder ? 24 : 12), row.height());
	QFont font = option.font;
	font.setPixelSize(13);
	painter->setFont(font);
	painter->setPen(selected ? QColor(Qt::white) : Color::ink);
	painter->drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
					  painter->fontMetrics().elidedText(index.data().toString(), Qt::ElideMiddle, text.width()));
	if (folder) {
		const QRect chevron(row.right() - 12 - 12, row.center().y() - 6, 12, 12);
		glyph("caret-right", selected ? QColor(Qt::white) : Color::inkDull, "bold").paint(painter, chevron);
	}
	painter->restore();
}

void ColumnDelegate::updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &) const {
	const QRect row = option.rect.adjusted(8, 1, -8, -1);
	editor->setGeometry(row.adjusted(12 + 20 + 4, 3, -24, -3));
}

namespace {
QListView *makeColumn(QWidget *parent) {
	auto *view = new QListView(parent);
	view->setObjectName("column");
	view->setFixedWidth(ColumnWidth);
	view->setFrameShape(QFrame::NoFrame);
	view->setItemDelegate(new ColumnDelegate(view));
	view->setUniformItemSizes(true);
	view->setMouseTracking(true);
	view->setEditTriggers(QAbstractItemView::NoEditTriggers);
	view->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
	view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
	return view;
}
} // namespace

ColumnView::ColumnView(QAbstractItemModel *open, QItemSelectionModel *selection, Lister lister, QWidget *parent)
	: QScrollArea(parent), m_lister(std::move(lister)) {
	setObjectName("columns");
	setFrameShape(QFrame::NoFrame);
	setWidgetResizable(true);
	setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_row = new QWidget;
	m_columns = new QHBoxLayout(m_row);
	m_columns->setContentsMargins(0, 0, 0, 0);
	m_columns->setSpacing(1); // the line between columns is the ground
	m_open = makeColumn(m_row);
	m_open->setObjectName("openColumn");
	m_open->setModel(open);
	m_open->setSelectionModel(selection);
	m_open->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_open->setDragEnabled(true);
	m_open->setAcceptDrops(true);
	m_open->setDragDropMode(QAbstractItemView::DragDrop);
	m_open->setDefaultDropAction(Qt::MoveAction);
	m_open->setDropIndicatorShown(false);
	m_open->installEventFilter(this);
	// The open folder's column on a slightly raised ground.
	m_open->setStyleSheet(QStringLiteral("QListView#openColumn { background: rgba(%1,%2,%3,77); }")
							  .arg(Color::appBox.red())
							  .arg(Color::appBox.green())
							  .arg(Color::appBox.blue()));
	// A folder clicked opens as the next column.
	connect(m_open, &QAbstractItemView::clicked, this, [this](const QModelIndex &index) {
		if (QApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)) return;
		const auto *sorted = qobject_cast<const FileSorter *>(index.model());
		const auto *model = sorted ? qobject_cast<const FileModel *>(sorted->sourceModel()) : nullptr;
		if (!model) return;
		const Entry &entry = model->entry(sorted->mapToSource(index).row());
		if (entry.directory) emit openFolder(entry.sdPath);
	});
	m_columns->addWidget(m_open);
	m_columns->addStretch();
	setWidget(m_row);
}

ColumnView::Column &ColumnView::column(int index) {
	while (m_earlier.size() <= index) {
		Column made;
		made.view = makeColumn(m_row);
		made.model = new FileModel(made.view);
		made.sorted = new FileSorter(made.view);
		made.sorted->setSourceModel(made.model);
		made.sorted->setSortRole(FileModel::SortRole);
		made.sorted->sort(FileModel::Name, Qt::AscendingOrder);
		made.view->setModel(made.sorted);
		made.view->setSelectionMode(QAbstractItemView::SingleSelection);
		const int at = int(m_earlier.size());
		connect(made.view, &QAbstractItemView::clicked, this, [this, at](const QModelIndex &index) {
			Column &clicked = m_earlier[at];
			const Entry &entry = clicked.model->entry(clicked.sorted->mapToSource(index).row());
			if (entry.directory) emit openFolder(entry.sdPath);
			else emit showFile(clicked.folder, entry.name);
		});
		m_columns->insertWidget(at, made.view);
		m_earlier.append(made);
	}
	return m_earlier[index];
}

void ColumnView::fill(Column &column, const QList<Entry> &entries) {
	column.model->setEntries(entries);
	highlight(column);
}

void ColumnView::highlight(Column &column) {
	// The folder on the way to the next column, highlighted.
	for (int row = 0; row < column.sorted->rowCount(); ++row) {
		const QModelIndex at = column.sorted->index(row, 0);
		if (at.data().toString() != column.onTheWay) continue;
		column.view->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect);
		column.view->scrollTo(at);
		return;
	}
	column.view->selectionModel()->clear();
}

void ColumnView::showChain(const QList<QJsonObject> &chain, const QStringList &onTheWay) {
	const int earlier = int(chain.size()) - 1;
	for (int i = 0; i < earlier; ++i) {
		Column &shown = column(i);
		const bool same = shown.folder == chain.at(i);
		shown.folder = chain.at(i);
		shown.onTheWay = onTheWay.value(i);
		shown.view->show();
		// The same folder keeps what it held until it's listed again; another
		// starts empty.
		if (same) highlight(shown);
		else fill(shown, {});
		const int at = i;
		const QJsonObject folder = chain.at(i);
		m_lister(folder, [this, at, folder](const QList<Entry> &entries) {
			if (at >= m_shown || m_earlier.value(at).folder != folder) return;
			fill(m_earlier[at], entries);
		});
	}
	for (int i = earlier; i < m_earlier.size(); ++i) {
		m_earlier[i].view->hide();
		m_earlier[i].folder = {};
	}
	m_shown = std::max(0, earlier);
	scrollToEnd();
}

void ColumnView::showOpenOnly() {
	for (Column &each : m_earlier) {
		each.view->hide();
		each.folder = {};
	}
	m_shown = 0;
}

void ColumnView::scrollToEnd() {
	QTimer::singleShot(0, this, [this] { horizontalScrollBar()->setValue(horizontalScrollBar()->maximum()); });
}

bool ColumnView::eventFilter(QObject *watched, QEvent *event) {
	if (watched == m_open && event->type() == QEvent::KeyPress) {
		const int key = static_cast<QKeyEvent *>(event)->key();
		const QModelIndex current = m_open->selectionModel()->currentIndex();
		if (key == Qt::Key_Right && current.isValid() && m_open->model()->flags(current) & Qt::ItemIsDropEnabled) {
			const auto *sorted = qobject_cast<const FileSorter *>(m_open->model());
			const auto *model = sorted ? qobject_cast<const FileModel *>(sorted->sourceModel()) : nullptr;
			if (model) emit openFolder(model->entry(sorted->mapToSource(current).row()).sdPath);
			return true;
		}
		if (key == Qt::Key_Left) {
			emit up();
			return true;
		}
	}
	return QScrollArea::eventFilter(watched, event);
}
