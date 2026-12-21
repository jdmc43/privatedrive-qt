#include "Terminal.h"

#include "Bundle.h"

#include "Theme.h"
#include "Widgets.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSocketNotifier>
#include <QSysInfo>
#include <QVBoxLayout>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>
#if defined(Q_OS_MACOS)
#include <util.h>
#else
#include <pty.h>
#endif

using namespace Theme;

namespace {

constexpr int ScrollbackLines = 5000;
constexpr int Padding = 8;

} // namespace

// ---- Pseudo-terminal --------------------------------------------------------

Pty::Pty(QObject *parent) : QObject(parent) {}

Pty::~Pty() { stop(); }

bool Pty::start(const QString &program, const QStringList &arguments, int columns, int rows) {
	// Everything the child needs is made before the fork: after it, only
	// what's safe between fork and exec runs.
	std::vector<QByteArray> storage;
	storage.push_back(QFile::encodeName(program));
	for (const QString &argument : arguments) storage.push_back(argument.toUtf8());
	std::vector<char *> argv;
	for (QByteArray &each : storage) argv.push_back(each.data());
	argv.push_back(nullptr);
	const int limit = int(sysconf(_SC_OPEN_MAX));
	struct winsize size {};
	size.ws_col = static_cast<unsigned short>(columns);
	size.ws_row = static_cast<unsigned short>(rows);
	int master = -1;
	const pid_t pid = forkpty(&master, nullptr, nullptr, &size);
	if (pid < 0) return false;
	if (pid == 0) {
		// The child: none of the app's files (its daemon connections, the
		// daemon's lifeline) go with it, nor its blocked or ignored signals.
		for (int fd = 3; fd < limit; ++fd) ::close(fd);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, nullptr);
		struct sigaction plain {};
		plain.sa_handler = SIG_DFL;
		for (int signal : {SIGPIPE, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGCHLD}) sigaction(signal, &plain, nullptr);
		execv(argv[0], argv.data());
		_exit(127);
	}
	m_master = master;
	m_pid = pid;
	fcntl(master, F_SETFD, FD_CLOEXEC);
	fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
	m_notifier = new QSocketNotifier(master, QSocketNotifier::Read, this);
	connect(m_notifier, &QSocketNotifier::activated, this, &Pty::readAvailable);
	return true;
}

void Pty::readAvailable() {
	char buffer[64 * 1024];
	for (;;) {
		const ssize_t read = ::read(m_master, buffer, sizeof buffer);
		if (read > 0) {
			emit output(QByteArray(buffer, int(read)));
			continue;
		}
		if (read < 0 && (errno == EAGAIN || errno == EINTR)) return;
		// The program ended (the terminal reads EOF or EIO).
		m_notifier->setEnabled(false);
		if (m_pid > 0) waitpid(pid_t(m_pid), nullptr, WNOHANG);
		emit finished();
		return;
	}
}

void Pty::write(const QByteArray &bytes) {
	if (m_master < 0) return;
	qsizetype done = 0;
	for (int tries = 0; done < bytes.size() && tries < 200; ++tries) {
		const ssize_t wrote = ::write(m_master, bytes.constData() + done, size_t(bytes.size() - done));
		if (wrote > 0) done += wrote;
		else if (errno == EAGAIN || errno == EINTR) usleep(1000);
		else return;
	}
}

void Pty::writeSecretLine(const QByteArray &line) {
	if (m_master < 0) return;
	struct termios settings {};
	if (tcgetattr(m_master, &settings) == 0) {
		settings.c_lflag &= ~tcflag_t(ECHO | ECHONL);
		tcsetattr(m_master, TCSANOW, &settings);
	}
	write(line + "\n");
}

void Pty::resize(int columns, int rows) {
	if (m_master < 0) return;
	struct winsize size {};
	size.ws_col = static_cast<unsigned short>(columns);
	size.ws_row = static_cast<unsigned short>(rows);
	ioctl(m_master, TIOCSWINSZ, &size);
}

void Pty::stop() {
	if (m_notifier) m_notifier->setEnabled(false);
	if (m_pid > 0) {
		kill(pid_t(m_pid), SIGHUP);
		for (int i = 0; i < 20 && waitpid(pid_t(m_pid), nullptr, WNOHANG) == 0; ++i) usleep(10000);
		if (waitpid(pid_t(m_pid), nullptr, WNOHANG) == 0) {
			kill(pid_t(m_pid), SIGKILL);
			waitpid(pid_t(m_pid), nullptr, 0);
		}
		m_pid = -1;
	}
	if (m_master >= 0) {
		::close(m_master);
		m_master = -1;
	}
}

