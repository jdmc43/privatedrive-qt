#include "Protection.h"

#include "Platform.h"
#include "Theme.h"

#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QUrl>

using namespace Theme;

namespace {

// Where a vault is, readably: "Google Drive", "my-server:/vaults/main",
// "/Volumes/External/vault".
QString vaultPlace(const QJsonObject &drive) {
	const QString backend = drive.value("backend").toString();
	const QString location = drive.value("location").toString();
	const QString path = drive.value("path").toString();
	if (backend == "drive") return QObject::tr("Google Drive, folder %1").arg(path.isEmpty() ? "/" : path);
	if (backend == "dropbox") return QObject::tr("Dropbox, folder %1").arg(path.isEmpty() ? "/" : path);
	const QUrl url(location);
	if (url.isLocalFile()) return url.toLocalFile();
	return location.isEmpty() ? path : location;
}

} // namespace

QString Protection::containerPlace(const QJsonObject &container, const QJsonArray &drives, const QJsonArray &containers) {
	const QString path = container.value("path").toString();
	const QString id = container.value("drive").toString();
	if (id.isEmpty()) return path;
	for (const QJsonArray &places : {drives, containers})
		for (const QJsonValue &place : places)
			if (place.toObject().value("id").toString() == id)
				return QObject::tr("“%1”: %2").arg(place.toObject().value("name").toString(), path);
	return path;
}

Protection Protection::of(const QJsonObject &sdPath, const QJsonArray &drives, const QJsonArray &containers) {
	Protection protection;
	if (!sdPath.contains("Cloud")) {
		protection.where = Platform::thisComputer();
		protection.note = QObject::tr("A regular file on %1, outside any encrypted drive: stored as it is, "
									  "readable by any app with access to your files.")
							  .arg(Platform::thisComputerInText());
		return protection;
	}
	const QString id = sdPath.value("Cloud").toObject().value("identifier").toString();
	for (const QJsonValue &value : drives) {
		const QJsonObject drive = value.toObject();
		if (drive.value("id").toString() != id) continue;
		if (!drive.value("encrypted").toBool(true)) {
			// Another computer's files, a share, a bucket: as they are there.
			protection.where = QObject::tr("“%1”, not encrypted").arg(drive.value("name").toString());
			protection.storedAt = vaultPlace(drive);
			protection.note = drive.value("mounted_at").toString().isEmpty()
								  ? QObject::tr("Stored as it is on that storage, not encrypted: anyone with access to "
												"it can read it. PrivateDrive reads it over the connection, into its "
												"memory only.")
								  : QObject::tr("Not encrypted, and mounted for other apps: every app on %1 can "
												"read it until you unmount it.")
										.arg(Platform::thisComputerInText());
			return protection;
		}
		protection.encrypted = true;
		protection.where = QObject::tr("Encrypted drive “%1”").arg(drive.value("name").toString());
		protection.storedAt = vaultPlace(drive);
		protection.contents = QStringLiteral("XSalsa20-Poly1305");
		protection.names = QStringLiteral("AES-256 (EME)");
		protection.note = drive.value("mounted_at").toString().isEmpty()
							  ? QObject::tr("Stored encrypted: the storage holds only encrypted names and contents. "
											"Shown here decrypted, in PrivateDrive's memory only; no other app sees it.")
							  : QObject::tr("Stored encrypted, but mounted for other apps: every app on %1 "
											"can read it decrypted until you unmount it.")
									.arg(Platform::thisComputerInText());
		return protection;
	}
	for (const QJsonValue &value : containers) {
		const QJsonObject container = value.toObject();
		if (container.value("id").toString() != id) continue;
		// A zip archive or a mailbox encrypts nothing: its files are as
		// protected as where it's kept.
		if (container.value("archive").toBool()) {
			const QString path = container.value("path").toString();
			const QString drive = container.value("drive").toString();
			const QJsonObject place = drive.isEmpty()
										  ? QJsonObject{{"Physical", QJsonObject{{"path", path}}}}
										  : QJsonObject{{"Cloud", QJsonObject{{"identifier", drive}, {"path", path}}}};
			protection = of(place, drives, containers);
			protection.where = QObject::tr("In “%1”: %2").arg(container.value("name").toString(), protection.where);
			if (protection.storedAt.isEmpty()) protection.storedAt = path;
			return protection;
		}
		protection.encrypted = true;
		const bool disk = container.value("disk").toBool();
		protection.where = (disk ? QObject::tr("%1 disk “%2”") : QObject::tr("%1 container “%2”"))
							   .arg(container.value("format").toString(), container.value("name").toString());
		protection.storedAt = containerPlace(container, drives, containers);
		protection.contents = container.value("encryption").toString();
		protection.names = QObject::tr("Inside the %1").arg(disk ? QObject::tr("disk") : QObject::tr("container"));
		protection.note = QObject::tr("Stored encrypted in the %1. Shown here decrypted, inside PrivateDrive's "
									  "memory only; nothing decrypted is written to disk.")
							  .arg(disk ? QObject::tr("disk") : QObject::tr("container"));
		return protection;
	}
	// A drive not listed (yet): still one of PrivateDrive's encrypted places.
	protection.encrypted = true;
	protection.where = QObject::tr("Encrypted drive");
	protection.note = QObject::tr("Stored encrypted; shown here decrypted, in PrivateDrive's memory only.");
	return protection;
}

ProtectionBadge::ProtectionBadge(QWidget *parent) : QWidget(parent) {
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	setObjectName("protectionBadge");
	connect(&notifier(), &Notifier::changed, this, qOverload<>(&QWidget::update));
}

void ProtectionBadge::setProtection(const Protection &protection) {
	m_encrypted = protection.encrypted;
	m_set = true;
	QString tip = protection.where;
	if (!protection.storedAt.isEmpty()) tip += "\n" + QObject::tr("Stored at: %1").arg(protection.storedAt);
	tip += "\n" + protection.note;
	setToolTip(tip);
	updateGeometry();
	update();
}

QString ProtectionBadge::text() const { return m_encrypted ? tr("Encrypted") : tr("Not encrypted"); }

QSize ProtectionBadge::sizeHint() const {
	QFont bold = font();
	bold.setPixelSize(11);
	bold.setWeight(QFont::DemiBold);
	return {QFontMetrics(bold).horizontalAdvance(text()) + 32, 20};
}

void ProtectionBadge::paintEvent(QPaintEvent *) {
	if (!m_set) return;
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QColor tone = m_encrypted ? Color::accent : Color::danger;
	const QRectF pill = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	QColor fill = tone;
	fill.setAlphaF(0.15);
	QColor rim = tone;
	rim.setAlphaF(0.5);
	painter.setPen(QPen(rim, 1));
	painter.setBrush(fill);
	painter.drawRoundedRect(pill, pill.height() / 2, pill.height() / 2);
	const QIcon lock = glyph(m_encrypted ? "lock-key" : "lock-key-open", tone, m_encrypted ? "fill" : "bold");
	lock.paint(&painter, QRect(8, (height() - 11) / 2, 11, 11));
	QFont bold = font();
	bold.setPixelSize(11);
	bold.setWeight(QFont::DemiBold);
	painter.setFont(bold);
	painter.setPen(tone);
	painter.drawText(QRect(23, 0, width() - 27, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
}
