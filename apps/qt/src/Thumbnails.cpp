#include "Thumbnails.h"

#include "FileModel.h"
#include "Memory.h"
#include "Vault.h"

#include <QBuffer>
#include <QFileInfo>
#include <QImageReader>
#include <QMediaPlayer>
#include <QPdfDocument>
#include <QPointer>
#include <QTimer>
#include <QVideoFrame>
#include <QVideoSink>

#include <optional>

namespace {
constexpr int Largest = 192;
// Thumbnails kept, by the memory their pixels take (a 192 px one about
// 150 KB): the least recently made go first.
constexpr qint64 KeptBytes = 24ll << 20;
// And by count, for pictures that can't be read (kept as null, so they
// aren't tried again).
constexpr int KeptCount = 2000;
// A drive's picture is read whole to make its thumbnail; larger ones keep
// their icon (as in the Tauri app).
constexpr qint64 LargestDriveSource = 64 * 1024 * 1024;
// A PDF in a drive is read whole for its first page, up to this size.
constexpr qint64 LargestDrivePdf = 32 * 1024 * 1024;
// How long a thumbnail waits for room in the work budget before giving up
// (to be tried again when it's next shown).
constexpr int BudgetWaitMs = 20000;

// A thumbnail: decoded at its small size where the format can (JPEG), and
// the full decode held in the work budget either way.
// Without a size in its header, a picture is taken to need this much.
constexpr qint64 UnknownDecode = 32ll << 20;

// The thumbnail (null when the picture can't be read, or would never fit
// the budget), or nothing when there was no room to decode it now.
std::optional<QImage> scaledFrom(QImageReader &reader, bool hold = true) {
	reader.setAutoTransform(true);
	const QSize size = reader.size();
	const QSize small = size.isValid() ? size.scaled(Largest, Largest, Qt::KeepAspectRatio) : QSize();
	if (small.isValid()) reader.setScaledSize(small);
	const qint64 decode = Memory::decodeNeed(reader, small);
	const qint64 need = decode > 0 ? decode : UnknownDecode;
	if (need > Budget::work().limit()) return QImage();
	std::optional<Budget::Hold> held;
	if (hold) {
		held.emplace(Budget::work(), need, BudgetWaitMs);
		if (!*held) return std::nullopt;
	}
	return reader.read();
}

// What decoding a picture of these first bytes needs, from its header.
qint64 decodeNeed(const QByteArray &head) {
	QBuffer buffer;
	buffer.setData(head);
	buffer.open(QIODevice::ReadOnly);
	QImageReader reader(&buffer);
	const QSize size = reader.size();
	const qint64 bytes = Memory::decodeNeed(reader, size.isValid() ? size.scaled(Largest, Largest, Qt::KeepAspectRatio) : QSize());
	return bytes > 0 ? bytes : UnknownDecode;
}

qint64 bytesOf(const QPixmap &pixmap) { return qint64(pixmap.width()) * pixmap.height() * 4; }
} // namespace

Thumbnails &Thumbnails::instance() {
	static Thumbnails thumbnails;
	return thumbnails;
}

Thumbnails::Thumbnails() { m_pool.setMaxThreadCount(3); }

bool Thumbnails::handles(const Entry &entry) {
	if (entry.directory) return false;
	const QString kind = FileModel::kindOf(entry);
	const bool drive = entry.sdPath.contains("Cloud");
	if (kind == "Image") return !entry.localPath.isEmpty() || (drive && entry.size > 0 && entry.size <= LargestDriveSource);
	// A PDF's first page; a drive's read whole, so up to a limit.
	if (kind == "Document_pdf") return !entry.localPath.isEmpty() || (drive && entry.size > 0 && entry.size <= LargestDrivePdf);
	// A film's frame a second in; a drive's read in blocks (Vault::Device).
	if (kind == "Video") return !entry.localPath.isEmpty() || (drive && entry.size > 0);
	return false;
}

namespace {
// A PDF's first page at thumbnail size; null when it can't be read.
QImage pdfPage(QPdfDocument &document) {
	if (document.status() != QPdfDocument::Status::Ready || document.pageCount() < 1) return {};
	const QSize page = document.pagePointSize(0).toSize();
	if (page.isEmpty()) return {};
	return document.render(0, page.scaled(Largest, Largest, Qt::KeepAspectRatio));
}
} // namespace