// ---- Screen -----------------------------------------------------------------

TerminalView::TerminalView(QWidget *parent) : QWidget(parent) {
	setFocusPolicy(Qt::StrongFocus);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setCursor(Qt::IBeamCursor);
	QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#if defined(Q_OS_MACOS)
	font.setFamily("Menlo");
#endif
	font.setPointSize(12);
	font.setStyleHint(QFont::Monospace);
	setFont(font);
	const QFontMetrics metrics(font);
	m_cell = QSize(metrics.horizontalAdvance('M'), metrics.height());

	m_vterm = vterm_new(m_rows, m_columns);
	vterm_set_utf8(m_vterm, 1);
	vterm_output_set_callback(m_vterm, &TerminalView::onOutput, this);
	m_screen = vterm_obtain_screen(m_vterm);
	static const VTermScreenCallbacks callbacks{
		&TerminalView::onDamage,   nullptr, &TerminalView::onMoveCursor, &TerminalView::onProperty, nullptr, nullptr,
		&TerminalView::onPushLine, &TerminalView::onPopLine, &TerminalView::onClearScrollback,
	};
	vterm_screen_set_callbacks(m_screen, &callbacks, this);
	vterm_screen_set_damage_merge(m_screen, VTERM_DAMAGE_SCROLL);
	// The sixteen colours programs pick from, readable on the app's light
	// and dark grounds (xterm's own blue is near black on dark).
	static const QRgb palette[16] = {0x27272a, 0xef4444, 0x22c55e, 0xeab308, 0x3b82f6, 0xd946ef, 0x06b6d4, 0xd4d4d8,
									 0x71717a, 0xf87171, 0x4ade80, 0xfacc15, 0x60a5fa, 0xe879f9, 0x22d3ee, 0xfafafa};
	VTermState *state = vterm_obtain_state(m_vterm);
	for (int index = 0; index < 16; ++index) {
		VTermColor color;
		vterm_color_rgb(&color, qRed(palette[index]), qGreen(palette[index]), qBlue(palette[index]));
		vterm_state_set_palette_color(state, index, &color);
	}
	vterm_screen_enable_altscreen(m_screen, 1);
	vterm_screen_reset(m_screen, 1);

	m_bar = new QScrollBar(Qt::Vertical, this);
	m_bar->setRange(0, 0);
	m_bar->setCursor(Qt::ArrowCursor);
	connect(m_bar, &QScrollBar::valueChanged, this, [this](int value) {
		m_scrolled = int(m_scrollback.size()) - value;
		update();
	});
}

TerminalView::~TerminalView() { vterm_free(m_vterm); }

void TerminalView::feed(const QByteArray &bytes) {
	vterm_input_write(m_vterm, bytes.constData(), size_t(bytes.size()));
	vterm_screen_flush_damage(m_screen);
	update();
}

void TerminalView::type(const QString &text) {
	for (const uint c : text.toUcs4()) vterm_keyboard_unichar(m_vterm, c, VTERM_MOD_NONE);
	vterm_keyboard_key(m_vterm, VTERM_KEY_ENTER, VTERM_MOD_NONE);
}

void TerminalView::press(const QString &name) {
	static const QHash<QString, VTermKey> keys{{"Escape", VTERM_KEY_ESCAPE}, {"Enter", VTERM_KEY_ENTER},
											   {"Tab", VTERM_KEY_TAB},		 {"Backspace", VTERM_KEY_BACKSPACE},
											   {"Up", VTERM_KEY_UP},		 {"Down", VTERM_KEY_DOWN},
											   {"Left", VTERM_KEY_LEFT},	 {"Right", VTERM_KEY_RIGHT}};
	if (keys.contains(name)) return vterm_keyboard_key(m_vterm, keys.value(name), VTERM_MOD_NONE);
	// Text as typed, without Return.
	for (const uint c : name.toUcs4()) vterm_keyboard_unichar(m_vterm, c, VTERM_MOD_NONE);
}

QString TerminalView::screenText() const {
	QStringList lines;
	for (int row = 0; row < m_rows; ++row) {
		QString line;
		for (int column = 0; column < m_columns; ++column) line += cellAt(row, column).text;
		lines << line.trimmed();
	}
	return lines.join('\n');
}

