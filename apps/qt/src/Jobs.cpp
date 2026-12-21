#include "Jobs.h"

#include "Theme.h"
#include "Widgets.h"

#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QStyle>
#include <QVBoxLayout>

using namespace Theme;

// A progress bar as they were drawn then: a sunk track, a glossy fill.
class Bar : public QWidget {
public:
	explicit Bar(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(8); }
	void setFraction(double fraction) {
		if (fraction == m_fraction) return;
		m_fraction = fraction;
		update();
	}
protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const QRectF track = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		painter.setPen(QPen(dark() ? QColor(0x0b0b10) : QColor(0xb4b5bf), 1));
		painter.setBrush(dark() ? QColor(0x15161d) : QColor(0xe4e4e9));
		painter.drawRoundedRect(track, 4, 4);
		if (m_fraction < 0) return;
		QRectF filled = track;
		filled.setWidth(qMax(8.0, track.width() * qBound(0.0, m_fraction, 1.0)));
		paintSelection(painter, filled, 4);
	}
private:
	double m_fraction = 0;
};

namespace {

// The jobs a person starts here; the daemon's own (browsing, thumbnails)
// aren't listed.
bool listed(const QString &type) {
	static const QStringList shown{"vault_transfer", "vault_delete", "file_copy", "delete"};
	return shown.contains(type);
}

QString bytes(double value) { return QLocale().formattedDataSize(qint64(value), 1, QLocale::DataSizeSIFormat); }

} // namespace

JobsPanel::JobsPanel(QWidget *parent) : QFrame(parent) {
	setWindowFlags(Qt::Popup | Qt::FramelessWindowHint);
	setAttribute(Qt::WA_TranslucentBackground);
	setFixedWidth(340);
	auto *column = new QVBoxLayout(this);
	column->setContentsMargins(16, 14, 16, 14);
	column->setSpacing(10);
	auto *heading = new QLabel(tr("Jobs"));
	heading->setObjectName("heading");
	column->addWidget(heading);
	m_rows = new QVBoxLayout;
	m_rows->setSpacing(12);
	column->addLayout(m_rows);
	rebuild();
}

QString JobsPanel::titleOf(const QString &type, const QJsonObject &progress) {
	const QJsonObject shown = progress.value("metadata").toObject();
	const QString name = shown.value("name").toString();
	const int items = shown.value("items").toInt(1);
	const QString what = items > 1 ? tr("%1 items").arg(items) : QStringLiteral("“%1”").arg(name);
	const QString drive = shown.value("drive").toString();
	if (type == "vault_delete") return drive.isEmpty() ? tr("Deleting %1").arg(what) : tr("Deleting %1 from %2").arg(what, drive);
	if (type == "vault_transfer") {
		const QString direction = shown.value("direction").toString();
		const bool moving = shown.value("moving").toBool();
		if (direction == "upload") return tr("%1 %2 to %3").arg(moving ? tr("Moving") : tr("Uploading"), what, drive);
		if (direction == "download") return tr("%1 %2 from %3").arg(moving ? tr("Moving") : tr("Downloading"), what, drive);
		return tr("%1 %2").arg(moving ? tr("Moving") : tr("Copying"), what);
	}
	if (type == "file_copy") return tr("Copying files");
	if (type == "delete") return tr("Moving to the Trash");
	return type;
}