void Thumbnails::pdf(const QString &key, const Entry &entry) {
	if (!entry.localPath.isEmpty()) {
		m_pool.start([this, key, path = entry.localPath] {
			Budget::Hold held(Budget::work(), qint64(Largest) * Largest * 4, BudgetWaitMs);
			QImage image;
			if (held) {
				QPdfDocument document;
				document.load(path);
				image = pdfPage(document);
			}
			const bool read = bool(held);
			QMetaObject::invokeMethod(this, [this, key, image, read] {
				if (read) finish(key, image);
				else m_pending.remove(key);
			}, Qt::QueuedConnection);
		});
		return;
	}
	const QJsonObject cloud = entry.sdPath.value("Cloud").toObject();
	const QString path = cloud.value("path").toString();
	const qint64 size = entry.size;
	if (!m_daemon) return finish(key, {});
	Vault::access(m_daemon, cloud.value("identifier").toString(), [this, key, path, size](std::optional<Vault::Access> access, const QString &) {
		if (!access) return finish(key, {});
		m_pool.start([this, key, path, size, access] {
			// Its bytes and its page, held while they're in memory.
			Budget::Hold held(Budget::work(), size + qint64(Largest) * Largest * 4, BudgetWaitMs);
			QImage image;
			if (held) {
				const Vault::Reply reply = Vault::get(*access, path, 0, size - 1);
				if (reply.error.isEmpty()) {
					QBuffer buffer;
					buffer.setData(reply.body);
					buffer.open(QIODevice::ReadOnly);
					QPdfDocument document;
					document.load(&buffer);
					image = pdfPage(document);
				}
			}
			const bool read = bool(held);
			QMetaObject::invokeMethod(this, [this, key, image, read] {
				if (read) finish(key, image);
				else m_pending.remove(key);
			}, Qt::QueuedConnection);
		});
	});
}

// Films one at a time on one silent player (it decodes on its own
// threads): the frame a second in, or a tenth of a short one.
void Thumbnails::video(const QString &key, const Entry &entry) {
	if (entry.localPath.isEmpty()) {
		const QJsonObject cloud = entry.sdPath.value("Cloud").toObject();
		if (!m_daemon) return finish(key, {});
		Vault::access(m_daemon, cloud.value("identifier").toString(),
					  [this, key, path = cloud.value("path").toString(), size = entry.size](std::optional<Vault::Access> access, const QString &) {
						  if (!access) return finish(key, {});
						  m_films.append({key, {}, *access, path, size});
						  nextFilm();
					  });
		return;
	}
	m_films.append({key, entry.localPath, {}, {}, 0});
	nextFilm();
}

void Thumbnails::nextFilm() {
	if (m_film) return;
	if (m_films.isEmpty()) {
		// The player goes once there's been no film for a moment: idle, it
		// keeps its decoder and the frames decoded.
		if (m_player) m_filmsDone->start(1500);
		return;
	}
	if (m_filmsDone) m_filmsDone->stop();
	m_film = std::make_unique<Film>(m_films.takeFirst());
	// Forgotten meanwhile (its drive closed): skipped.
	if (!m_pending.contains(m_film->key)) {
		m_film.reset();
		return nextFilm();
	}
	if (!m_player) {
		m_player = new QMediaPlayer(this);
		m_sink = new QVideoSink(this);
		m_player->setVideoSink(m_sink);
		m_player->setAudioOutput(nullptr); // no sound
		if (!m_filmTimeout) {
			m_filmTimeout = new QTimer(this);
			m_filmTimeout->setSingleShot(true);
			connect(m_filmTimeout, &QTimer::timeout, this, [this] { endFilm({}); });
			m_filmsDone = new QTimer(this);
			m_filmsDone->setSingleShot(true);
			connect(m_filmsDone, &QTimer::timeout, this, [this] {
				if (m_film || !m_films.isEmpty()) return;
				delete std::exchange(m_player, nullptr);
				delete std::exchange(m_sink, nullptr);
			});
		}
		connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
			if (!m_film) return;
			if (status == QMediaPlayer::InvalidMedia) return endFilm({});
			if (status == QMediaPlayer::LoadedMedia && m_film->at < 0) {
				const qint64 duration = m_player->duration();
				m_film->at = duration > 0 ? std::min<qint64>(1000, duration / 10) : 0;
				m_player->setPosition(m_film->at);
				m_player->play();
			}
		});
		connect(m_player, &QMediaPlayer::errorOccurred, this, [this] {
			if (m_film) endFilm({});
		});
		connect(m_sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
			if (!m_film || m_film->at < 0 || !frame.isValid()) return;
			// The frame at (or past) where it was asked for.
			if (frame.startTime() >= 0 && frame.startTime() + 100000 < m_film->at * 1000) return;
			QImage image = frame.toImage();
			endFilm(image.isNull() ? QImage() : image.scaled(Largest, Largest, Qt::KeepAspectRatio, Qt::SmoothTransformation));
		});
	}
	m_filmTimeout->start(10000);
	if (m_film->local.isEmpty()) {
		m_filmDevice = std::make_unique<Vault::Device>(m_film->access, m_film->path, m_film->size);
		if (!m_filmDevice->open(QIODevice::ReadOnly)) return endFilm({});
		m_player->setSourceDevice(m_filmDevice.get(), QUrl(m_film->path));
	} else {
		m_player->setSource(QUrl::fromLocalFile(m_film->local));
	}
}

void Thumbnails::endFilm(const QImage &image) {
	if (!m_film) return;
	const QString key = m_film->key;
	m_film.reset();
	m_filmTimeout->stop();
	if (m_filmDevice) m_filmDevice->abort();
	m_player->stop();
	m_player->setSource(QUrl());
	m_filmDevice.reset();
	if (m_pending.contains(key)) finish(key, image);
	QTimer::singleShot(0, this, &Thumbnails::nextFilm);
}

