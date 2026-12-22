#include "Vault.h"

#include "Rpc.h"

#include <QDir>
#include <QHash>
#include <QXmlStreamReader>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMutex>
#include <QWaitCondition>
#include <QThread>
#include <QThreadPool>
#include <QSet>
#include <QUrl>

namespace {

QHash<QString, Vault::Access> g_access;
QHash<QString, quint64> g_generation;
QMutex g_accessLock;
constexpr qint64 BlockSize = 1 << 20;

QByteArray dechunk(const QByteArray &body) {
	QByteArray out;
	qsizetype at = 0;
	while (at < body.size()) {
		const qsizetype lineEnd = body.indexOf("\r\n", at);
		if (lineEnd < 0) break;
		bool ok = false;
		const qint64 length = body.mid(at, lineEnd - at).split(';').first().trimmed().toLongLong(&ok, 16);
		if (!ok || length == 0) break;
		out.append(body.mid(lineEnd + 2, length));
		at = lineEnd + 2 + length + 2;
	}
	return out;
}

} // namespace

void Vault::access(Daemon *daemon, const QString &driveId, std::function<void(std::optional<Access>, const QString &)> done) {
	quint64 asked = 0;
	{
		QMutexLocker lock(&g_accessLock);
		if (auto found = g_access.constFind(driveId); found != g_access.constEnd()) return done(*found, {});
		asked = g_generation.value(driveId);
	}
	Rpc::query(daemon, "drives.access", {}, QJsonObject{{"id", driveId}}, [driveId, asked, done](const QJsonValue &result, const QString &error) {
		if (!error.isEmpty()) return done(std::nullopt, error);
		Access access{result.toObject().value("socket").toString(), result.toObject().value("authorization").toString().toLatin1()};
		QMutexLocker lock(&g_accessLock);
		// Closed while the answer was on its way: it's for an opening that's
		// over, and is neither kept nor used.
		if (g_generation.value(driveId) != asked) {
			lock.unlock();
			return done(std::nullopt, QObject::tr("The drive was closed."));
		}
		g_access.insert(driveId, access);
		lock.unlock();
		done(access, {});
	});
}

void Vault::forget(const QString &driveId) {
	QMutexLocker lock(&g_accessLock);
	g_access.remove(driveId);
	g_generation[driveId] += 1;
}

quint64 Vault::generation(const QString &driveId) {
	QMutexLocker lock(&g_accessLock);
	return g_generation.value(driveId);
}

Vault::Reply Vault::get(const Access &access, const QString &path, qint64 first, qint64 last, qint64 limit, std::atomic<qint64> *sofar) {
	return send(access, "GET", path, {}, first, last, limit, {}, sofar);
}

std::optional<QList<Vault::Listed>> Vault::list(const Access &access, const QString &folder) {
	const QString path = folder.endsWith('/') ? folder : folder + "/";
	// A folder of many thousand entries is a few MB of XML at most.
	const Reply reply = send(access, "PROPFIND", path, {}, -1, -1, 32ll << 20, "Depth: 1\r\n");
	if (!reply.error.isEmpty() || reply.status != 207) return std::nullopt;
	QList<Listed> out;
	QXmlStreamReader xml(reply.body);
	Listed item;
	QString href;
	bool inResponse = false;
	while (!xml.atEnd()) {
		xml.readNext();
		const QStringView name = xml.name();
		if (xml.isStartElement()) {
			if (name == u"response") {
				inResponse = true;
				item = Listed{};
				href.clear();
			} else if (inResponse && name == u"href") {
				href = xml.readElementText();
			} else if (inResponse && name == u"collection") {
				item.directory = true;
			} else if (inResponse && name == u"getcontentlength") {
				item.size = xml.readElementText().toLongLong();
			} else if (inResponse && name == u"getlastmodified") {
				item.modified = QDateTime::fromString(xml.readElementText(), Qt::RFC2822Date).toUTC();
			}
		} else if (xml.isEndElement() && name == u"response") {
			inResponse = false;
			QString decoded = QUrl::fromPercentEncoding(href.toUtf8());
			if (decoded.startsWith("http")) decoded = QUrl(decoded).path();
			while (decoded.size() > 1 && decoded.endsWith('/')) decoded.chop(1);
			// The folder itself is the first answer.
			if (QDir::cleanPath(decoded) == QDir::cleanPath(path)) continue;
			item.name = decoded.section('/', -1);
			if (!item.name.isEmpty()) out.append(item);
		}
	}
	if (xml.hasError()) return std::nullopt;
	return out;
}

