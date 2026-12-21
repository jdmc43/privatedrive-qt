#pragma once

#include <QImageReader>
#include <QString>
#include <QtGlobal>

#include <mutex>
#include <condition_variable>

// What this app lets itself take in memory beyond the files shown, counted
// in bytes. A budget is permission to allocate, not memory set aside: it is
// taken before reading or decoding, and given back after.
class Budget {
public:
	// Reads and decodes in progress (thumbnails, pictures for Quick
	// Preview): 128 MiB at once, shared by every window and worker.
	static Budget &work();

	// Takes `bytes` when there's room, waiting up to `waitMs` (call it on a
	// worker thread). False when it never fits (more than the whole budget)
	// or the wait ran out: then nothing is taken.
	bool take(qint64 bytes, int waitMs);
	void give(qint64 bytes);
	qint64 used() const;
	qint64 peak() const;
	qint64 limit() const { return m_limit; }

	// Taken while it lives (and given back however the work ends).
	class Hold {
	public:
		Hold() = default;
		Hold(Budget &budget, qint64 bytes, int waitMs) : m_budget(&budget), m_bytes(bytes) {
			if (!budget.take(bytes, waitMs)) m_budget = nullptr;
		}
		Hold(const Hold &) = delete;
		Hold &operator=(const Hold &) = delete;
		~Hold() {
			if (m_budget) m_budget->give(m_bytes);
		}
		explicit operator bool() const { return m_budget != nullptr; }

	private:
		Budget *m_budget = nullptr;
		qint64 m_bytes = 0;
	};

private:
	explicit Budget(qint64 limit) : m_limit(limit) {}
	const qint64 m_limit;
	mutable std::mutex m_lock;
	std::condition_variable m_freed;
	qint64 m_used = 0;
	qint64 m_peak = 0;
};

namespace Memory {
// The bytes a picture takes decoded (4 a pixel), from its header; -1 when
// the header doesn't say.
qint64 decodedBytes(const QSize &size);
// What decoding `reader`'s picture to `target` takes at its largest: JPEG
// decodes at a half, a quarter or an eighth of full size when that's still
// at least the target; other formats decode at full size, then scale.
qint64 decodeNeed(QImageReader &reader, const QSize &target);
// Decode `reader`'s picture, holding the decode in the work budget while it
// runs (waiting up to `waitMs` for room). A JPEG larger than `maxBytes` is
// decoded at a half, a quarter or an eighth of its size; another picture
// shows at full size when that fits the budget, and is too large (not
// decoded) when it doesn't.
struct Decoded {
	QImage image; // null when it couldn't be decoded
	bool tooLarge = false;
	QSize size;	  // as its header says
};
Decoded decodeWithin(QImageReader &reader, qint64 maxBytes, int waitMs);
// Every process this app runs (itself, the daemon and what it runs: drive
// servers, terminals), as Activity Monitor counts them; -1 where unknown.
struct Footprint {
	qint64 app = -1;
	qint64 daemon = -1;
	qint64 helpers = -1;
};
Footprint footprint(qint64 daemonPid);
} // namespace Memory
