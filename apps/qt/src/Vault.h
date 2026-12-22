#pragma once

#include <memory>

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QIODevice>
#include <QString>

#include <atomic>
#include <functional>
#include <optional>

class Daemon;

// Reading files in an opened drive: the drive's socket and password come
// from the daemon (drives.access, which answers only this app), then plain
// HTTP over that socket.
namespace Vault {

struct Access {
	QString socket;
	QByteArray authorization;
};

// The drive's access, asked once and kept while it's open.
void access(Daemon *daemon, const QString &driveId, std::function<void(std::optional<Access>, const QString &error)> done);
// The drive closed (or is closing): its access goes, and so does any
// answer still on its way, which belongs to an opening that's over.
void forget(const QString &driveId);
// Which opening of the drive this is: it changes when the drive is
// forgotten, so work begun for an earlier opening can tell it's stale.
quint64 generation(const QString &driveId);

struct Reply {
	int status = 0;
	QByteArray body;
	qint64 total = -1; // the whole file's size, from Content-Range or Content-Length
	QString error;
};

// What a whole-file read takes at most, unless the caller says otherwise.
constexpr qint64 ReadLimit = 64 * 1024 * 1024;

// What's in a folder of the drive, blocking (a WebDAV PROPFIND of depth
// 1): nothing when it can't be listed.
struct Listed {
	QString name;
	bool directory = false;
	qint64 size = 0;
	QDateTime modified;
};
std::optional<QList<Listed>> list(const Access &access, const QString &folder);

// One GET, blocking: for a worker thread. `first` and `last` ask for a
// byte range (inclusive); -1 for the whole file. The answer holds no more
// than the range, or `limit` bytes; one that would is refused (an error)
// rather than read, as is one that doesn't match the range asked for or
// ends early.
// `sofar` is told how many bytes have come.
Reply get(const Access &access, const QString &path, qint64 first = -1, qint64 last = -1, qint64 limit = ReadLimit,
		  std::atomic<qint64> *sofar = nullptr);
// Any request (HEAD to ask whether a file is there, PUT to write one), blocking.
Reply send(const Access &access, const QByteArray &method, const QString &path, const QByteArray &body = {},
		   qint64 first = -1, qint64 last = -1, qint64 limit = ReadLimit, const QByteArray &headers = {},
		   std::atomic<qint64> *sofar = nullptr);

#ifdef PD_DEV_HOOKS
// Development: answers a fake drive gives that break the rules (a range
// ignored or wrong, a body too long, cut short or never ending, an
// enormous error), each read as `get` would; the problems found, or none.
QStringList checkReplies();
#endif

// A file in a drive as a random-access device, for the video player.
//
// A player reads a file in many small pieces (an MP4's structure 4 and 8
// bytes at a time), and each trip to a drive costs far more than the
// piece: the network, for Google Drive. So the file is fetched in 1 MiB
// blocks kept in memory, the blocks after a read are fetched ahead,
// several at once, and a block is fetched once however many reads want it
// (as the Tauri app's vault_blocks). The end of the file is fetched at the
// start, where many videos keep their index. Nothing is written anywhere.
class Device : public QIODevice {
public:
	// The file's size, as `open` found it (from a first look made off the
	// window's thread: see `measure`).
	Device(Access access, QString path, qint64 size, QObject *parent = nullptr);
	~Device() override;
	// How long the file is (one small request); -1 when it can't be read.
	static qint64 measure(const Access &access, const QString &path);
	bool open(OpenMode mode) override;
	bool isSequential() const override { return false; }
	qint64 size() const override { return m_size; }
	// Told how far into the file has been read.
	void setSofar(std::shared_ptr<std::atomic<qint64>> sofar) { m_sofar = std::move(sofar); }
	// Reads end now (a read waiting on the network fails), and the blocks
	// are dropped.
	void abort();

protected:
	qint64 readData(char *data, qint64 maxSize) override;
	qint64 writeData(const char *, qint64) override { return -1; }

private:
	struct Shared;
	Access m_access;
	QString m_path;
	qint64 m_size = -1;
	std::shared_ptr<Shared> m_shared;
	std::shared_ptr<std::atomic<qint64>> m_sofar;
};

} // namespace Vault
