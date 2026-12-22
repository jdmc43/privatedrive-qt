#pragma once

#include "Intake.h"
#include "Settings.h"

#include "Daemon.h"
#include "OpeningSheet.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMainWindow>

class ColumnView;
class DeepSearch;
class QAbstractItemView;
class Events;
class FileModel;
class TabStrip;
class JobsPanel;
class Preview;
struct Entry;
class GridView;
class Inspector;
class ListView;
class FileSorter;
class QLabel;
class QProgressBar;
class QMimeData;
class QSplitter;
class QTimer;
class QStackedWidget;
class Sidebar;
class TerminalPanel;
class TopBar;

// The explorer, shaped like the Tauri app's: the sidebar on its dark
// ground, and a rounded workspace holding the top bar, the files and the
// inspector.
class MainWindow : public QMainWindow {
	Q_OBJECT
public:
	explicit MainWindow(QWidget *parent = nullptr);

	Daemon &daemon() { return m_daemon; }

protected:
	// The content runs under the title bar, so the window's ground moves the
	// window and a double-click on its top band zooms it.
	void mousePressEvent(QMouseEvent *event) override;
	void mouseDoubleClickEvent(QMouseEvent *event) override;
	void closeEvent(QCloseEvent *event) override;

private:
	// What the open folder is doing, for the note over the files.
	enum class FolderState { Ready, Reading, Waiting, Failed };
	// How the files show.
	enum class ViewMode { List, Icons, Columns };
	// A tab: where it's been and is, and how it shows its files.
	struct Tab {
		QList<QJsonObject> history;
		int at = -1;
		ViewMode mode = ViewMode::List;
		QJsonObject columnRoot;
	};

	void connected();
	// Ask for a drive's key, then open it for PrivateDrive alone, or mount
	// it for every program.
	void unlock(const QString &driveId, const QString &name, bool mount = false);
	void addDrive();
	void loadContainers();
	void showDrives();
	void showDriveMenu(const QString &target, const QPoint &at);
	void openContainer(const QJsonObject &target, const QString &name);
	void closeContainer(const QString &id);
	QJsonObject driveNamed(const QString &id) const;
	QJsonObject containerNamed(const QString &id) const;
	static QJsonObject vaultPath(const QString &id, const QString &path = {});
	static bool isContainerFile(const Entry &entry);
	// A mailbox or a message; and whether an entry is one shown already, in
	// an opened mailbox.
	static bool isMailFile(const Entry &entry);
	bool inMailbox(const QJsonObject &sdPath) const;
	void browseArchive(const Entry &entry);
	QTimer *m_archiveReading = nullptr;
	bool m_archiveFilling = false;
	// Over the files while the mailbox shown is still being read.
	QWidget *m_readingStrip = nullptr;
	QLabel *m_readingText = nullptr;
	QProgressBar *m_readingBar = nullptr;
	Rate m_readingRate;
	QString m_readingOf;
	QElapsedTimer m_filledAt;
	void showReading();
	bool m_opening = false;
	int m_openings = 0;
	void openOutside(const Entry &entry);
	void openTerminal(const QJsonObject &folder);
	void showTerminal();
	void closeDrive(const QString &driveId);
	void reload(bool quiet = false);
	QJsonObject here() const;
	QList<Entry> selectedEntries() const;
	void preview(int sortedRow);
	void contextMenu(const QPoint &globalPos);
	void copySelection(bool cut);
	// Before a drive or container closes (or is removed): what's open of
	// it ends first. Unsaved text in it is saved or kept as the person
	// chooses; false when they keep it, and the drive stays open.
	bool leaveDrive(const QString &id);
	// A drive or container closed without being asked here: what's held of
	// that opening goes (without asking, and without losing edited text).
	void driveGone(const QString &id);
	// Quitting with drives mounted for other apps: each is unmounted first
	// (its uploads finished); if one can't be, the person decides.
	void unmountToQuit(const QStringList &ids);
	bool m_unmountingToQuit = false;
	bool m_readyToQuit = false;
	// Unmounting waits for what was written to upload (up to two minutes),
	// then for rclone to finish and stop.
	static constexpr int UnmountTimeoutMs = 300000;
	void paste();
	void renameSelected();
	void newFolder();
	void newTextFile();
	void selectWhenListed();
	void deleteSelected();
	// An action, then the folder again; `then` runs first when it succeeded.
	void runAction(const QString &method, const QJsonObject &input, const QString &failure,
				   std::function<void(const QJsonValue &)> then = {});
#ifdef PD_DEV_HOOKS
	// Development builds: PRIVATEDRIVE_QT_SCRIPT drives the window step by
	// step and checks what it shows (see DevScript.cpp).
	void startScript();
	void scriptTick();
	bool scriptStep(const QString &step);
	bool check(const QString &what);
	QStringList m_script;
	int m_scriptAt = 0;
	int m_scriptFailures = 0;
	qint64 m_scriptSettle = 0;
	qint64 m_retryUntil = 0;
	bool m_retrying = false;
	QTimer *m_scriptTimer = nullptr;
#endif
	int m_pending = 0;
	qint64 m_noticeUntil = 0;
	void loadDrives();
	void go(const QString &target);
	// Both take the location by value: callers pass a file's own path, which
	// lives in the list a new folder replaces.
	void navigate(QJsonObject sdPath, bool remember = true);
	void load(QJsonObject sdPath, bool quiet = false);
	void applyEntries(QList<Entry> entries);
	void refreshNote();
	void updateStatus();
	void notify(const QString &text);
	bool transfer(const QList<QJsonObject> &sources, const QJsonObject &destination, bool moving);
	void drop(const QMimeData *data, QJsonObject destination);
	void openSelection();
	void setViewMode(ViewMode mode);
	// The view showing the files now: the list, the icons, or the open
	// folder's column.
	QAbstractItemView *activeView() const;
	// Columns from where the column view began down to the open folder.
	void showColumns();
	// A folder's entries, for a column (asked again while it's still read).
	void listFolder(const QJsonObject &folder, std::function<void(const QList<Entry> &)> done, int triesLeft = 20);
	// What a place is called, in a tab and the top bar.
	// `asNamed`: the name it has in its folder (the home folder's own, none
	// for a drive's root) rather than the one a tab shows.
	QString titleOf(const QJsonObject &sdPath, bool asNamed = false) const;
	// Tabs: each its own history, place and view; one shown at a time.
	void newTab(const QJsonObject &at);
	void switchTab(int index);
	void loadTab(int index);
	void closeTab(int index);
	void saveTab();
	void showTabs();
	// Tabs in a drive that closed go home.
	void tabsLeaveDrive(const QString &id);
	// Search below the folder (or everywhere), walking it: results replace
	// the folder's files while it lasts.
	void searchDeep();
	void endDeepSearch();
	DeepSearch *m_deepSearch = nullptr;
	bool m_searchingDeep = false;
	int m_deepFound = 0;
	QTimer *m_searchDelay = nullptr;
	void toggleInspector();
	void setShowHidden(bool show);
	void showFolderMenu(const QPoint &at);
	void showViewMenu(const QPoint &at);
	void showMoreMenu(const QPoint &at);
	void showSettings();
	void showAbout();
	SettingsHooks settingsHooks();
	void buildMenus();
	void openIndex(const QModelIndex &index);
	void selectionChanged();
	void showLocation(const QJsonObject &sdPath);
	void showMemory();
	QJsonObject local(const QString &path) const;
	QString fallbackPlace() const;

