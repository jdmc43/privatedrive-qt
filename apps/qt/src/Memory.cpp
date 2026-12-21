#include "Memory.h"

#include <QCoreApplication>
#include <QImage>

#include <chrono>
#include <cmath>

#if defined(Q_OS_MACOS)
#include <libproc.h>
#include <mach/mach.h>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>
#elif defined(Q_OS_LINUX)
#include <QDir>
#include <QFile>
#include <unistd.h>
#include <vector>
#endif

Budget &Budget::work() {
	static Budget budget(128ll << 20);
	return budget;
}

bool Budget::take(qint64 bytes, int waitMs) {
	if (bytes < 0 || bytes > m_limit) return false;
	std::unique_lock lock(m_lock);
	const bool fits = m_freed.wait_for(lock, std::chrono::milliseconds(waitMs), [&] { return m_used + bytes <= m_limit; });
	if (!fits) return false;
	m_used += bytes;
	m_peak = std::max(m_peak, m_used);
	return true;
}

void Budget::give(qint64 bytes) {
	{
		std::lock_guard lock(m_lock);
		m_used -= bytes;
	}
	m_freed.notify_all();
}

qint64 Budget::used() const {
	std::lock_guard lock(m_lock);
	return m_used;
}

qint64 Budget::peak() const {
	std::lock_guard lock(m_lock);
	return m_peak;
}

qint64 Memory::decodedBytes(const QSize &size) {
	if (!size.isValid() || size.isEmpty()) return -1;
	return qint64(size.width()) * qint64(size.height()) * 4;
}

qint64 Memory::decodeNeed(QImageReader &reader, const QSize &target) {
	const QSize size = reader.size();
	const qint64 full = decodedBytes(size);
	if (full < 0) return -1;
	const QByteArray format = reader.format().toLower();
	if (format != "jpeg" && format != "jpg") return full + (target.isValid() && target != size ? decodedBytes(target) : 0);
	int denom = 1;
	while (denom < 8 && size.width() / (denom * 2) >= target.width() && size.height() / (denom * 2) >= target.height())
		denom *= 2;
	const qint64 decoded = full / (qint64(denom) * denom);
	return decoded + (target.isValid() && target != size / denom ? decodedBytes(target) : 0);
}

Memory::Decoded Memory::decodeWithin(QImageReader &reader, qint64 maxBytes, int waitMs) {
	Decoded out;
	reader.setAutoTransform(true);
	out.size = reader.size();
	const qint64 full = decodedBytes(out.size);
	const QByteArray format = reader.format().toLower();
	qint64 hold = full;
	if (full < 0) {
		// A header that doesn't say how large: the most it may be.
		hold = Budget::work().limit();
	} else if (full > maxBytes && (format == "jpeg" || format == "jpg")) {
		// JPEG decodes at a half, a quarter or an eighth of full size
		// directly: the largest of those that fits.
		int denom = 2;
		while (denom < 8 && full / (qint64(denom) * denom) > maxBytes) denom *= 2;
		const QSize target = out.size / denom;
		reader.setScaledSize(target);
		hold = decodeNeed(reader, target);
	}
	// Other formats decode at full size whatever they're then scaled to:
	// shown at full size when that fits the budget, refused when it doesn't.
	if (hold > Budget::work().limit()) {
		out.tooLarge = true;
		return out;
	}
	Budget::Hold held(Budget::work(), hold, waitMs);
	if (!held) return out;
	out.image = reader.read();
	return out;
}

Memory::Footprint Memory::footprint(qint64 daemonPid) {
	Footprint out;
#if defined(Q_OS_MACOS)
	const auto of = [](pid_t pid) -> qint64 {
		rusage_info_v4 info{};
		if (proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>(&info)) != 0) return -1;
		return qint64(info.ri_phys_footprint);
	};
	out.app = of(getpid());
	if (daemonPid <= 0) return out;
	out.daemon = of(pid_t(daemonPid));
	// Everything below the daemon and this app but the daemon itself: drive
	// servers (rclone), terminals and their tools.
	qint64 helpers = 0;
	std::vector<pid_t> pending{getpid()};
	while (!pending.empty()) {
		const pid_t parent = pending.back();
		pending.pop_back();
		std::vector<pid_t> children(256);
		const int found = proc_listchildpids(parent, children.data(), int(children.size() * sizeof(pid_t)));
		for (int i = 0; i < found && i < int(children.size()); ++i) {
			const pid_t child = children[size_t(i)];
			if (child <= 0) continue;
			if (child != pid_t(daemonPid)) {
				const qint64 bytes = of(child);
				if (bytes > 0) helpers += bytes;
			}
			pending.push_back(child);
		}
	}
	out.helpers = helpers;
#elif defined(Q_OS_LINUX)
	// What each process alone holds in memory: its share of what it maps
	// (Pss, from /proc/<pid>/smaps_rollup), which counts shared libraries
	// once across processes rather than in each.
	const auto of = [](qint64 pid) -> qint64 {
		QFile file(QStringLiteral("/proc/%1/smaps_rollup").arg(pid));
		if (!file.open(QIODevice::ReadOnly)) return -1;
		for (const QByteArray &line : file.readAll().split('\n'))
			if (line.startsWith("Pss:")) return line.mid(4).trimmed().split(' ').value(0).toLongLong() * 1024;
		return -1;
	};
	// Children of a process, from each process's parent in /proc/<pid>/stat.
	const auto childrenOf = [](qint64 parent) {
		std::vector<qint64> found;
		for (const QString &name : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
			bool number = false;
			const qint64 pid = name.toLongLong(&number);
			if (!number) continue;
			QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
			if (!stat.open(QIODevice::ReadOnly)) continue;
			// "pid (name) state ppid …": the name may hold spaces and
			// parentheses, so fields count from its last ')'.
			const QByteArray line = stat.readAll();
			const QList<QByteArray> fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
			if (fields.size() > 1 && fields.at(1).toLongLong() == parent) found.push_back(pid);
		}
		return found;
	};
	out.app = of(getpid());
	if (daemonPid <= 0) return out;
	out.daemon = of(daemonPid);
	qint64 helpers = 0;
	std::vector<qint64> pending{getpid()};
	while (!pending.empty()) {
		const qint64 parent = pending.back();
		pending.pop_back();
		for (const qint64 child : childrenOf(parent)) {
			if (child != daemonPid) {
				const qint64 bytes = of(child);
				if (bytes > 0) helpers += bytes;
			}
			pending.push_back(child);
		}
	}
	out.helpers = helpers;
#else
	Q_UNUSED(daemonPid);
#endif
	return out;
}
