#pragma once

#include <QAbstractTableModel>
#include <QCollator>
#include <QSortFilterProxyModel>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>

class QMimeData;

struct TagRef {
	QString id;
	QString name;
	QString color;
};

// One entry of a folder listing, as the daemon reports it.
struct Entry {
	QString id;
	QList<TagRef> tags;
	QString name;
	bool directory = false;
	qint64 size = 0;
	QDateTime modified;
	QJsonObject sdPath;
	QString localPath; // empty inside a drive
	// For a search result: the folder it's in, from where the search began.
	QString where;
};

// The files of one folder, in the Tauri app's columns: name, size,
// modified, type.
class FileModel : public QAbstractTableModel {
	Q_OBJECT
public:
	// Where: a search result's folder (shown only for search results).
	enum Column { Name, Where, Size, Modified, Type, ColumnCount };
	static constexpr int SortRole = Qt::UserRole + 1;
	static constexpr int SizeTextRole = Qt::UserRole + 2;
	static constexpr int KindRole = Qt::UserRole + 3;
	static constexpr int TagColorsRole = Qt::UserRole + 4;

	explicit FileModel(QObject *parent = nullptr);

	// What a drag from this app carries: a random token standing for the
	// dragged files, which stay in this process's memory (the pasteboard is
	// readable by every app, and a drive's file names are private). Files on
	// this Mac also go as file URLs, so they can be dropped in other apps.
	static const QString DragType;
	// The dragged files, if `data` is a drag from this app.
	static QList<QJsonObject> dragged(const QMimeData *data);

	void setEntries(QList<Entry> entries);
	// More entries after these (search results as they come).
	void appendEntries(const QList<Entry> &entries);
	const Entry &entry(int row) const { return m_entries.at(row); }

	// The Spacedrive icon for what the entry is (Folder, Image, Video…).
	static QString kindOf(const Entry &entry);
	static QString kindName(const Entry &entry);

	int rowCount(const QModelIndex &parent = {}) const override;
	int columnCount(const QModelIndex &parent = {}) const override;
	QVariant data(const QModelIndex &index, int role) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

	Qt::ItemFlags flags(const QModelIndex &index) const override;
	// A name edited in place: asked for (renameRequested), not changed here;
	// the folder shows the new name once the rename is done.
	bool setData(const QModelIndex &index, const QVariant &value, int role) override;
	QStringList mimeTypes() const override;
	QMimeData *mimeData(const QModelIndexList &indexes) const override;
	Qt::DropActions supportedDragActions() const override { return Qt::CopyAction | Qt::MoveAction; }
	Qt::DropActions supportedDropActions() const override { return Qt::CopyAction | Qt::MoveAction; }
	bool canDropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column,
						 const QModelIndex &parent) const override;
	bool dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column, const QModelIndex &parent) override;

signals:
	// Files dropped on a folder (`destination`), or on the open folder
	// itself (`destination` empty). The owner copies or moves them.
	void dropRequested(const QMimeData *data, const QJsonObject &destination);
	// A name edited in place, to rename the entry to.
	void renameRequested(const Entry &entry, const QString &name);

private:
	QList<Entry> m_entries;
	QHash<QString, int> m_rowOfPath;
};

// The order of the files: by the chosen column, names compared as Finder
// compares them ("file 2" before "file 10"), folders kept on top in either
// direction if asked.
class FileSorter : public QSortFilterProxyModel {
	Q_OBJECT
public:
	explicit FileSorter(QObject *parent = nullptr);
	void setFoldersFirst(bool first);
	bool foldersFirst() const { return m_foldersFirst; }

protected:
	bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
	bool m_foldersFirst = true;
	QCollator m_collator;
};