int TerminalView::onDamage(VTermRect, void *user) {
	static_cast<TerminalView *>(user)->update();
	return 1;
}

int TerminalView::onMoveCursor(VTermPos pos, VTermPos, int visible, void *user) {
	auto *view = static_cast<TerminalView *>(user);
	view->m_cursor = pos;
	view->m_cursorVisible = visible;
	view->update();
	return 1;
}

int TerminalView::onProperty(VTermProp prop, VTermValue *value, void *user) {
	if (prop == VTERM_PROP_CURSORVISIBLE) static_cast<TerminalView *>(user)->m_cursorVisible = value->boolean;
	return 1;
}

int TerminalView::onPushLine(int columns, const VTermScreenCell *cells, void *user) {
	auto *view = static_cast<TerminalView *>(user);
	Line line;
	line.reserve(columns);
	for (int i = 0; i < columns; ++i) line << view->convert(cells[i]);
	view->m_scrollback << line;
	if (view->m_scrollback.size() > ScrollbackLines) view->m_scrollback.removeFirst();
	// Someone reading back stays where they are.
	if (view->m_scrolled > 0) view->m_scrolled = std::min<int>(view->m_scrolled + 1, int(view->m_scrollback.size()));
	const QSignalBlocker quiet(view->m_bar);
	view->m_bar->setRange(0, int(view->m_scrollback.size()));
	view->m_bar->setValue(int(view->m_scrollback.size()) - view->m_scrolled);
	return 1;
}

int TerminalView::onPopLine(int, VTermScreenCell *, void *) {
	// Lines don't come back down when the terminal grows: it starts blank.
	return 0;
}

int TerminalView::onClearScrollback(void *user) {
	auto *view = static_cast<TerminalView *>(user);
	view->m_scrollback.clear();
	view->m_scrolled = 0;
	view->m_bar->setRange(0, 0);
	return 1;
}

void TerminalView::onOutput(const char *bytes, size_t length, void *user) {
	emit static_cast<TerminalView *>(user)->input(QByteArray(bytes, int(length)));
}

TerminalView::Cell TerminalView::convert(const VTermScreenCell &cell) const {
	Cell out;
	for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i]; ++i) {
		const char32_t character = cell.chars[i];
		out.text += QString::fromUcs4(&character, 1);
	}
	if (out.text.isEmpty()) out.text = QStringLiteral(" ");
	out.wide = cell.width > 1;
	VTermColor foreground = cell.fg, background = cell.bg;
	if (!VTERM_COLOR_IS_DEFAULT_FG(&foreground)) {
		vterm_screen_convert_color_to_rgb(m_screen, &foreground);
		out.foreground = QColor(foreground.rgb.red, foreground.rgb.green, foreground.rgb.blue);
	}
	if (!VTERM_COLOR_IS_DEFAULT_BG(&background)) {
		vterm_screen_convert_color_to_rgb(m_screen, &background);
		out.background = QColor(background.rgb.red, background.rgb.green, background.rgb.blue);
	}
	out.bold = cell.attrs.bold;
	out.italic = cell.attrs.italic;
	out.underline = cell.attrs.underline;
	out.reverse = cell.attrs.reverse;
	out.strike = cell.attrs.strike;
	return out;
}

TerminalView::Cell TerminalView::cellAt(int row, int column) const {
	if (row < 0) {
		const qsizetype at = m_scrollback.size() + row;
		if (at < 0 || at >= m_scrollback.size() || column >= m_scrollback.at(at).size()) return Cell{QStringLiteral(" ")};
		return m_scrollback.at(at).at(column);
	}
	VTermScreenCell cell{};
	if (!vterm_screen_get_cell(m_screen, VTermPos{row, column}, &cell)) return Cell{QStringLiteral(" ")};
	return convert(cell);
}