namespace {
// An answer's head (status and headers) is never longer than this.
constexpr qsizetype HeadLimit = 64 * 1024;
// What an error answer's text may hold.
constexpr qint64 ErrorLimit = 64 * 1024;

// `bytes a-b/total` from a Content-Range header; false if it isn't one.
bool parseRange(const QByteArray &value, qint64 &start, qint64 &end, qint64 &total) {
	const QByteArray spec = value.trimmed();
	if (!spec.startsWith("bytes ")) return false;
	const qsizetype dash = spec.indexOf('-'), slash = spec.indexOf('/');
	if (dash < 0 || slash < dash) return false;
	bool a = false, b = false;
	start = spec.mid(6, dash - 6).toLongLong(&a);
	end = spec.mid(dash + 1, slash - dash - 1).toLongLong(&b);
	const QByteArray all = spec.mid(slash + 1);
	total = all == "*" ? -1 : all.toLongLong();
	return a && b && start >= 0 && end >= start;
}
} // namespace

Vault::Reply Vault::send(const Access &access, const QByteArray &method, const QString &path, const QByteArray &body,
						 qint64 first, qint64 last, qint64 limit, const QByteArray &headers, std::atomic<qint64> *sofar) {
	Reply reply;
	// A range asks for exactly its bytes; then no more than that is taken.
	const bool ranged = first >= 0 && last >= first;
	// A server that ignores the range sends the whole file: taken (and the
	// range cut from it) only if the whole fits the caller's limit.
	const qint64 wholeLimit = limit;
	if (ranged) limit = std::min(limit, last - first + 1);
#ifdef PD_DEV_HOOKS
	// Development: a slow network drive (PRIVATEDRIVE_QT_TEST_LATENCY_MS per
	// request), to test streaming against.
	static const int latency = qEnvironmentVariableIntValue("PRIVATEDRIVE_QT_TEST_LATENCY_MS");
	if (latency > 0) QThread::msleep(static_cast<unsigned long>(latency));
#endif
	QLocalSocket socket;
	socket.connectToServer(access.socket);
	if (!socket.waitForConnected(5000)) {
		reply.error = socket.errorString();
		return reply;
	}
	QByteArray request = method + " " + QUrl::toPercentEncoding(path, "/") + " HTTP/1.1\r\nHost: localhost\r\n";
	request += "Authorization: " + access.authorization + "\r\n";
	if (first >= 0) request += "Range: bytes=" + QByteArray::number(first) + "-" + (last >= 0 ? QByteArray::number(last) : QByteArray()) + "\r\n";
	if (method == "PUT") request += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
	request += headers;
	request += "Connection: close\r\n\r\n";
	socket.write(request);
	// A body is written out in full before the answer is read.
	for (qsizetype at = 0; at < body.size();) {
		const qint64 wrote = socket.write(body.constData() + at, std::min<qsizetype>(body.size() - at, 1 << 20));
		if (wrote < 0) {
			reply.error = socket.errorString();
			return reply;
		}
		at += wrote;
		while (socket.bytesToWrite() > (4 << 20))
			if (!socket.waitForBytesWritten(60000)) {
				reply.error = socket.errorString();
				return reply;
			}
	}
	while (socket.bytesToWrite() > 0)
		if (!socket.waitForBytesWritten(60000)) break;

	// The answer, read as it comes and never past what it may hold: its
	// head first, then a body of the length it says (chunks, or until the
	// end, when it says none).
	const auto more = [&socket] {
		return socket.bytesAvailable() > 0 || (socket.state() == QLocalSocket::ConnectedState && socket.waitForReadyRead(60000)) ||
			   socket.bytesAvailable() > 0;
	};
	QByteArray raw;
	qsizetype headEnd = -1;
	while (headEnd < 0) {
		if (!more()) break;
		raw += socket.read(HeadLimit);
		headEnd = raw.indexOf("\r\n\r\n");
		if (headEnd < 0 && raw.size() > HeadLimit) break;
	}
	if (headEnd < 0) {
		reply.error = QStringLiteral("No answer from the drive");
		return reply;
	}
	const QList<QByteArray> lines = raw.left(headEnd).split('\n');
	reply.status = lines.value(0).split(' ').value(1).toInt();
	bool chunked = false, hasRange = false;
	qint64 length = -1, rangeStart = 0, rangeEnd = 0, rangeTotal = -1;
	for (const QByteArray &line : lines.mid(1)) {
		const qsizetype colon = line.indexOf(':');
		if (colon < 0) continue;
		const QByteArray name = line.left(colon).trimmed().toLower();
		const QByteArray value = line.mid(colon + 1).trimmed();
		if (name == "transfer-encoding" && value.toLower().contains("chunked")) chunked = true;
		if (name == "content-length") {
			bool ok = false;
			length = value.toLongLong(&ok);
			if (!ok || length < 0) length = -1;
		}
		if (name == "content-range") hasRange = parseRange(value, rangeStart, rangeEnd, rangeTotal);
	}
	if (method == "HEAD") {
		reply.total = length;
		if (reply.status >= 400) reply.error = QStringLiteral("The drive answered %1").arg(reply.status);
		return reply;
	}
	const bool failed = reply.status >= 400;
	// What the body may hold: an error's text, the range asked for, or the
	// caller's limit. A server that ignored a range and sends the whole
	// file is taken only if the whole file fits.
	const bool rangeIgnored = reply.status == 200 && ranged;
	const qint64 cap = failed ? ErrorLimit : rangeIgnored ? wholeLimit : limit;
	if (!failed && length > cap) {
		reply.error = QStringLiteral("The file is larger than can be read here (%1 bytes)").arg(length);
		return reply;
	}
	QByteArray received = raw.mid(headEnd + 4);
	raw.clear();
	// Chunked framing adds a little per chunk; anything past this is more
	// than the body may be.
	const qint64 rawCap = chunked ? cap + cap / 8 + 4096 : (length >= 0 ? length : cap);
	while ((length < 0 || received.size() < length) && received.size() <= rawCap) {
		if (!more()) break;
		received += socket.read(std::max<qint64>(1, rawCap + 1 - received.size()));
		if (sofar) sofar->store(received.size());
	}
	if (received.size() > rawCap) {
		if (failed) {
			received.truncate(ErrorLimit);
		} else {
			reply.error = QStringLiteral("The drive sent more than it should have");
			return reply;
		}
	}
	reply.body = chunked ? dechunk(received) : received;
	if (!failed && length >= 0 && !chunked && reply.body.size() < length) {
		reply.error = QStringLiteral("The drive's answer was cut short");
		reply.body.clear();
		return reply;
	}
	if (!failed && reply.body.size() > cap) {
		reply.error = QStringLiteral("The file is larger than can be read here");
		reply.body.clear();
		return reply;
	}
	if (reply.status == 206) {
		// The bytes asked for, from where they were asked for.
		if (!hasRange || (ranged && (rangeStart != first || rangeEnd > last)) ||
			reply.body.size() != rangeEnd - rangeStart + 1) {
			reply.error = QStringLiteral("The drive's answer didn't match the bytes asked for");
			reply.body.clear();
			return reply;
		}
		reply.total = rangeTotal;
	} else if (reply.status == 200) {
		reply.total = reply.body.size();
		// The range was ignored: the bytes asked for, cut from the whole.
		if (ranged) reply.body = reply.body.mid(first, last - first + 1);
	}
	if (failed) {
		reply.error = QStringLiteral("The drive answered %1").arg(reply.status);
		// Why, when a container's or an archive's reader says (rclone's
		// answers are only the status in words).
		const QString why = QString::fromUtf8(reply.body).trimmed();
		if (reply.status == 500 && !why.isEmpty() && why.size() <= 300 && !why.contains('<') && !why.contains('\n') &&
			why != "Internal Server Error")
			reply.error = why.at(0).toUpper() + why.mid(1);
	}
	return reply;
}

