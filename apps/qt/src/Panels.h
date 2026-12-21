#pragma once

#include "Protection.h"

#include <functional>

#include "FileModel.h"
#include "Widgets.h"

#include <QAbstractButton>
#include <QJsonArray>
#include <QWidget>

class QLabel;
class QLineEdit;
class QMimeData;
class QStackedWidget;
class QVBoxLayout;
class RaisedButton;
class SegmentedPair;
class SidebarItem;

// The column on the left: the library, places, drives, and two buttons at
// the foot, on the sidebar's dark ground.
class Sidebar : public QWidget {
	Q_OBJECT
public:
	explicit Sidebar(QWidget *parent = nullptr);
	void setLibrary(const QString &name);
	// Drives, open containers, and disks that may be encrypted.
	void setDrives(const QJsonArray &drives, const QJsonArray &containers, const QJsonArray &disks);
	// Why the drives couldn't be listed (the Keychain refused), or nothing.
	void setDrivesError(const QString &error);
	// Mark the row for `target` (a folder path or "drive:<id>"), if any.
	void select(const QString &target);
	RaisedButton *jobsButton() const { return m_jobs; }

signals:
	void activated(const QString &target);
	// A drive's or a container's context menu ("drive:<id>", "container:<id>").
	void itemMenu(const QString &target, const QPoint &at);
	void addDriveClicked();
	// Files dropped on a place or a drive.
	void droppedOn(const QString &target, const QMimeData *data);
	void libraryMenu(const QPoint &at);
	void settingsClicked();

protected:
	void paintEvent(QPaintEvent *) override;

private:
	SidebarItem *addItem(QVBoxLayout *layout, const QIcon &icon, const QString &title, const QString &target);
	void retheme();

	RaisedButton *m_library = nullptr;
	SidebarItem *m_home = nullptr;
	RaisedButton *m_jobs = nullptr;
	RaisedButton *m_settings = nullptr;
	RaisedButton *m_addDrive = nullptr;
	QVBoxLayout *m_drives = nullptr;
	QAbstractButton *m_drivesNote = nullptr;
	QList<SidebarItem *> m_items;
};

// The bar across the top of the workspace.
class TopBar : public QWidget {
	Q_OBJECT
public:
	explicit TopBar(QWidget *parent = nullptr);
	void setLocation(const QIcon &icon, const QString &name, const QStringList &ancestors);
	// Whether the place shown is encrypted where it's stored.
	void setProtection(const Protection &protection);
	QString location() const;
	void setNavigation(bool back, bool forward);
	// 0 list, 1 icons, 2 columns: the views button's glyph.
	void setViewMode(int mode);
	void setInspector(bool shown);
	void endSearch();
	void startSearch(const QString &text);
	// Where a search looks: 0 this folder (the files shown, filtered), 1
	// inside it (its subfolders too), 2 everywhere (home and open drives).
	int searchScope() const { return m_scope; }
	QString searchText() const;
	void focusSearch();
	bool eventFilter(QObject *watched, QEvent *event) override;

signals:
	void search(const QString &text);
	void searchScopeChanged(int scope);
	void back();
	void forward();
	void ancestor(int levelsUp);
	void toggleGrid();
	void toggleInspector();
	// The menus of the buttons beside the location, and at the right.
	void folderMenu(const QPoint &at);
	void viewMenu(const QPoint &at);
	void moreMenu(const QPoint &at);

private:
	void retheme();

	SegmentedPair *m_history = nullptr;
	QList<QPair<QAbstractButton *, QString>> m_glyphs;
	int m_viewMode = 0;
	RaisedButton *m_searchButton = nullptr;
	QLineEdit *m_search = nullptr;
	RaisedButton *m_scopeButton = nullptr;
	int m_scope = 0;
	void setScope(int scope);
	RaisedButton *m_location = nullptr;
	ProtectionBadge *m_protection = nullptr;
	RaisedButton *m_views = nullptr;
	RaisedButton *m_info = nullptr;
	QStringList m_ancestors;
};

// The tabs, as the Tauri app draws them: a pill under the top bar, shown
// with two or more; the tabs share its width, the active one in a pill of
// its own with its close button at the left, and a + at the end.
class TabStrip : public QWidget {
	Q_OBJECT
public:
	explicit TabStrip(QWidget *parent = nullptr);
	void setTabs(const QStringList &titles, int current);
	QStringList titles() const { return m_titles; }
	int current() const { return m_current; }
	QSize sizeHint() const override { return {400, 44}; }

signals:
	void activated(int index);
	void closeRequested(int index);
	void newTab();

protected:
	void paintEvent(QPaintEvent *) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void leaveEvent(QEvent *) override;

private:
	QRect bar() const;
	QRect tabRect(int index) const;
	QRect closeRect() const;
	QRect plusRect() const;
	QStringList m_titles;
	int m_current = 0;
	int m_hover = -1; // a tab, or -2 the close button, -3 the plus
};

// What's selected, on the right: a large picture, the name, the details.
class Inspector : public QWidget {
	Q_OBJECT
public:
	explicit Inspector(QWidget *parent = nullptr);
	void show(const Entry *entry, int selectedCount);
	// Where a file is stored and whether encrypted, for its Storage section.
	void setProtectionOf(std::function<Protection(const Entry &)> protectionOf) { m_protectionOf = std::move(protectionOf); }

signals:
	void open();

protected:
	void paintEvent(QPaintEvent *) override;

private:
	void retheme();

	RaisedButton *m_open = nullptr;
	RaisedButton *m_detailsTab = nullptr;
	RaisedButton *m_pictureTab = nullptr;
	QLabel *m_picture = nullptr;
	QPixmap m_full;
	// A copy of what's shown: the folder's list can change under it.
	Entry m_entry;
	bool m_showing = false;
	QLabel *m_infoIcon = nullptr;
	QStackedWidget *m_pages = nullptr;
	QString m_shownPath;
	QLabel *m_empty = nullptr;
	QLabel *m_preview = nullptr;
	QLabel *m_name = nullptr;
	QLabel *m_kind = nullptr;
	QLabel *m_tags = nullptr;
	QList<QPair<QLabel *, QLabel *>> m_details;
	std::function<Protection(const Entry &)> m_protectionOf;
	ProtectionBadge *m_badge = nullptr;
	QLabel *m_storageIcon = nullptr;
	QList<QPair<QLabel *, QLabel *>> m_storage;
	QLabel *m_storageNote = nullptr;
	void showStorage(const Entry &entry);
};
