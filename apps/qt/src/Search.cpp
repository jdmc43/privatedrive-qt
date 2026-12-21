#include "Search.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QQueue>
#include <QSet>

#if defined(Q_OS_UNIX)
#include <sys/stat.h>
#endif
#if defined(Q_OS_LINUX)
#include <sys/vfs.h>
#endif

namespace {

// Whether a folder is on the same file system as the search's start: a
// search doesn't walk into another mounted file system (a drive mounted for
// other apps, a network share, a phone), which would read it over its
// connection, unless it starts there. On Linux a btrfs subvolume (Fedora's
// home is one) is another device on the same disk, and walked.
class FileSystem {
public:
	explicit FileSystem(const QString &top) : m_device(deviceOf(top)), m_btrfs(isBtrfs(top)) {}
	bool holds(const QString &folder) const {
#if defined(Q_OS_UNIX)
		if (!m_device) return true;
		const std::optional<dev_t> device = deviceOf(folder);
		return !device || *device == *m_device || (m_btrfs && isBtrfs(folder));
#else
		Q_UNUSED(folder);
		return true;
#endif
	}

private:
#if defined(Q_OS_UNIX)
	static std::optional<dev_t> deviceOf(const QString &path) {
		struct stat info {};
		if (::stat(QFile::encodeName(path).constData(), &info) != 0) return std::nullopt;
		return info.st_dev;
	}
	std::optional<dev_t> m_device;
#else
	static std::optional<int> deviceOf(const QString &) { return std::nullopt; }
	std::optional<int> m_device;
#endif
	static bool isBtrfs(const QString &path) {
#if defined(Q_OS_LINUX)
		struct statfs info {};
		return ::statfs(QFile::encodeName(path).constData(), &info) == 0 && info.f_type == 0x9123683E;
#else
		Q_UNUSED(path);
		return false;
#endif
	}
	bool m_btrfs;
};

// Folders that are one thing, not opened (apps, libraries, bundles).
bool isPackageName(const QString &name) {
	static const QSet<QString> packages{"app",		  "bundle",			"framework", "plugin", "kext",	   "appex",
										"photoslibrary", "musiclibrary", "tvlibrary", "logicx", "band",	   "pkg",
										"xcodeproj",  "xcworkspace",	"rtfd",		 "pages",  "numbers", "key",
										"imovielibrary", "fcpbundle",	"sparsebundle"};
	return packages.contains(QFileInfo(name).suffix().toLower());
}

// Other apps' own data (macOS asks before letting anyone in) and places
// that are elsewhere already (the data volume's second spelling, other
// volumes): not walked unless the search starts inside them.
bool skipped(const QString &path, const QString &root) {
	if (path.contains("/Library/Containers/") || path.endsWith("/Library/Containers") ||
		path.contains("/Library/Group Containers") || path.contains("/Library/Daemon Containers"))
		return true;
	for (const QString &elsewhere : {QStringLiteral("/System/Volumes"), QStringLiteral("/Volumes"), QStringLiteral("/dev"),
									 QStringLiteral("/private/var/vm")})
		if ((path == elsewhere || path.startsWith(elsewhere + "/")) && !root.startsWith(elsewhere)) return true;
	return false;
}

QString whereIn(const QString &label, const QString &relativeFolder) {
	return relativeFolder.isEmpty() ? label : label + "/" + relativeFolder;
}

} // namespace

DeepSearch::DeepSearch(QObject *parent) : QObject(parent) { m_pool.setMaxThreadCount(1); }

DeepSearch::~DeepSearch() {
	cancel();
	m_pool.waitForDone(2000);
}

void DeepSearch::cancel() {
	if (m_cancelled) m_cancelled->store(true);
	m_running = false;
	++m_generation;
}

void DeepSearch::start(const QList<Root> &roots, const QString &text, bool hidden) {
	cancel();
	m_cancelled = std::make_shared<std::atomic_bool>(false);
	m_running = true;
	const int generation = m_generation;
	const auto cancelled = m_cancelled;
	QPointer<DeepSearch> self(this);
	m_pool.start([self, generation, cancelled, roots, text, hidden] {
		QList<Entry> batch;
		int count = 0;
		QElapsedTimer sinceSent;
		sinceSent.start();
		const auto send = [&](bool last) {
			if (cancelled->load()) return;
			const QList<Entry> sent = std::exchange(batch, {});
			const bool capped = count >= Limit;
			QMetaObject::invokeMethod(self, [self, generation, sent, last, count, capped] {
				if (!self || generation != self->m_generation) return;
				if (!sent.isEmpty()) emit self->found(sent);
				if (last) {
					self->m_running = false;
					emit self->finished(count, capped);
				}
			});
			sinceSent.restart();
		};
		const auto add = [&](Entry entry) {
			if (!entry.name.contains(text, Qt::CaseInsensitive)) return;
			batch.append(std::move(entry));
			++count;
			if (batch.size() >= 100 || sinceSent.elapsed() > 250) send(false);
		};
		for (const Root &root : roots) {
			if (cancelled->load() || count >= Limit) break;
			if (root.sdPath.contains("Physical")) {
				const QJsonObject physical = root.sdPath.value("Physical").toObject();
				const QString top = QDir::cleanPath(physical.value("path").toString());
				QQueue<QString> folders{{top}};
				const FileSystem here(top);
				while (!folders.isEmpty() && !cancelled->load() && count < Limit) {
					const QString folder = folders.dequeue();
					QDir::Filters filters = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System;
					if (hidden) filters |= QDir::Hidden;
					const QString relative = QDir(top).relativeFilePath(folder);
					for (const QFileInfo &info : QDir(folder).entryInfoList(filters, QDir::Name)) {
						if (cancelled->load() || count >= Limit) break;
						const QString path = info.absoluteFilePath();
						if (skipped(path, top)) continue;
						const bool package = info.isDir() && isPackageName(info.fileName());
						Entry entry;
						entry.name = info.fileName();
						entry.directory = info.isDir() && !package;
						entry.size = info.isDir() ? 0 : info.size();
						entry.modified = info.lastModified().toUTC();
						QJsonObject at = physical;
						at.insert("path", path);
						entry.sdPath = {{"Physical", at}};
						entry.localPath = path;
						entry.where = whereIn(root.label, relative == "." ? QString() : relative);
						add(entry);
						if (info.isDir() && !info.isSymLink() && !package && here.holds(path)) folders.enqueue(path);
					}
				}
			} else if (root.access) {
				const QJsonObject cloud = root.sdPath.value("Cloud").toObject();
				const QString top = QDir::cleanPath("/" + cloud.value("path").toString());
				QQueue<QString> folders{{top}};
				while (!folders.isEmpty() && !cancelled->load() && count < Limit) {
					const QString folder = folders.dequeue();
					const std::optional<QList<Vault::Listed>> listed = Vault::list(*root.access, folder);
					if (!listed) continue;
					QString relative = folder.mid(top.size());
					if (relative.startsWith('/')) relative = relative.mid(1);
					for (const Vault::Listed &item : *listed) {
						if (cancelled->load() || count >= Limit) break;
						if (!hidden && item.name.startsWith('.')) continue;
						const QString path = (folder == "/" ? QString() : folder) + "/" + item.name;
						Entry entry;
						entry.name = item.name;
						entry.directory = item.directory;
						entry.size = item.size;
						entry.modified = item.modified;
						QJsonObject at = cloud;
						at.insert("path", path);
						entry.sdPath = {{"Cloud", at}};
						entry.where = whereIn(root.label, relative);
						add(entry);
						if (item.directory) folders.enqueue(path);
					}
				}
			}
		}
		send(true);
	});
}
