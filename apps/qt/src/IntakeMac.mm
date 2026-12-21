#include "Intake.h"

#import <AppKit/AppKit.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QMimeData>

// What a paste or a drop from another app holds, read from the pasteboard
// itself (as the Tauri app's dropped.rs): a browser's drag carries the
// image's own bytes and its address there, which Qt's conversions lose.

namespace {

#ifdef PD_DEV_HOOKS
// Development: a pasteboard of the test's own, never the person's.
NSPasteboard *testBoard() {
	static NSPasteboard *board = [] () -> NSPasteboard * {
		const QString name = qEnvironmentVariable("PRIVATEDRIVE_QT_TEST_PASTEBOARD");
		if (name.isEmpty()) return nil;
		NSPasteboard *made = [NSPasteboard pasteboardWithName:name.toNSString()];
		[made retain];
		// Gone when the test copy quits.
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [made] { [made releaseGlobally]; });
		return made;
	}();
	return board;
}
#endif

QString text(NSString *string) { return string ? QString::fromNSString(string) : QString(); }

QList<Intake::Item> read(NSPasteboard *board) {
	QList<Intake::Item> found;
	if (!board) return found;
	NSArray<NSPasteboardType> *types = board.types;
	auto has = [types](NSString *type) { return [types containsObject:type]; };

	// Files (the Finder): their paths.
	NSArray<NSURL *> *urls = [board readObjectsForClasses:@[ NSURL.class ]
												  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
	if (urls.count > 0) {
		Intake::Item files;
		files.kind = Intake::Item::Files;
		for (NSURL *url in urls)
			if (url.fileURL && url.path) files.paths << QString::fromNSString(url.path);
		if (!files.paths.isEmpty()) return {files};
	}

	const QString address = text([board stringForType:NSPasteboardTypeURL]);
	const QList<std::pair<NSString *, QString>> images = {
		{@"public.png", "image/png"},		   {@"public.jpeg", "image/jpeg"}, {@"com.compuserve.gif", "image/gif"},
		{@"org.webmproject.webp", "image/webp"}, {@"public.heic", "image/heic"}, {@"public.tiff", "image/tiff"},
	};
	for (const auto &[type, mime] : images) {
		if (!has(type)) continue;
		NSData *data = [board dataForType:type];
		if (data.length == 0) continue;
		Intake::Item image;
		image.kind = Intake::Item::Image;
		image.mime = mime;
		image.data = QByteArray(static_cast<const char *>(data.bytes), qsizetype(data.length));
		image.url = address;
		// TIFF is how macOS carries an image between apps; PNG is what
		// people keep.
		if (mime == "image/tiff") {
			const QImage picture = QImage::fromData(image.data);
			QByteArray png;
			QBuffer buffer(&png);
			if (!picture.isNull() && buffer.open(QIODevice::WriteOnly) && picture.save(&buffer, "PNG")) {
				image.data = png;
				image.mime = "image/png";
			}
		}
		return {image};
	}
	if (!address.isEmpty() && !address.startsWith("file:")) {
		Intake::Item link;
		link.kind = Intake::Item::Link;
		link.url = address;
		link.name = text([board stringForType:@"public.url-name"]);
		return {link};
	}
	const QString plain = text([board stringForType:NSPasteboardTypeString]);
	if (!plain.trimmed().isEmpty()) {
		QMimeData data;
		data.setText(plain);
		return Intake::fromMime(&data);
	}
	const QString html = text([board stringForType:NSPasteboardTypeHTML]);
	if (!html.trimmed().isEmpty()) {
		Intake::Item page;
		page.kind = Intake::Item::Html;
		page.data = html.toUtf8();
		return {page};
	}
	// The app promised a file it writes only when the Finder asks during
	// the drop (Chrome's images): nothing to read afterwards.
	for (NSString *type in types)
		if ([type rangeOfString:@"promise" options:NSCaseInsensitiveSearch].location != NSNotFound) {
			Intake::Item promised;
			promised.kind = Intake::Item::Promised;
			return {promised};
		}
	return found;
}

} // namespace

QList<Intake::Item> Intake::clipboard() {
#ifdef PD_DEV_HOOKS
	if (NSPasteboard *board = testBoard()) return read(board);
#endif
	return read(NSPasteboard.generalPasteboard);
}

QList<Intake::Item> Intake::dropped(const QMimeData *data) {
#ifdef PD_DEV_HOOKS
	if (NSPasteboard *board = testBoard()) return read(board);
#endif
	QList<Item> items = read([NSPasteboard pasteboardWithName:NSPasteboardNameDrag]);
	return items.isEmpty() ? fromMime(data) : items;
}

long long Intake::clipboardChangeCount() {
#ifdef PD_DEV_HOOKS
	if (NSPasteboard *board = testBoard()) return board.changeCount;
#endif
	return NSPasteboard.generalPasteboard.changeCount;
}

#ifdef PD_DEV_HOOKS
bool Intake::putOnTestPasteboard(const QString &kind, const QString &value) {
	NSPasteboard *board = testBoard();
	if (!board) return false;
	[board clearContents];
	if (kind == "image") {
		// value: a picture file's path[|its address]
		QFile file(value.section('|', 0, 0));
		if (!file.open(QIODevice::ReadOnly)) return false;
		const QByteArray bytes = file.readAll();
		[board declareTypes:@[ @"public.png", NSPasteboardTypeURL ] owner:nil];
		[board setData:[NSData dataWithBytes:bytes.constData() length:NSUInteger(bytes.size())] forType:@"public.png"];
		const QString address = value.section('|', 1);
		if (!address.isEmpty()) [board setString:address.toNSString() forType:NSPasteboardTypeURL];
		return true;
	}
	if (kind == "tiff") {
		QImage picture(value);
		QByteArray bytes;
		QBuffer buffer(&bytes);
		if (picture.isNull() || !buffer.open(QIODevice::WriteOnly) || !picture.save(&buffer, "TIFF")) return false;
		[board setData:[NSData dataWithBytes:bytes.constData() length:NSUInteger(bytes.size())] forType:@"public.tiff"];
		return true;
	}
	if (kind == "link") {
		// value: address|title
		[board declareTypes:@[ NSPasteboardTypeURL, @"public.url-name" ] owner:nil];
		[board setString:value.section('|', 0, 0).toNSString() forType:NSPasteboardTypeURL];
		[board setString:value.section('|', 1).toNSString() forType:@"public.url-name"];
		return true;
	}
	if (kind == "text") return [board setString:value.toNSString() forType:NSPasteboardTypeString];
	if (kind == "html") return [board setString:value.toNSString() forType:NSPasteboardTypeHTML];
	if (kind == "files") {
		NSMutableArray *urls = [NSMutableArray array];
		for (const QString &path : value.split('|')) [urls addObject:[NSURL fileURLWithPath:path.toNSString()]];
		return [board writeObjects:urls];
	}
	if (kind == "promised") return [board setData:[NSData data] forType:@"com.apple.NSFilePromiseItemMetaData"];
	return false;
}
#endif
