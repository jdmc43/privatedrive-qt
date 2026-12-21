#include "Intake.h"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QImage>
#include <QMimeData>
#include <QRegularExpression>
#include <QUrl>

namespace {

// "2026-12-15 at 10.04.05", as macOS names screenshots.
QString stamp() { return QDateTime::currentDateTime().toString("yyyy-MM-dd 'at' HH.mm.ss"); }

// A file name from a title or address, without what file names can't hold.
QString cleanName(QString text) {
	text.replace(QRegularExpression("\\s*:\\s*"), " - ");
	text.replace(QRegularExpression("[/\\\\\\x0]"), "-");
	text = text.simplified().left(120);
	return text.isEmpty() ? QStringLiteral("Link") : text;
}

bool isWebAddress(const QString &text) {
	static const QRegularExpression web("^https?://\\S+$", QRegularExpression::CaseInsensitiveOption);
	return web.match(text.trimmed()).hasMatch();
}

QString extensionOf(const QString &mime) {
	static const QHash<QString, QString> extensions{{"image/png", "png"},	{"image/jpeg", "jpg"}, {"image/gif", "gif"},
													{"image/webp", "webp"}, {"image/heic", "heic"}, {"image/tiff", "tiff"},
													{"image/svg+xml", "svg"}};
	return extensions.value(mime, "img");
}

} // namespace

QList<Intake::Item> Intake::fromMime(const QMimeData *data) {
	QList<Item> items;
	if (!data) return items;
	QStringList paths;
	for (const QUrl &url : data->urls())
		if (url.isLocalFile()) paths << url.toLocalFile();
	if (!paths.isEmpty()) {
		Item files;
		files.kind = Item::Files;
		files.paths = paths;
		return {files};
	}
	QString address;
	for (const QUrl &url : data->urls())
		if (url.scheme() == "http" || url.scheme() == "https") {
			address = url.toString();
			break;
		}
	// An image, in the bytes it came in when they're there.
	for (const QString &mime : {QStringLiteral("image/png"), QStringLiteral("image/jpeg"), QStringLiteral("image/gif"),
								QStringLiteral("image/webp")})
		if (data->hasFormat(mime) && !data->data(mime).isEmpty()) {
			Item image;
			image.kind = Item::Image;
			image.mime = mime;
			image.data = data->data(mime);
			image.url = address;
			return {image};
		}
	if (data->hasImage()) {
		const QImage picture = qvariant_cast<QImage>(data->imageData());
		QByteArray png;
		QBuffer buffer(&png);
		if (!picture.isNull() && buffer.open(QIODevice::WriteOnly) && picture.save(&buffer, "PNG")) {
			Item image;
			image.kind = Item::Image;
			image.mime = "image/png";
			image.data = png;
			image.url = address;
			return {image};
		}
	}
	if (!address.isEmpty()) {
		Item link;
		link.kind = Item::Link;
		link.url = address;
		// Its title, where browsers on Linux put it: "address\ntitle", in
		// UTF-16 (Firefox, Chromium) or UTF-8 (the older Netscape name).
		const auto titled = [&](const QString &lines) {
			if (lines.section('\n', 0, 0).trimmed() == address && link.name.isEmpty())
				link.name = lines.section('\n', 1, 1).trimmed();
		};
		if (const QByteArray moz = data->data(QStringLiteral("text/x-moz-url")); moz.size() >= 2)
			titled(QString::fromUtf16(reinterpret_cast<const char16_t *>(moz.constData()), moz.size() / 2));
		if (const QByteArray netscape = data->data(QStringLiteral("_NETSCAPE_URL")); !netscape.isEmpty())
			titled(QString::fromUtf8(netscape));
		return {link};
	}
	const QString text = data->text();
	if (!text.trimmed().isEmpty()) {
		Item item;
		item.kind = isWebAddress(text) ? Item::Link : Item::Text;
		if (item.kind == Item::Link) item.url = text.trimmed();
		else item.data = text.toUtf8();
		return {item};
	}
	if (data->hasHtml() && !data->html().trimmed().isEmpty()) {
		Item page;
		page.kind = Item::Html;
		page.data = data->html().toUtf8();
		return {page};
	}
	return items;
}

QString Intake::variant(const QString &name, int n) {
	if (n == 1) return name;
	const qsizetype dot = name.lastIndexOf('.');
	return dot > 0 ? QStringLiteral("%1 %2%3").arg(name.left(dot)).arg(n).arg(name.mid(dot))
				   : QStringLiteral("%1 %2").arg(name).arg(n);
}

