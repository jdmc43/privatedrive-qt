#pragma once

#include "Vault.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QStringList>
#include <QThreadPool>

#include <memory>

class QMediaPlayer;
class QTimer;
class QVideoSink;

class Daemon;
struct Entry;

// Thumbnails of pictures, PDFs (their first page) and films (a frame a
// second in), on this Mac or in an opened drive (read through
// its socket, as the Tauri app's vault: thumbnails are), made in the
// background and kept in memory only, 24 MiB of them at most (reading and
// decoding share the app's work budget: see Memory). A drive's go when it
// closes.
class Thumbnails : public QObject {
	Q_OBJECT
public:
	static Thumbnails &instance();
	// The daemon a drive's access comes from.
	void setDaemon(Daemon *daemon) { m_daemon = daemon; }
	static bool handles(const Entry &entry);
	// What a thumbnail is known by: the path on this Mac, or the drive and
	// the path in it.
	static QString keyOf(const Entry &entry);

	// The thumbnail, or a null pixmap while it's made (`ready` follows).
	QPixmap get(const Entry &entry);
	QPixmap cached(const QString &key) const { return m_done.value(key); }
	// A drive closed: its pictures leave memory.
	void forgetDrive(const QString &driveId);
	// What the kept thumbnails take.
	qint64 bytes() const { return m_bytes; }

signals:
	void ready(const QString &key);

private:
	Thumbnails();
	void finish(const QString &key, const QImage &image);
	void pdf(const QString &key, const Entry &entry);
	void video(const QString &key, const Entry &entry);
	void nextFilm();
	void endFilm(const QImage &image);

	// A film waiting for its frame: on this Mac, or in a drive.
	struct Film {
		QString key;
		QString local;
		Vault::Access access;
		QString path;
		qint64 size = 0;
		qint64 at = -1; // where its frame is taken, once known (ms)
	};
	QList<Film> m_films;
	std::unique_ptr<Film> m_film;
	std::unique_ptr<Vault::Device> m_filmDevice;
	QMediaPlayer *m_player = nullptr;
	QVideoSink *m_sink = nullptr;
	QTimer *m_filmTimeout = nullptr;
	QTimer *m_filmsDone = nullptr;

	Daemon *m_daemon = nullptr;
	QHash<QString, QPixmap> m_done;
	qint64 m_bytes = 0;
	QStringList m_order;
	QSet<QString> m_pending;
	QThreadPool m_pool;
};