void TerminalView::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	const QColor ground = Color::appDarkBox;
	const QColor ink = Color::ink;
	painter.fillRect(rect(), ground);
	QFont plain = font();
	QFont bold = plain;
	bold.setBold(true);
	const QFontMetrics metrics(plain);
	const int top = Padding, left = Padding;
	// Selection, in (column, row-from-the-top-of-the-scrollback).
	QPoint from = m_selectFrom, to = m_selectTo;
	if (to.y() < from.y() || (to.y() == from.y() && to.x() < from.x())) std::swap(from, to);
	const bool selecting = m_selectFrom != m_selectTo && m_selectFrom.x() >= 0;
	const int firstAbsolute = int(m_scrollback.size()) - m_scrolled;
	QColor highlight = Color::accent;
	highlight.setAlpha(90);

	for (int row = 0; row < m_rows; ++row) {
		const int logical = row - m_scrolled;
		const int absolute = firstAbsolute + row;
		const int y = top + row * m_cell.height();
		for (int column = 0; column < m_columns; ++column) {
			const Cell cell = cellAt(logical, column);
			QColor foreground = cell.foreground.isValid() ? cell.foreground : ink;
			QColor background = cell.background;
			if (cell.reverse) {
				const QColor was = background.isValid() ? background : ground;
				background = foreground;
				foreground = was;
			}
			const int width = m_cell.width() * (cell.wide ? 2 : 1);
			const QRect box(left + column * m_cell.width(), y, width, m_cell.height());
			if (background.isValid()) painter.fillRect(box, background);
			const bool selected = selecting && (absolute > from.y() || (absolute == from.y() && column >= from.x())) &&
								  (absolute < to.y() || (absolute == to.y() && column <= to.x()));
			if (selected) painter.fillRect(box, highlight);
			const bool cursor = m_scrolled == 0 && m_cursorVisible && row == m_cursor.row && column == m_cursor.col;
			if (cursor && hasFocus()) {
				painter.fillRect(box, Color::accent);
				foreground = Qt::white;
			}
			if (cell.text != QStringLiteral(" ")) {
				QFont shown = cell.bold ? bold : plain;
				shown.setItalic(cell.italic);
				shown.setUnderline(cell.underline);
				shown.setStrikeOut(cell.strike);
				painter.setFont(shown);
				painter.setPen(foreground);
				painter.drawText(box.left(), y + metrics.ascent(), cell.text);
			}
			if (cursor && !hasFocus()) {
				painter.setPen(QPen(Color::accent, 1));
				painter.setBrush(Qt::NoBrush);
				painter.drawRect(QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5));
			}
			if (cell.wide) ++column;
		}
	}
}

void TerminalView::resizeEvent(QResizeEvent *) {
	const int barWidth = m_bar->sizeHint().width();
	m_bar->setGeometry(width() - barWidth, 0, barWidth, height());
	const int columns = std::max(20, (width() - barWidth - 2 * Padding) / m_cell.width());
	const int rows = std::max(4, (height() - 2 * Padding) / m_cell.height());
	if (columns == m_columns && rows == m_rows) return;
	m_columns = columns;
	m_rows = rows;
	vterm_set_size(m_vterm, rows, columns);
	vterm_screen_flush_damage(m_screen);
	emit resized(columns, rows);
	update();
}

bool TerminalView::event(QEvent *event) {
	// The terminal takes its keys before the window's shortcuts do: Return,
	// Space, Tab, Backspace and the rest belong to the shell. Of the
	// Command keys it keeps copy, paste, clear, and delete-the-line.
	if (event->type() == QEvent::ShortcutOverride) {
		auto *key = static_cast<QKeyEvent *>(event);
#if defined(Q_OS_MACOS)
		const bool command = key->modifiers() & Qt::ControlModifier;
#else
		const bool command = (key->modifiers() & Qt::ControlModifier) && (key->modifiers() & Qt::ShiftModifier);
#endif
		if (!command || key->key() == Qt::Key_C || key->key() == Qt::Key_V || key->key() == Qt::Key_K ||
			key->key() == Qt::Key_Backspace) {
			event->accept();
			return true;
		}
	}
	return QWidget::event(event);
}

