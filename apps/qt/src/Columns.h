#pragma once

#include "FileModel.h"
#include "Views.h"

#include <QHash>
#include <QJsonObject>
#include <QListView>
#include <QScrollArea>

#include <functional>

class QHBoxLayout;

// A column's row, as the Tauri app's: 32px, a 20px icon, the name, and a
// chevron for a folder; the folder on the way to the next column (and the
// selection) filled with the accent. Names are edited in place here too.
class ColumnDelegate : public RenameDelegate {
	Q_OBJECT
public:
	using RenameDelegate::RenameDelegate;
	void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
	QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {240, 32}; }
	void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

// The column (Miller) view: the folders from where it began down to the
// one open, side by side, each listing its folder with the folder on the
// way highlighted. The last column is the open folder, the window's own
// list (its model and selection), so everything done to files works as in
// the other views. Clicking a folder opens it as the next column.
class ColumnView : public QScrollArea {
	Q_OBJECT
public:
	// Lists a folder for a column, handing back its entries.
	using Lister = std::function<void(const QJsonObject &folder, std::function<void(const QList<Entry> &)> done)>;
	ColumnView(QAbstractItemModel *open, QItemSelectionModel *selection, Lister lister, QWidget *parent = nullptr);

	// The folders from the first column's to the open one (the last), and
	// in each but the last the name of the next.
	void showChain(const QList<QJsonObject> &chain, const QStringList &onTheWay);
	// Only the open folder's column (search results show alone).
	void showOpenOnly();
	// The open folder's column.
	QListView *open() const { return m_open; }

signals:
	// A folder clicked, in any column: it opens.
	void openFolder(const QJsonObject &folder);
	// A file clicked in an earlier column: its folder opens, with it chosen.
	void showFile(const QJsonObject &folder, const QString &name);
	// Left in the open column: back to the folder holding it.
	void up();

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	struct Column {
		QListView *view = nullptr;
		FileModel *model = nullptr;
		FileSorter *sorted = nullptr;
		QJsonObject folder;
		QString onTheWay;
	};
	Column &column(int index);
	void fill(Column &column, const QList<Entry> &entries);
	void highlight(Column &column);
	void scrollToEnd();

	Lister m_lister;
	QWidget *m_row = nullptr;
	QHBoxLayout *m_columns = nullptr;
	QListView *m_open = nullptr;
	QList<Column> m_earlier;
	int m_shown = 0;
};
