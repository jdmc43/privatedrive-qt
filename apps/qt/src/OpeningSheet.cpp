#include "OpeningSheet.h"

#include "Rpc.h"
#include "Theme.h"

#include <QApplication>
#include <QDateTime>
#include <QFontMetrics>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QProgressBar>
#include <QTimer>
#include <QStringList>
#include <QVBoxLayout>

using namespace Theme;

namespace {
QString size(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); }
} // namespace

void Rate::reset() { *this = Rate(); }

void Rate::add(qint64 sofar) {
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (m_lastAt > 0 && now > m_lastAt && sofar >= m_last) {
		const double rate = double(sofar - m_last) * 1000 / double(now - m_lastAt);
		m_rate = m_rate <= 0 ? rate : m_rate * 0.8 + rate * 0.2;
	}
	m_last = sofar;
	m_lastAt = now;
}

QString Rate::words(qint64 done, qint64 total) const {
	QStringList words;
	words << (total > 0 ? QObject::tr("%1 of %2").arg(size(done), size(total)) : size(done));
	if (m_rate > 1000) {
		words << QObject::tr("%1 a second").arg(size(qint64(m_rate)));
		const qint64 left = total > done ? qint64(double(total - done) / m_rate) : 0;
		if (left >= 90) words << QObject::tr("about %1 minutes left").arg((left + 30) / 60);
		else if (left >= 5) words << QObject::tr("about %1 seconds left").arg((left + 4) / 5 * 5);
	}
	return words.join(QStringLiteral(", "));
}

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
			const qint64 fetched = opening.value("fetched").toInteger();
			const qint64 done = opening.value("done").toInteger(), total = opening.value("total").toInteger();
			self->m_rate.add(fetched);
			if (total > 0)
				return emit self->changed(tr("Reading its list of files"), self->m_rate.words(done, total), double(done) / double(total));
			emit self->changed(tr("Finding its list of files"),
							   fetched > 0 ? tr("%1 from the drive").arg(self->m_rate.words(fetched, 0)) : QString(), -1);
		});
	});
}

void OpeningProgress::start() {
	m_rate.reset();
	m_timer->start();
}

void OpeningProgress::stop() { m_timer->stop(); }

OpeningSheet::OpeningSheet(Daemon *daemon, const QString &name, QWidget *parent)
	: Sheet(parent, tr("Opening “%1”").arg(QFontMetrics(QApplication::font()).elidedText(name, Qt::ElideMiddle, 260)), {}, {}) {
	setAttribute(Qt::WA_DeleteOnClose);
	setAcceptVisible(false);
	setMinimumWidth(480);
	// Each line has its place from the start: none grows the sheet, or is
	// cut off by it, as the words change.
	auto *rows = new QVBoxLayout;
	rows->setSpacing(8);
	auto *top = new QHBoxLayout;
	auto *stage = new QLabel(tr("Finding its list of files"));
	stage->setObjectName("sheetMessage");
	auto *percent = new QLabel;
	percent->setObjectName("sheetMessage");
	percent->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	percent->setMinimumWidth(QFontMetrics(percent->font()).horizontalAdvance("100%") + 12);
	top->addWidget(stage, 1);
	top->addWidget(percent);
	rows->addLayout(top);
	auto *bar = new QProgressBar;
	bar->setRange(0, 1000); // empty until how much there is is known
	bar->setTextVisible(false);
	bar->setFixedHeight(6);
	rows->addWidget(bar);
	auto *detail = new QLabel(QStringLiteral(" "));
	detail->setObjectName("caption");
	detail->setMinimumHeight(QFontMetrics(detail->font()).height() + 4);
	rows->addWidget(detail);
	rows->addSpacing(6);
	addContent(rows);
	fitContent();
	m_progress = new OpeningProgress(daemon, this);
	connect(m_progress, &OpeningProgress::changed, this, [=](const QString &text, const QString &how, double part) {
		stage->setText(text);
		detail->setText(how.isEmpty() ? QStringLiteral(" ") : how);
		percent->setText(part < 0 ? QString() : QStringLiteral("%1%").arg(int(part * 100)));
		bar->setValue(part < 0 ? 0 : int(part * 1000));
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
