#pragma once

#include <QListView>
#include <QStyledItemDelegate>
#include <QTreeView>

// The list view: 36px rows inset 16px each side, a glossy rounded band
// for the selection, a gradient header.
class ListView : public QTreeView {
	Q_OBJECT
public:
	explicit ListView(QWidget *parent = nullptr);

protected:
	void drawRow(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void leaveEvent(QEvent *event) override;
	void dragMoveEvent(QDragMoveEvent *event) override;
	void dragLeaveEvent(QDragLeaveEvent *event) override;
	void dropEvent(QDropEvent *event) override;

private:
	QPersistentModelIndex m_hovered;
	QPersistentModelIndex m_dropTarget;
};

// The grid view: an icon or thumbnail, the name under it (in a glossy
// pill when selected), the size under that.
class GridView : public QListView {
	Q_OBJECT
public:
	explicit GridView(QWidget *parent = nullptr);
	// The folder a drag hovers, ringed as the place it would land.
	QModelIndex dropTarget() const { return m_dropTarget; }

protected:
	void dragMoveEvent(QDragMoveEvent *event) override;
	void dragLeaveEvent(QDragLeaveEvent *event) override;
	void dropEvent(QDropEvent *event) override;

private:
	QPersistentModelIndex m_dropTarget;
};

// A name edited in place, as in Finder: a field over the name, its stem
// selected (not the extension); Return renames, Escape leaves it.
class RenameDelegate : public QStyledItemDelegate {
	Q_OBJECT
public:
	using QStyledItemDelegate::QStyledItemDelegate;
	QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
	void setEditorData(QWidget *editor, const QModelIndex &index) const override;
	void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override;
};

class ListDelegate : public RenameDelegate {
	Q_OBJECT
public:
	using RenameDelegate::RenameDelegate;
	void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
	QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {100, 36}; }
	void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

class GridDelegate : public RenameDelegate {
	Q_OBJECT
public:
	using RenameDelegate::RenameDelegate;
	void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
	QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {140, 150}; }
	void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};
