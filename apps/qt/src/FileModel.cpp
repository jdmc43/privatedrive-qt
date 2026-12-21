#include "FileModel.h"

#include "Theme.h"
#include "Thumbnails.h"

#include <QFileInfo>
#include <QLocale>
#include <QMimeData>
#include <QRandomGenerator>
#include <QSet>
#include <QUrl>

namespace {

QString extensionOf(const Entry &entry) { return QFileInfo(entry.name).suffix().toLower(); }

// The files of the drag in progress, by its token. Only the latest drag is
// kept.
QHash<QByteArray, QList<QJsonObject>> &drags() {
	static QHash<QByteArray, QList<QJsonObject>> kept;
	return kept;
}

} // namespace

FileModel::FileModel(QObject *parent) : QAbstractTableModel(parent) {
	connect(&Thumbnails::instance(), &Thumbnails::ready, this, [this](const QString &path) {
		const int row = m_rowOfPath.value(path, -1);
		if (row >= 0) emit dataChanged(index(row, Name), index(row, Name), {Qt::DecorationRole});
	});
}

const QString FileModel::DragType = QStringLiteral("application/x-privatedrive-drag");

QList<QJsonObject> FileModel::dragged(const QMimeData *data) {
	if (!data || !data->hasFormat(DragType)) return {};
	return drags().value(data->data(DragType));
}

Qt::ItemFlags FileModel::flags(const QModelIndex &index) const {
	if (!index.isValid()) return Qt::ItemIsDropEnabled; // the open folder
	Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemNeverHasChildren;
	if (m_entries.at(index.row()).directory) flags |= Qt::ItemIsDropEnabled;
	if (index.column() == Name) flags |= Qt::ItemIsEditable;
	return flags;
}

bool FileModel::setData(const QModelIndex &index, const QVariant &value, int role) {
	if (role != Qt::EditRole || !index.isValid() || index.row() >= m_entries.size() || index.column() != Name) return false;
	const QString name = value.toString().trimmed();
	const Entry &entry = m_entries.at(index.row());
	if (name.isEmpty() || name == entry.name) return false;
	emit renameRequested(entry, name);
	return false;
}

QStringList FileModel::mimeTypes() const {
	return {DragType, QStringLiteral("text/uri-list"), QStringLiteral("text/plain"), QStringLiteral("text/html"),
			QStringLiteral("application/x-qt-image"), QStringLiteral("image/png"), QStringLiteral("image/jpeg")};
}

QMimeData *FileModel::mimeData(const QModelIndexList &indexes) const {
	QList<QJsonObject> paths;
	QList<QUrl> urls;
	bool allLocal = true;
	QSet<int> rows;
	for (const QModelIndex &index : indexes) {
		if (!index.isValid() || rows.contains(index.row())) continue;
		rows.insert(index.row());
		const Entry &entry = m_entries.at(index.row());
		paths.append(entry.sdPath);
		if (entry.localPath.isEmpty()) allLocal = false;
		else urls.append(QUrl::fromLocalFile(entry.localPath));
	}
	if (paths.isEmpty()) return nullptr;
	QByteArray token(16, Qt::Uninitialized);
	QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(token.data()), token.size() / 4);
	token = token.toHex();
	drags().clear();
	drags().insert(token, paths);
	auto *data = new QMimeData;
	data->setData(DragType, token);
	// Files in a drive never leave as URLs: another app would get them
	// decrypted onto the disk.
	if (allLocal) data->setUrls(urls);
	return data;
}

bool FileModel::canDropMimeData(const QMimeData *data, Qt::DropAction, int, int, const QModelIndex &parent) const {
	// PrivateDrive's own files, files from the Finder, or what a web
	// browser drags: an image, a link, text.
	if (!data || data->formats().isEmpty()) return false;
	return !parent.isValid() || m_entries.at(parent.row()).directory;
}

bool FileModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column, const QModelIndex &parent) {
	if (!canDropMimeData(data, action, row, column, parent)) return false;
	emit dropRequested(data, parent.isValid() ? m_entries.at(parent.row()).sdPath : QJsonObject());
	return true;
}

void FileModel::setEntries(QList<Entry> entries) {
	beginResetModel();
	m_entries = std::move(entries);
	m_rowOfPath.clear();
	for (int row = 0; row < m_entries.size(); ++row)
		if (Thumbnails::handles(m_entries.at(row))) m_rowOfPath.insert(Thumbnails::keyOf(m_entries.at(row)), row);
	endResetModel();
}

void FileModel::appendEntries(const QList<Entry> &entries) {
	if (entries.isEmpty()) return;
	const int first = int(m_entries.size());
	beginInsertRows({}, first, first + int(entries.size()) - 1);
	for (const Entry &entry : entries) {
		if (Thumbnails::handles(entry)) m_rowOfPath.insert(Thumbnails::keyOf(entry), int(m_entries.size()));
		m_entries.append(entry);
	}
	endInsertRows();
}