QList<Intake::File> Intake::files(const QList<Item> &items, bool pasted) {
	const QString how = pasted ? QObject::tr("Pasted") : QObject::tr("Dropped");
	QList<File> out;
	for (const Item &item : items) {
		switch (item.kind) {
		case Item::Image: {
			// The name in its address when it looks like an image's
			// ("cat.jpg"); browsers otherwise call every copy "image.png".
			QString name = item.name;
			if (name.isEmpty() && !item.url.isEmpty()) {
				const QString last = QUrl::fromPercentEncoding(QUrl(item.url).path().section('/', -1).toUtf8());
				static const QRegularExpression image("\\.(png|jpe?g|gif|webp|heic|avif|bmp|tiff?|svg)$",
													  QRegularExpression::CaseInsensitiveOption);
				if (image.match(last).hasMatch() && last.size() <= 200 && !last.contains('\\')) name = last;
			}
			if (name.isEmpty()) name = QObject::tr("%1 image %2.%3").arg(how, stamp(), extensionOf(item.mime));
			out.append({name, item.data});
			break;
		}
		case Item::Link: {
			// An Internet shortcut: plain text browsers open on any system.
			QString title = item.name.trimmed();
			if (title.isEmpty()) title = QUrl(item.url).host();
			out.append({cleanName(title) + ".url", QStringLiteral("[InternetShortcut]\r\nURL=%1\r\n").arg(item.url.trimmed()).toUtf8()});
			break;
		}
		case Item::Text: out.append({QObject::tr("%1 text %2.txt").arg(how, stamp()), item.data}); break;
		case Item::Html: out.append({QObject::tr("%1 page %2.html").arg(how, stamp()), item.data}); break;
		case Item::Files:
		case Item::Promised: break;
		}
	}
	return out;
}

#if !defined(Q_OS_MACOS)
QList<Intake::Item> Intake::clipboard() { return fromMime(QApplication::clipboard()->mimeData()); }
QList<Intake::Item> Intake::dropped(const QMimeData *data) { return fromMime(data); }

// How many times the clipboard has changed hands, from the system's notice
// that it did (nothing is read): what another app copied after PrivateDrive
// copied files is what Paste takes.
long long Intake::clipboardChangeCount() {
	static long long changes = [] {
		QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged, [] { ++changes; });
		return 0LL;
	}();
	return changes;
}

#ifdef PD_DEV_HOOKS
// A test copy drawn offscreen has a clipboard of its own (Qt's, in the
// process), so the test's items go there; a copy on a desktop never writes
// to the person's clipboard.
bool Intake::putOnTestPasteboard(const QString &kind, const QString &value) {
	if (QGuiApplication::platformName() != QLatin1String("offscreen") ||
		qEnvironmentVariable("PRIVATEDRIVE_QT_TEST_PASTEBOARD").isEmpty())
		return false;
	auto *data = new QMimeData;
	if (kind == "text") {
		data->setText(value);
	} else if (kind == "html") {
		data->setHtml(value);
	} else if (kind == "files") {
		QList<QUrl> urls;
		for (const QString &path : value.split('|', Qt::SkipEmptyParts)) urls << QUrl::fromLocalFile(path);
		data->setUrls(urls);
	} else if (kind == "image" || kind == "tiff") {
		// As a browser's Copy Image gives it on Linux: the picture's PNG
		// bytes (and the address it came from, when there is one).
		const QImage image(value.section('|', 0, 0));
		QByteArray png;
		QBuffer buffer(&png);
		if (image.isNull() || !buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
			delete data;
			return false;
		}
		data->setData(QStringLiteral("image/png"), png);
		if (const QString address = value.section('|', 1); !address.isEmpty()) data->setUrls({QUrl(address)});
	} else if (kind == "link") {
		// As Firefox and Chromium give a link on Linux.
		const QString address = value.section('|', 0, 0);
		const QString lines = address + '\n' + value.section('|', 1);
		data->setUrls({QUrl(address)});
		data->setData(QStringLiteral("text/x-moz-url"),
					  QByteArray(reinterpret_cast<const char *>(lines.utf16()), lines.size() * 2));
	} else {
		delete data;
		return false;
	}
	QApplication::clipboard()->setMimeData(data);
	return true;
}
#endif
#endif
