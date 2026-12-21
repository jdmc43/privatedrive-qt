#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

class QMimeData;

// What's pasted or dropped from another app: files from the Finder, or what
// a web browser copied or dragged (an image, a link, text, a page), as the
// Tauri app's VaultIntake takes it. Read into memory only, and only when
// asked: on Paste (the clipboard) or on a drop (the drag's pasteboard).
namespace Intake {

struct Item {
	enum Kind { Files, Image, Link, Text, Html, Promised } kind = Text;
	QStringList paths;	 // Files
	QByteArray data;	 // Image: its bytes; Text, Html: UTF-8
	QString mime;		 // Image
	QString name;		 // Image: from its address, if any; Link: its title
	QString url;		 // Link
};

// What the clipboard holds (on Paste).
QList<Item> clipboard();
// What the drag dropped holds (in a drop), from its pasteboard on macOS,
// from `data` elsewhere.
QList<Item> dropped(const QMimeData *data);
// From mime data (other systems, and drags Qt converts).
QList<Item> fromMime(const QMimeData *data);

// Something to save: a name and its bytes.
struct File {
	QString name;
	QByteArray data;
};
// The files to save for items (not Files or Promised), named as the Tauri
// app names them: "Pasted image 2026-12-15 at 10.04.05.png", "Title.url"…
QList<File> files(const QList<Item> &items, bool pasted);
// "name.png", "name 2.png", "name 3.png"…
QString variant(const QString &name, int n);

// The clipboard's change count (macOS; it moves whenever anything is
// copied, in any app), or -1. Reads no contents.
long long clipboardChangeCount();

#ifdef PD_DEV_HOOKS
// Development: tests use a pasteboard of their own, never the person's
// clipboard (PRIVATEDRIVE_QT_TEST_PASTEBOARD names it). Puts an item there.
bool putOnTestPasteboard(const QString &kind, const QString &value);
#endif

} // namespace Intake