QString FileModel::kindOf(const Entry &entry) {
	if (entry.directory) return QStringLiteral("Folder");
	static const QHash<QString, QString> kinds = [] {
		QHash<QString, QString> map;
		auto add = [&map](const QString &kind, std::initializer_list<const char *> extensions) {
			for (const char *extension : extensions) map.insert(QString::fromLatin1(extension), kind);
		};
		add("Image", {"png", "jpg", "jpeg", "gif", "webp", "heic", "heif", "bmp", "tif", "tiff", "svg", "raw", "cr2", "nef", "dng"});
		add("Video", {"mp4", "mov", "m4v", "mkv", "webm", "avi", "wmv", "mpg", "mpeg"});
		add("Audio", {"mp3", "wav", "flac", "ogg", "m4a", "aac", "aiff", "opus"});
		add("Archive", {"zip", "tar", "gz", "tgz", "rar", "7z", "xz", "bz2", "zst", "dmg", "iso"});
		add("Document_pdf", {"pdf"});
		add("Document_doc", {"doc", "docx", "pages", "odt", "rtf"});
		add("Document_xls", {"xls", "xlsx", "numbers", "ods", "csv"});
		add("Text_txt", {"txt", "md", "log"});
		add("Text", {"rs", "js", "ts", "tsx", "jsx", "py", "go", "c", "cpp", "h", "hpp", "swift", "java", "kt", "json",
					 "yaml", "yml", "toml", "sh", "html", "css", "xml", "sql"});
		add("Book", {"epub", "mobi"});
		add("Executable", {"app", "exe", "bin"});
		add("Package", {"pkg", "deb", "rpm", "msi"});
		add("Database", {"db", "sqlite", "sqlite3"});
		add("Encrypted", {"hc", "tc", "vc", "luks", "gpg", "age"});
		add("Document_srt", {"srt", "vtt"});
		add("Mesh", {"obj", "stl", "fbx", "glb", "gltf", "usdz"});
		return map;
	}();
	return kinds.value(extensionOf(entry), QStringLiteral("Document"));
}

QString FileModel::kindName(const Entry &entry) {
	if (entry.directory) return tr("Folder");
	const QString kind = kindOf(entry).section('_', 0, 0);
	return kind == "Text" && extensionOf(entry) != "txt" ? tr("Code") : kind;
}

int FileModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : m_entries.size(); }

int FileModel::columnCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : ColumnCount; }

QVariant FileModel::data(const QModelIndex &index, int role) const {
	if (!index.isValid() || index.row() >= m_entries.size()) return {};
	const Entry &entry = m_entries.at(index.row());
	const QString dash = QStringLiteral("\u2014");
	switch (role) {
	case Qt::EditRole:
		return index.column() == Name ? QVariant(entry.name) : QVariant();
	case Qt::DisplayRole:
		switch (index.column()) {
		case Name: return entry.name;
		case Where: return entry.where;
		case Size: return entry.directory || entry.size == 0 ? dash : QLocale().formattedDataSize(entry.size, 0, QLocale::DataSizeSIFormat);
		case Modified: return entry.modified.isValid() ? entry.modified.toLocalTime().toString("M/d/yyyy") : dash;
		case Type: {
			if (entry.directory) return tr("Folder");
			const QString extension = extensionOf(entry);
			return extension.isEmpty() ? dash : extension.toUpper();
		}
		}
		break;
	case Qt::DecorationRole:
		if (index.column() != Name) break;
		if (Thumbnails::handles(entry)) {
			const QPixmap thumbnail = Thumbnails::instance().get(entry);
			if (!thumbnail.isNull()) return thumbnail;
		}
		return Theme::kind(kindOf(entry));
	case SizeTextRole:
		return entry.directory ? QString() : QLocale().formattedDataSize(entry.size, 0, QLocale::DataSizeSIFormat);
	case KindRole:
		return kindName(entry);
	case TagColorsRole: {
		QStringList colors;
		for (const TagRef &tag : entry.tags) colors << (tag.color.isEmpty() ? QStringLiteral("#8e8f9e") : tag.color);
		return colors;
	}
	case Qt::ToolTipRole:
		if (index.column() == Name) return entry.where.isEmpty() ? entry.name : entry.name + "\n" + tr("In %1").arg(entry.where);
		break;
	case SortRole: {
		// Folders first, then by the column.
		const QString group = entry.directory ? QStringLiteral("0") : QStringLiteral("1");
		switch (index.column()) {
		case Name: return group + entry.name.toLower();
		case Where: return group + entry.where.toLower() + "/" + entry.name.toLower();
		case Size: return group + QString::number(entry.size).rightJustified(20, '0');
		case Modified: return group + entry.modified.toString(Qt::ISODate);
		case Type: return group + extensionOf(entry) + entry.name.toLower();
		}
		break;
	}
	}
	return {};
}

QVariant FileModel::headerData(int section, Qt::Orientation orientation, int role) const {
	if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
	switch (section) {
	case Name: return tr("Name");
	case Where: return tr("Where");
	case Size: return tr("Size");
	case Modified: return tr("Modified");
	case Type: return tr("Type");
	}
	return {};
}

FileSorter::FileSorter(QObject *parent) : QSortFilterProxyModel(parent) {
	m_collator.setNumericMode(true);
	m_collator.setCaseSensitivity(Qt::CaseInsensitive);
	setFilterKeyColumn(FileModel::Name);
	setFilterCaseSensitivity(Qt::CaseInsensitive);
}

void FileSorter::setFoldersFirst(bool first) {
	m_foldersFirst = first;
	invalidate();
}

bool FileSorter::lessThan(const QModelIndex &left, const QModelIndex &right) const {
	const auto *model = static_cast<const FileModel *>(sourceModel());
	const Entry &a = model->entry(left.row());
	const Entry &b = model->entry(right.row());
	if (m_foldersFirst && a.directory != b.directory)
		// The view reverses this for a descending sort; folders stay on top.
		return sortOrder() == Qt::AscendingOrder ? a.directory : b.directory;
	const int byName = m_collator.compare(a.name, b.name);
	switch (left.column()) {
	case FileModel::Size:
		if (a.size != b.size) return a.size < b.size;
		break;
	case FileModel::Modified:
		if (a.modified != b.modified) return a.modified < b.modified;
		break;
	case FileModel::Type:
		if (const int byKind = m_collator.compare(FileModel::kindName(a), FileModel::kindName(b)); byKind != 0) return byKind < 0;
		break;
	default:
		break;
	}
	return byName < 0;
}