// ---- Read-ahead -------------------------------------------------------------

namespace {
// Blocks fetched after the one read: 8 MiB, several seconds of most video,
// to cover a network drive's latency.
constexpr int Ahead = 8;
// Fetches at once for one file.
constexpr int AtOnce = 4;
// Blocks kept in memory for one file (48 MiB; Quick Preview reads one file
// at a time).
constexpr int Kept = 48;
// A block that failed is tried this many times before the read fails.
constexpr int Tries = 3;

// Never destroyed: quitting doesn't wait for a fetch from a slow network.
QThreadPool &fetchers() {
	static QThreadPool *pool = [] {
		auto *made = new QThreadPool;
		made->setMaxThreadCount(12);
		return made;
	}();
	return *pool;
}
} // namespace

// What the device and its fetches share: fetches outlive a device closed
// while they run, and their blocks are then dropped.
struct Vault::Device::Shared {
	Access access;
	QString path;
	qint64 size = 0;
	QMutex lock;
	QWaitCondition arrived;
	QHash<qint64, QByteArray> blocks;
	QList<qint64> order; // least recently used first
	QSet<qint64> fetching;
	QHash<qint64, int> failures;
	qint64 reading = 0; // the block last read: eviction keeps what's near it
	bool closed = false;

	qint64 count() const { return (size + BlockSize - 1) / BlockSize; }

