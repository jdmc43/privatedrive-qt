#pragma once

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <vterm.h>

class QLabel;
class QScrollBar;
class QSocketNotifier;
class RaisedButton;

// A program in a pseudo-terminal of its own. Nothing of this app's open
// files (its daemon connections) is passed on: the child closes everything
// but the terminal before it starts.
class Pty : public QObject {
	Q_OBJECT
public:
	explicit Pty(QObject *parent = nullptr);
	~Pty() override;
	bool start(const QString &program, const QStringList &arguments, int columns, int rows);
	void write(const QByteArray &bytes);
	// The program's first line, typed with echo off so it's never shown:
	// arguments and the environment are readable by other programs.
	void writeSecretLine(const QByteArray &line);
	void resize(int columns, int rows);
	void stop();

signals:
	void output(const QByteArray &bytes);
	void finished();

private:
	void readAvailable();

	int m_master = -1;
	qint64 m_pid = -1;
	QSocketNotifier *m_notifier = nullptr;
};

// A terminal screen: libvterm (third_party/libvterm) keeps the screen as
// the program draws it; this draws it in the app's colours and sends the
// keyboard back. Scrollback is kept in memory only, a few thousand lines.
class TerminalView : public QWidget {
	Q_OBJECT
public:
	explicit TerminalView(QWidget *parent = nullptr);
	~TerminalView() override;
	void feed(const QByteArray &bytes);
	// The whole screen as text (scrollback excluded), for tests.
	QString screenText() const;
	int columns() const { return m_columns; }
	int rows() const { return m_rows; }
	// As typed: text and Return, for tests.
	void type(const QString &text);
	// A named key as pressed (Escape, Up, Down, Tab...), for tests.
	void press(const QString &name);

signals:
	void input(const QByteArray &bytes);
	void resized(int columns, int rows);

protected:
	void paintEvent(QPaintEvent *) override;
	void resizeEvent(QResizeEvent *) override;
	void keyPressEvent(QKeyEvent *event) override;
	bool event(QEvent *event) override;
	void wheelEvent(QWheelEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void focusInEvent(QFocusEvent *) override { update(); }
	void focusOutEvent(QFocusEvent *) override { update(); }
	bool focusNextPrevChild(bool) override { return false; } // Tab goes to the shell

private:
	struct Cell {
		QString text;
		QColor foreground;
		QColor background;
		bool bold = false, italic = false, underline = false, reverse = false, strike = false, wide = false;
	};
	using Line = QList<Cell>;

	Cell cellAt(int row, int column) const; // row: negative into the scrollback
	Cell convert(const VTermScreenCell &cell) const;
	QString selectedText() const;
	void paste();
	void copy();
	QPoint cellUnder(const QPoint &at) const;

	static int onDamage(VTermRect rect, void *user);
	static int onMoveCursor(VTermPos pos, VTermPos old, int visible, void *user);
	static int onProperty(VTermProp prop, VTermValue *value, void *user);
	static int onPushLine(int columns, const VTermScreenCell *cells, void *user);
	static int onPopLine(int columns, VTermScreenCell *cells, void *user);
	static int onClearScrollback(void *user);
	static void onOutput(const char *bytes, size_t length, void *user);

	VTerm *m_vterm = nullptr;
	VTermScreen *m_screen = nullptr;
	int m_columns = 80;
	int m_rows = 24;
	QSize m_cell;
	VTermPos m_cursor{0, 0};
	bool m_cursorVisible = true;
	QList<Line> m_scrollback;
	int m_scrolled = 0; // lines scrolled back from the bottom
	QScrollBar *m_bar = nullptr;
	QPoint m_selectFrom{-1, -1}, m_selectTo{-1, -1}; // (column, row from the top of the scrollback)
};

// The private terminal, docked under the files: in a folder on this Mac a
// sandboxed shell limited to PrivateDrive's toolbox, writing only inside
// that folder; in an opened drive bash and its tools as WebAssembly,
// reading the drive without mounting it. Built and sandboxed by
// sd-private-terminal (crates/private-terminal), as in the Tauri app.
class TerminalPanel : public QWidget {
	Q_OBJECT
public:
	explicit TerminalPanel(QWidget *parent = nullptr);
	// Whether this system has the terminal: its sandbox is macOS's for now,
	// so elsewhere the app doesn't offer it.
	static constexpr bool available() {
#if defined(Q_OS_MACOS)
		return true;
#else
		return false;
#endif
	}
	// In a folder on this Mac; `data` is the memory directory it keeps its
	// startup files and temporary folder in.
	void openFolder(const QString &folder, const QString &data);
	// In an opened drive, reached through its socket with its password.
	void openDrive(const QString &label, const QString &socket, const QByteArray &authorization, const QString &path);
	void close();
	bool running() const { return m_running; }
	TerminalView *view() const { return m_view; }

signals:
	void closed();

protected:
	void paintEvent(QPaintEvent *) override;

private:
	bool start(const QString &label, const QStringList &arguments);
	void stopProgram();

	QLabel *m_label = nullptr;
	TerminalView *m_view = nullptr;
	Pty *m_pty = nullptr;
	bool m_running = false;
};
