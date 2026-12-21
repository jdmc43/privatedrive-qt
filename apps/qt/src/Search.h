#pragma once

#include "FileModel.h"
#include "Vault.h"

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QThreadPool>

#include <atomic>
#include <memory>
#include <optional>

// Search below folders by walking them: every name containing the text
// (whatever its case), folder by folder, results coming as they're found.
// On this Mac it reads the file system; in a drive, the drive's listing
// over its socket. Nothing is indexed or kept: what's found is the results,
// in memory. It never follows links, never goes into an app or another
// package, nor into other apps' own data (which macOS guards), nor into
// hidden folders unless they're shown; it stops at `Limit` results.
class DeepSearch : public QObject {
	Q_OBJECT
public:
	static constexpr int Limit = 2000;

	// A folder to search below, with its name for where results are.
	struct Root {
		QJsonObject sdPath;
		QString label;
		std::optional<Vault::Access> access; // for a drive
	};

	explicit DeepSearch(QObject *parent = nullptr);
	~DeepSearch() override;
	void start(const QList<Root> &roots, const QString &text, bool hidden);
	void cancel();
	bool running() const { return m_running; }

signals:
	// Results, a batch at a time (on the window's thread).
	void found(const QList<Entry> &entries);
	void finished(int count, bool capped);

private:
	QThreadPool m_pool;
	std::shared_ptr<std::atomic_bool> m_cancelled;
	int m_generation = 0;
	bool m_running = false;
};