	// Fetch a block unless it's here, on its way, or past the end. Locked.
	void want(const std::shared_ptr<Shared> &self, qint64 index) {
		if (closed || index < 0 || index >= count() || blocks.contains(index) || fetching.contains(index)) return;
		if (failures.value(index) >= Tries) return;
		fetching.insert(index);
		fetchers().start([self, index] {
			const qint64 first = index * BlockSize;
			const Reply reply = get(self->access, self->path, first, qMin(first + BlockSize, self->size) - 1);
			QMutexLocker locked(&self->lock);
			self->fetching.remove(index);
			if (!self->closed) {
				if (reply.error.isEmpty() && !reply.body.isEmpty()) {
					self->blocks.insert(index, reply.body);
					self->order.removeAll(index);
					self->order.append(index);
					self->evict();
				} else {
					self->failures[index] += 1;
				}
			}
			self->arrived.wakeAll();
		});
	}

	// Fetches running for this file stay under AtOnce; read-ahead waits.
	void wantAhead(const std::shared_ptr<Shared> &self, qint64 from) {
		for (qint64 index = from; index < from + Ahead && index < count(); ++index) {
			if (fetching.size() >= AtOnce) break;
			want(self, index);
		}
	}

	// Over the budget: the least recently used blocks go, never the ones
	// just around the reading position.
	void evict() {
		while (blocks.size() > Kept && !order.isEmpty()) {
			qsizetype at = 0;
			while (at < order.size() && std::abs(order.at(at) - reading) <= Ahead) ++at;
			if (at >= order.size()) break;
			blocks.remove(order.takeAt(at));
		}
	}
};

Vault::Device::Device(Access access, QString path, qint64 size, QObject *parent)
	: QIODevice(parent), m_access(std::move(access)), m_path(std::move(path)), m_size(size) {}

Vault::Device::~Device() { abort(); }

void Vault::Device::abort() {
	if (!m_shared) return;
	QMutexLocker locked(&m_shared->lock);
	m_shared->closed = true;
	m_shared->blocks.clear();
	m_shared->order.clear();
	m_shared->arrived.wakeAll();
}

qint64 Vault::Device::measure(const Access &access, const QString &path) {
	const Reply probe = get(access, path, 0, 0);
	return probe.error.isEmpty() ? probe.total : -1;
}

bool Vault::Device::open(OpenMode mode) {
	if (mode & WriteOnly || m_size < 0) return false;
	m_shared = std::make_shared<Shared>();
	m_shared->access = m_access;
	m_shared->path = m_path;
	m_shared->size = m_size;
	{
		// The start, and the end (where many videos keep their index).
		QMutexLocker locked(&m_shared->lock);
		m_shared->want(m_shared, 0);
		m_shared->want(m_shared, m_shared->count() - 1);
		m_shared->wantAhead(m_shared, 1);
	}
	return QIODevice::open(mode | QIODevice::Unbuffered);
}

qint64 Vault::Device::readData(char *data, qint64 maxSize) {
	if (pos() >= m_size) return -1;
	qint64 copied = 0;
	QMutexLocker locked(&m_shared->lock);
	if (m_shared->closed) return -1;
	while (copied < maxSize && pos() + copied < m_size) {
		const qint64 at = pos() + copied;
		const qint64 index = at / BlockSize;
		m_shared->reading = index;
		m_shared->want(m_shared, index);
		m_shared->wantAhead(m_shared, index + 1);
		// Waits for the block (woken by every fetch that ends).
		while (!m_shared->blocks.contains(index)) {
			if (m_shared->failures.value(index) >= Tries) return copied > 0 ? copied : -1;
			if (!m_shared->fetching.contains(index)) m_shared->want(m_shared, index);
			m_shared->arrived.wait(&m_shared->lock, 1000);
			if (m_shared->closed) return -1;
		}
		const QByteArray &bytes = m_shared->blocks[index];
		m_shared->order.removeAll(index);
		m_shared->order.append(index);
		const qint64 offset = at % BlockSize;
		const qint64 take = qMin<qint64>(maxSize - copied, bytes.size() - offset);
		if (take <= 0) break;
		memcpy(data + copied, bytes.constData() + offset, size_t(take));
		copied += take;
		if (m_sofar) m_sofar->store(std::max(m_sofar->load(), pos() + copied));
	}
	return copied > 0 ? copied : -1;
}

