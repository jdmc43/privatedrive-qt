#include "OpeningSheet.h"

#include "Rpc.h"
#include "Theme.h"

#include <QDateTime>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QProgressBar>
#include <QTimer>
#include <QVBoxLayout>

using namespace Theme;

OpeningProgress::OpeningProgress(Daemon *daemon, QObject *parent) : QObject(parent), m_daemon(daemon), m_timer(new QTimer(this)) {
	m_timer->setInterval(350);
	connect(m_timer, &QTimer::timeout, this, [this] {
		if (std::exchange(m_asking, true)) return;
		QPointer<OpeningProgress> self(this);
		Rpc::query(m_daemon, "containers.opening", {}, QJsonObject{}, [self](const QJsonValue &result, const QString &) {
			if (!self) return;
			self->m_asking = false;
			const QJsonObject opening = result.toObject().value("opening").toObject();
			if (opening.isEmpty() || !self->m_timer->isActive()) return;
			const auto size = [](qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); };
			const qint64 fetched = opening.value("fetched").toInteger();
			const qint64 done = opening.value("done").toInteger(), total = opening.value("total").toInteger();
			const qint64 now = QDateTime::currentMSecsSinceEpoch();
			if (self->m_lastAt > 0 && now > self->m_lastAt) {
				const double rate = double(fetched - self->m_last) * 1000 / double(now - self->m_lastAt);
				self->m_rate = self->m_rate <= 0 ? rate : self->m_rate * 0.7 + rate * 0.3;
			}
			self->m_last = fetched;
			self->m_lastAt = now;
			QString text = total > 0 ? tr("Reading its list of files: %1 of %2").arg(size(done), size(total)) : tr("Reading what it holds…");
			if (fetched > 0) text += "\n" + tr("%1 from the drive").arg(size(fetched));
			if (fetched > 0 && self->m_rate > 1000) text += tr(", %1 a second").arg(size(qint64(self->m_rate)));
			emit self->changed(text, total > 0 ? double(done) / double(total) : -1);
		});
	});
}

void OpeningProgress::start() {
	m_last = m_lastAt = 0;
	m_rate = 0;
	m_timer->start();
}

void OpeningProgress::stop() { m_timer->stop(); }

OpeningSheet::OpeningSheet(Daemon *daemon, const QString &name, QWidget *parent)
	: Sheet(parent, tr("Opening “%1”").arg(name), tr("Reading what it holds…"), {}) {
	setAttribute(Qt::WA_DeleteOnClose);
	setAcceptVisible(false);
	auto *bar = new QProgressBar;
	bar->setRange(0, 0);
	bar->setTextVisible(false);
	bar->setFixedHeight(6);
	bar->setObjectName("openingBar");
	auto *rows = new QVBoxLayout;
	rows->addWidget(bar);
	addContent(rows);
	setMinimumWidth(420);
	m_progress = new OpeningProgress(daemon, this);
	connect(m_progress, &OpeningProgress::changed, this, [this, bar](const QString &text, double part) {
		setMessage(text);
		bar->setRange(0, part < 0 ? 0 : 1000);
		if (part >= 0) bar->setValue(int(part * 1000));
	});
	m_progress->start();
	connect(this, &QDialog::rejected, this, [this, daemon] {
		if (!m_finished) Rpc::action(daemon, "containers.cancel", {}, QJsonObject{}, [](const QJsonValue &, const QString &) {});
	});
}

void OpeningSheet::finish() {
	m_finished = true;
	m_progress->stop();
	accept();
}