void TerminalView::keyPressEvent(QKeyEvent *event) {
	const Qt::KeyboardModifiers modifiers = event->modifiers();
#if defined(Q_OS_MACOS)
	// On a Mac the Control key arrives as Meta and Command as Control.
	const bool control = modifiers & Qt::MetaModifier;
	const bool command = modifiers & Qt::ControlModifier;
#else
	const bool control = (modifiers & Qt::ControlModifier) && !(modifiers & Qt::ShiftModifier);
	const bool command = (modifiers & Qt::ControlModifier) && (modifiers & Qt::ShiftModifier);
#endif
	if (command) {
		switch (event->key()) {
		case Qt::Key_C: return copy();
		case Qt::Key_V: return paste();
		case Qt::Key_K:
			onClearScrollback(this);
			return update();
		case Qt::Key_Backspace: return vterm_keyboard_unichar(m_vterm, 'u', VTERM_MOD_CTRL);
		default: return event->ignore();
		}
	}
	int mod = VTERM_MOD_NONE;
	if (modifiers & Qt::ShiftModifier) mod |= VTERM_MOD_SHIFT;
	if (control) mod |= VTERM_MOD_CTRL;
	VTermKey key = VTERM_KEY_NONE;
	switch (event->key()) {
	case Qt::Key_Return: key = VTERM_KEY_ENTER; break;
	case Qt::Key_Enter: key = VTERM_KEY_KP_ENTER; break;
	case Qt::Key_Tab: key = VTERM_KEY_TAB; break;
	case Qt::Key_Backtab: key = VTERM_KEY_TAB; mod |= VTERM_MOD_SHIFT; break;
	case Qt::Key_Backspace: key = VTERM_KEY_BACKSPACE; break;
	case Qt::Key_Escape: key = VTERM_KEY_ESCAPE; break;
	case Qt::Key_Up: key = VTERM_KEY_UP; break;
	case Qt::Key_Down: key = VTERM_KEY_DOWN; break;
	case Qt::Key_Left: key = VTERM_KEY_LEFT; break;
	case Qt::Key_Right: key = VTERM_KEY_RIGHT; break;
	case Qt::Key_Insert: key = VTERM_KEY_INS; break;
	case Qt::Key_Delete: key = VTERM_KEY_DEL; break;
	case Qt::Key_Home: key = VTERM_KEY_HOME; break;
	case Qt::Key_End: key = VTERM_KEY_END; break;
	case Qt::Key_PageUp: key = VTERM_KEY_PAGEUP; break;
	case Qt::Key_PageDown: key = VTERM_KEY_PAGEDOWN; break;
	default:
		if (event->key() >= Qt::Key_F1 && event->key() <= Qt::Key_F35)
			key = VTermKey(VTERM_KEY_FUNCTION_0 + (event->key() - Qt::Key_F1 + 1));
	}
	m_scrolled = 0;
	m_bar->setValue(m_bar->maximum());
	if (key != VTERM_KEY_NONE) return vterm_keyboard_key(m_vterm, key, VTermModifier(mod));
	// Control with a letter or one of @[\]^_: the control character.
	if (control && event->key() >= Qt::Key_At && event->key() <= Qt::Key_Underscore) {
		const uint c = event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z ? uint('a' + (event->key() - Qt::Key_A))
																			   : uint(event->key());
		return vterm_keyboard_unichar(m_vterm, c, VTERM_MOD_CTRL);
	}
	// Text as typed (Shift and Option already applied by the keyboard).
	for (const uint c : event->text().toUcs4())
		if (c >= 0x20 && c != 0x7f) vterm_keyboard_unichar(m_vterm, c, VTERM_MOD_NONE);
}

void TerminalView::wheelEvent(QWheelEvent *event) {
	const int lines = event->angleDelta().y() / 40;
	m_scrolled = std::clamp(m_scrolled + lines, 0, int(m_scrollback.size()));
	m_bar->setValue(int(m_scrollback.size()) - m_scrolled);
	update();
}

QPoint TerminalView::cellUnder(const QPoint &at) const {
	const int column = std::clamp((at.x() - Padding) / m_cell.width(), 0, m_columns - 1);
	const int row = std::clamp((at.y() - Padding) / m_cell.height(), 0, m_rows - 1);
	return {column, int(m_scrollback.size()) - m_scrolled + row};
}

void TerminalView::mousePressEvent(QMouseEvent *event) {
	setFocus();
	m_selectFrom = m_selectTo = cellUnder(event->position().toPoint());
	update();
}

void TerminalView::mouseMoveEvent(QMouseEvent *event) {
	if (!(event->buttons() & Qt::LeftButton)) return;
	m_selectTo = cellUnder(event->position().toPoint());
	update();
}

QString TerminalView::selectedText() const {
	if (m_selectFrom == m_selectTo || m_selectFrom.x() < 0) return {};
	QPoint from = m_selectFrom, to = m_selectTo;
	if (to.y() < from.y() || (to.y() == from.y() && to.x() < from.x())) std::swap(from, to);
	QStringList lines;
	for (int absolute = from.y(); absolute <= to.y(); ++absolute) {
		const int logical = absolute - int(m_scrollback.size());
		QString line;
		const int first = absolute == from.y() ? from.x() : 0;
		const int last = absolute == to.y() ? to.x() : m_columns - 1;
		for (int column = first; column <= last; ++column) line += cellAt(logical, column).text;
		lines << QString(line).remove(QRegularExpression("\\s+$"));
	}
	return lines.join('\n');
}