	Daemon m_daemon;
	QString m_library;
	QString m_libraryName;
	QString m_deviceSlug;
	QHash<QString, QString> m_driveNames;
	QJsonArray m_drives;
	QJsonArray m_containers;
	QJsonArray m_disks;
	QHash<QString, bool> m_driveOpen;
	QHash<QString, QString> m_driveBackends;

	Sidebar *m_sidebar = nullptr;
	TopBar *m_top = nullptr;
	QStackedWidget *m_views = nullptr;
	ListView *m_list = nullptr;
	GridView *m_grid = nullptr;
	ColumnView *m_columns = nullptr;
	ViewMode m_viewMode = ViewMode::List;
	// Where the column view began: its first column.
	QJsonObject m_columnRoot;
	TabStrip *m_tabStrip = nullptr;
	QList<Tab> m_tabs{Tab{}};
	int m_tab = 0;
	Inspector *m_inspector = nullptr;
	FileModel *m_model = nullptr;
	FileSorter *m_sorted = nullptr;
	QLabel *m_note = nullptr;
	FolderState m_state = FolderState::Ready;
	QString m_failure;
	// A folder just opened: nothing selected, scrolled to the top.
	bool m_fresh = false;
	// The folder shown, and the one just left (marked when going up).
	QJsonObject m_shown;
	QString m_reveal;
	// A file just made or renamed: selected (and for a file just made, its
	// name edited) once the folder lists it.
	QString m_showWhenListed;
	bool m_editWhenListed = false;
	QJsonObject m_showIn;
	qint64 m_showUntil = 0;
	bool m_showHidden = false;
	QTimer *m_live = nullptr;
	QTimer *m_afterJob = nullptr;
	QLabel *m_status = nullptr;
	QStackedWidget *m_body = nullptr;
	Preview *m_preview = nullptr;
	TerminalPanel *m_terminal = nullptr;
	// The drive or container the terminal reads, when it reads one.
	QString m_terminalDrive;
	QSplitter *m_split = nullptr;
	Events *m_events = nullptr;
	JobsPanel *m_jobs = nullptr;
	QList<QJsonObject> m_clipboard;
	bool m_cut = false;
	// The clipboard's change count at PrivateDrive's own last copy.
	long long m_copiedAt = -1;
	void takeIn(const QList<Intake::Item> &items, const QJsonObject &destination, bool pasted);
	void save(const QList<Intake::File> &files, const QJsonObject &destination);
	QLabel *m_memory = nullptr;

	QList<QJsonObject> m_history;
	int m_at = -1;
	int m_loading = 0;
};