#ifdef PD_DEV_HOOKS
#include <QTemporaryDir>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <thread>

QStringList Vault::checkReplies() {
	QStringList problems;
	QTemporaryDir dir(QStringLiteral("/tmp/pd-v-XXXXXX"));
	const QByteArray path = (dir.path() + "/s").toUtf8();
	const int server = ::socket(AF_UNIX, SOCK_STREAM, 0);
	sockaddr_un address{};
	address.sun_family = AF_UNIX;
	strncpy(address.sun_path, path.constData(), sizeof(address.sun_path) - 1);
	if (::bind(server, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || ::listen(server, 4) != 0) {
		::close(server);
		return {QStringLiteral("no test socket")};
	}
	const Access access{QString::fromUtf8(path), "Basic x"};
	// One connection answered with `answer`, then (when `endless`) bytes for
	// as long as the reader reads.
	const auto serve = [server](QByteArray answer, bool endless) {
		return std::thread([server, answer, endless] {
			const int client = ::accept(server, nullptr, nullptr);
			if (client < 0) return;
			char request[4096];
			(void)::read(client, request, sizeof(request));
			(void)::write(client, answer.constData(), size_t(answer.size()));
			if (endless) {
				const QByteArray more(1 << 16, 'x');
				while (::write(client, more.constData(), size_t(more.size())) > 0) {
				}
			}
			::close(client);
		});
	};
	struct Case {
		const char *name;
		QByteArray answer;
		bool endless;
		qint64 first, last, limit;
		bool ok;
		QByteArray body;
	};
	const QByteArray ten = "0123456789";
	const QList<Case> cases{
		{"a range", "HTTP/1.1 206 Partial\r\nContent-Range: bytes 2-4/10\r\nContent-Length: 3\r\n\r\n234", false, 2, 4, ReadLimit, true, "234"},
		{"a range ignored, the file small", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n" + ten, false, 2, 4, 100, true, "234"},
		{"a range ignored, the file too large", "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\n\r\n", false, 0, 9, 100, false, {}},
		{"a range not asked for", "HTTP/1.1 206 Partial\r\nContent-Range: bytes 0-2/10\r\nContent-Length: 3\r\n\r\n012", false, 2, 4, ReadLimit, false, {}},
		{"a range longer than it says", "HTTP/1.1 206 Partial\r\nContent-Range: bytes 2-4/10\r\nContent-Length: 5\r\n\r\n23456", false, 2, 4, ReadLimit, false, {}},
		{"a body cut short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n01234", false, -1, -1, 100, false, {}},
		{"a body larger than the limit", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n" + ten, false, -1, -1, 5, false, {}},
		{"a body that never ends", "HTTP/1.1 200 OK\r\n\r\n", true, -1, -1, 1 << 20, false, {}},
		{"chunks", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\n0123\r\n6\r\n456789\r\n0\r\n\r\n", false, -1, -1, 100, true, ten},
		{"endless chunks", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", true, -1, -1, 1 << 20, false, {}},
		{"an enormous error", "HTTP/1.1 500 Error\r\n\r\n", true, -1, -1, ReadLimit, false, {}},
		{"a head that never ends", "HTTP/1.1 200 OK\r\nX: ", true, -1, -1, ReadLimit, false, {}},
	};
	for (const Case &test : cases) {
		std::thread answering = serve(test.answer, test.endless);
		const Reply reply = get(access, "/f", test.first, test.last, test.limit);
		answering.join();
		const bool ok = reply.error.isEmpty();
		if (ok != test.ok || (ok && reply.body != test.body))
			problems << QStringLiteral("%1: %2 %3").arg(test.name, ok ? "read" : reply.error, QString::fromLatin1(reply.body.left(20)));
		if (reply.body.size() > std::max<qint64>(test.limit, 64 * 1024)) problems << QStringLiteral("%1: kept %2 bytes").arg(test.name).arg(reply.body.size());
	}
	::close(server);
	return problems;
}
#endif
