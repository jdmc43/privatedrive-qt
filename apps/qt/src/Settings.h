#pragma once

#include <QAbstractButton>
#include <QWidget>

#include <functional>

class QLabel;
class QStackedWidget;
class QVBoxLayout;

// An on/off switch, as the Tauri app's settings draw them. Its text is the
// setting it switches (not drawn: the row beside it says it).
class Switch : public QAbstractButton {
	Q_OBJECT
public:
	explicit Switch(const QString &setting, QWidget *parent = nullptr);
	QSize sizeHint() const override { return {34, 20}; }

protected:
	void paintEvent(QPaintEvent *) override;
};

// What the window lets Settings change, for this session only.
struct SettingsHooks {
	std::function<bool()> showHidden;
	std::function<void(bool)> setShowHidden;
	std::function<bool()> foldersFirst;
	std::function<void(bool)> setFoldersFirst;
	// The daemon's recent warnings and errors (kept in its memory), handed
	// to `done` with an error when they can't be had.
	std::function<void(std::function<void(const QStringList &lines, const QString &error)> done)> diagnostics;
};

// Settings in a window of its own, as the Tauri app's: its sections in a
// column at the left (General, Appearance, Privacy, About), each a page of
// titled groups of rows. One window; opening it again shows the page asked
// for. Nothing set here is saved: it lasts until PrivateDrive quits.
class SettingsWindow : public QWidget {
	Q_OBJECT
public:
	static void show(QWidget *owner, const SettingsHooks &hooks, const QString &page = QStringLiteral("general"));
	static SettingsWindow *open();
	void showPage(const QString &page);
	QString page() const;

protected:
	void paintEvent(QPaintEvent *) override;
	void keyPressEvent(QKeyEvent *event) override;

private:
	SettingsWindow(const SettingsHooks &hooks);
	void build();
	QWidget *general();
	QWidget *appearance();
	QWidget *privacy();
	QWidget *about();
	// The daemon's recent warnings and errors, in a window of their own.
	void showDiagnostics();

	SettingsHooks m_hooks;
	QStackedWidget *m_pages = nullptr;
	QList<QPair<QString, QAbstractButton *>> m_nav;
	QWidget *m_navColumn = nullptr;
};