void JobsPanel::handle(const QString &type, const QJsonObject &payload) {
	const QString id = payload.value("job_id").toString();
	if (id.isEmpty()) return;
	if (!m_jobs.contains(id) && !listed(payload.value("job_type").toString())) return;
	Job &job = m_jobs[id];
	if (!m_order.contains(id)) m_order.prepend(id);
	if (job.type.isEmpty()) job.type = payload.value("job_type").toString();
	if (type == "JobProgress") {
		const QJsonObject generic = payload.value("generic_progress").toObject();
		job.title = titleOf(job.type, generic);
		job.progress = payload.value("progress").toDouble(-1);
		const QJsonObject completion = generic.value("completion").toObject();
		QStringList parts;
		if (completion.value("total_bytes").toDouble() > 0)
			parts << tr("%1 of %2").arg(bytes(completion.value("bytes_completed").toDouble()), bytes(completion.value("total_bytes").toDouble()));
		if (completion.value("total").toDouble() > 1)
			parts << tr("%1 of %2 items").arg(completion.value("completed").toInt()).arg(completion.value("total").toInt());
		const double rate = generic.value("performance").toObject().value("rate").toDouble();
		if (rate > 0) parts << tr("%1/s").arg(bytes(rate));
		job.detail = parts.join(" · ");
		job.state = "running";
	} else if (type == "JobQueued" || type == "JobStarted") {
		if (job.title.isEmpty()) job.title = titleOf(job.type, {});
		job.state = "running";
	} else {
		job.state = type == "JobCompleted" ? "completed" : type == "JobFailed" ? "failed" : "cancelled";
		job.progress = type == "JobCompleted" ? 1 : job.progress;
		if (type == "JobFailed") job.detail = payload.value("error").toString();
		emit finished(job.type);
	}
	while (m_order.size() > 8) {
		const QString gone = m_order.takeLast();
		m_jobs.remove(gone);
		if (const Row row = m_rowOf.take(gone); row.widget) row.widget->deleteLater();
	}
	rebuild();
	emit changed();
}

int JobsPanel::running() const {
	int count = 0;
	for (const Job &job : m_jobs) count += job.state == "running";
	return count;
}

void JobsPanel::rebuild() {
	if (!m_none) {
		m_none = new QLabel(tr("Nothing running"));
		m_none->setObjectName("smallNote");
		m_rows->addWidget(m_none);
	}
	m_none->setVisible(m_order.isEmpty());
	for (int at = 0; at < m_order.size(); ++at) {
		const QString &id = m_order.at(at);
		const Job &job = m_jobs.value(id);
		Row &row = m_rowOf[id];
		if (!row.widget) {
			row.widget = new QWidget;
			auto *lines = new QVBoxLayout(row.widget);
			lines->setContentsMargins(0, 0, 0, 0);
			lines->setSpacing(4);
			auto *top = new QHBoxLayout;
			row.title = new QLabel;
			row.title->setObjectName("rowTitle");
			top->addWidget(row.title, 1);
			row.stop = new RaisedButton(glyph("x", Color::inkDull, "bold"));
			row.stop->setFixedSize(20, 20);
			row.stop->setToolTip(tr("Stop"));
			connect(row.stop, &QAbstractButton::clicked, this, [this, id] { emit cancel(id); });
			top->addWidget(row.stop);
			lines->addLayout(top);
			row.bar = new Bar;
			lines->addWidget(row.bar);
			row.detail = new QLabel;
			row.detail->setWordWrap(true);
			lines->addWidget(row.detail);
		}
		// Newest first, under the heading's note.
		if (m_rows->indexOf(row.widget) != at + 1) m_rows->insertWidget(at + 1, row.widget);
		row.title->setText(job.title.isEmpty() ? job.type : job.title);
		row.stop->setVisible(job.state == "running");
		row.bar->setFraction(job.state == "running" ? job.progress : job.state == "completed" ? 1.0 : 0.0);
		row.detail->setText(job.state == "running"	   ? job.detail
							: job.state == "completed" ? tr("Done")
							: job.state == "failed"	   ? tr("Failed: %1").arg(job.detail)
													   : tr("Stopped"));
		const QString look = job.state == "failed" ? "rowFailed" : "rowDetail";
		if (row.detail->objectName() != look) {
			row.detail->setObjectName(look);
			row.detail->style()->unpolish(row.detail);
			row.detail->style()->polish(row.detail);
		}
	}
	adjustSize();
}

void JobsPanel::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF panel = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	painter.setPen(QPen(dark() ? QColor(0x0b0b10) : QColor(0xb4b5bf), 1));
	painter.setBrush(Color::menu);
	painter.drawRoundedRect(panel, 10, 10);
}