QString Thumbnails::keyOf(const Entry &entry) {
	if (!entry.localPath.isEmpty()) return entry.localPath;
	const QJsonObject cloud = entry.sdPath.value("Cloud").toObject();
	// The size and date too: a file replaced under the same name gets a new
	// one. And the drive's opening: a picture made for an opening that's
	// over is never shown in a later one.
	const QString drive = cloud.value("identifier").toString();
	return QStringLiteral("vault:%1:%2:%3:%4:%5")
		.arg(drive)
		.arg(Vault::generation(drive))
		.arg(cloud.value("path").toString())
		.arg(entry.size)
		.arg(entry.modified.toSecsSinceEpoch());
}

QPixmap Thumbnails::get(const Entry &entry) {
	const QString key = keyOf(entry);
	if (auto found = m_done.constFind(key); found != m_done.constEnd()) return *found;
	if (m_pending.contains(key)) return {};
	m_pending.insert(key);
	const QString kind = FileModel::kindOf(entry);
	if (kind == "Document_pdf") {
		pdf(key, entry);
		return {};
	}
	if (kind == "Video") {
		video(key, entry);
		return {};
	}
	if (!entry.localPath.isEmpty()) {
		m_pool.start([this, key, path = entry.localPath] {
			QImageReader reader(path);
			const std::optional<QImage> made = scaledFrom(reader);
			// Not decoded for want of room now: tried again when next shown.
			const bool read = made.has_value();
			const QImage image = made.value_or(QImage());
			QMetaObject::invokeMethod(this, [this, key, image, read] {
				if (read) finish(key, image);
				else m_pending.remove(key);
			}, Qt::QueuedConnection);
		});
		return {};
	}
	// In a drive: its socket, then the picture into memory (its bytes held
	// in the work budget while they're there) and out again.
	const QJsonObject cloud = entry.sdPath.value("Cloud").toObject();
	const QString drive = cloud.value("identifier").toString();
	const QString path = cloud.value("path").toString();
	const qint64 size = entry.size;
	if (!m_daemon) {
		finish(key, {});
		return {};
	}
	Vault::access(m_daemon, drive, [this, key, path, size](std::optional<Vault::Access> access, const QString &) {
		if (!access) return finish(key, {});
		m_pool.start([this, key, path, size, access] {
			// What it needs, taken at once: its bytes and its decode (from
			// its header, read first for a larger picture), so no worker
			// waits for room while holding some.
			constexpr qint64 Head = 64 * 1024;
			qint64 need = size + UnknownDecode;
			if (size > Head) {
				const Vault::Reply head = Vault::get(*access, path, 0, Head - 1);
				if (head.error.isEmpty()) need = size + decodeNeed(head.body);
			}
			if (need > Budget::work().limit()) {
				QMetaObject::invokeMethod(this, [this, key] { finish(key, {}); }, Qt::QueuedConnection);
				return;
			}
			Budget::Hold held(Budget::work(), need, BudgetWaitMs);
			if (!held) {
				// No room now: tried again when next shown.
				QMetaObject::invokeMethod(this, [this, key] { m_pending.remove(key); }, Qt::QueuedConnection);
				return;
			}
			const Vault::Reply reply = Vault::get(*access, path, 0, size - 1);
			QImage image;
			const bool read = reply.error.isEmpty();
			if (read) {
				QBuffer buffer;
				buffer.setData(reply.body);
				buffer.open(QIODevice::ReadOnly);
				QImageReader reader(&buffer);
				image = scaledFrom(reader, false).value_or(QImage());
			}
			QMetaObject::invokeMethod(this, [this, key, image, read] {
				if (read) finish(key, image);
				else m_pending.remove(key);
			}, Qt::QueuedConnection);
		});
	});
	return {};
}

void Thumbnails::finish(const QString &key, const QImage &image) {
	if (!m_pending.remove(key)) return; // its drive closed meanwhile
	// A picture that can't be read keeps its icon, and isn't tried again.
	const QPixmap pixmap = QPixmap::fromImage(image);
	m_done.insert(key, pixmap);
	m_bytes += bytesOf(pixmap);
	m_order.append(key);
	while (!m_order.isEmpty() && (m_bytes > KeptBytes || m_order.size() > KeptCount))
		m_bytes -= bytesOf(m_done.take(m_order.takeFirst()));
	emit ready(key);
}

void Thumbnails::forgetDrive(const QString &driveId) {
	const QString prefix = QStringLiteral("vault:%1:").arg(driveId);
	for (auto it = m_done.begin(); it != m_done.end();) {
		if (!it.key().startsWith(prefix)) {
			++it;
			continue;
		}
		m_bytes -= bytesOf(it.value());
		it = m_done.erase(it);
	}
	m_order.removeIf([&](const QString &key) { return key.startsWith(prefix); });
	m_pending.removeIf([&](const QString &key) { return key.startsWith(prefix); });
	// Its film being read stops now.
	m_films.removeIf([&](const Film &film) { return film.key.startsWith(prefix); });
	if (m_film && m_film->key.startsWith(prefix)) endFilm({});
}