void TerminalView::copy() {
	// Only when asked (Command-C): the clipboard is readable by other apps.
	const QString text = selectedText();
	if (!text.isEmpty()) QApplication::clipboard()->setText(text);
}

void TerminalView::paste() {
	// Only when asked (Command-V).
	const QString text = QApplication::clipboard()->text();
	if (text.isEmpty()) return;
	vterm_keyboard_start_paste(m_vterm);
	emit input(text.toUtf8());
	vterm_keyboard_end_paste(m_vterm);
}

// ---- Panel ------------------------------------------------------------------

TerminalPanel::TerminalPanel(QWidget *parent) : QWidget(parent) {
	auto *column = new QVBoxLayout(this);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(0);
	auto *header = new QHBoxLayout;
	header->setContentsMargins(14, 6, 8, 6);
	header->setSpacing(8);
	m_label = new QLabel;
	m_label->setObjectName("rowTitle");
	auto *note = new QLabel(tr("No history, no network"));
	note->setObjectName("rowDetail");
	auto *close = new RaisedButton(glyph("x", Color::ink, "bold"));
	close->setFixedSize(22, 22);
	close->setToolTip(tr("Close Terminal"));
	connect(close, &QAbstractButton::clicked, this, &TerminalPanel::close);
	header->addWidget(m_label);
	header->addWidget(note);
	header->addStretch();
	header->addWidget(close);
	column->addLayout(header);
	m_view = new TerminalView;
	column->addWidget(m_view, 1);
}

bool TerminalPanel::start(const QString &label, const QStringList &arguments) {
	stopProgram();
	m_label->setText(label);
	m_pty = new Pty(this);
	connect(m_view, &TerminalView::input, m_pty, &Pty::write);
	connect(m_view, &TerminalView::resized, m_pty, &Pty::resize);
	connect(m_pty, &Pty::output, m_view, &TerminalView::feed);
	connect(m_pty, &Pty::finished, this, [this] {
		m_running = false;
		m_view->feed(QByteArray("\r\n") + tr("[The terminal has ended. Close it, or open another.]").toUtf8() + "\r\n");
	});
	const QString helper = Bundle::program("sd-private-terminal");
	if (!QFileInfo(helper).isExecutable()) {
		m_view->feed(tr("This build is missing the private terminal (sd-private-terminal).").toUtf8() + "\r\n");
		return false;
	}
	if (!m_pty->start(helper, arguments, m_view->columns(), m_view->rows())) {
		m_view->feed(tr("The terminal couldn't start.").toUtf8() + "\r\n");
		return false;
	}
	m_running = true;
	m_view->setFocus();
	return true;
}

void TerminalPanel::openFolder(const QString &folder, const QString &data) {
	// With no data directory, the terminal writes nothing when it opens: it
	// reads the commands and startup file laid out when the app was built.
	const QStringList where = data.isEmpty() ? QStringList{"--terminal", Bundle::resource("terminal")}
											 : QStringList{"--data", data};
	start(tr("Private terminal · %1").arg(QDir::toNativeSeparators(folder)),
		  QStringList{"folder", "--cwd", folder} + where +
			  QStringList{"--tools", Bundle::tools(), "--vim-runtime", Bundle::resource("vim")});
}

void TerminalPanel::openDrive(const QString &label, const QString &socket, const QByteArray &authorization,
							  const QString &path) {
	if (start(tr("Private terminal · %1").arg(label),
			  {"drive", "--socket", socket, "--path", path, "--bundled", Bundle::programs(), "--packages",
			   Bundle::resource("wasm")}))
		m_pty->writeSecretLine(authorization);
}

void TerminalPanel::stopProgram() {
	if (m_pty) {
		m_pty->stop();
		m_pty->deleteLater();
		m_pty = nullptr;
		disconnect(m_view, &TerminalView::input, nullptr, nullptr);
		disconnect(m_view, &TerminalView::resized, nullptr, nullptr);
	}
	m_running = false;
}

void TerminalPanel::close() {
	stopProgram();
	if (isVisible()) {
		hide();
		emit closed();
	}
}

void TerminalPanel::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.fillRect(rect(), Color::app);
	painter.setPen(Color::appLine);
	painter.drawLine(0, 0, width(), 0);
}
