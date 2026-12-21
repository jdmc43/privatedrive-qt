#pragma once

#include <QDialog>
#include <QIcon>

#include <optional>

class QAbstractButton;
class QHBoxLayout;
class QLabel;
class QLayout;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;
class RaisedButton;

// A dialog as the Tauri app draws them: a header with a glyph and the title
// over a hairline, a line or two, perhaps a field, and Cancel beside the
// default button at the foot.
class Sheet : public QDialog {
	Q_OBJECT
public:
	Sheet(QWidget *parent, const QString &title, const QString &message, const QString &accept,
		  bool withField = false, bool secret = false, bool danger = false);

	QLineEdit *field() const { return m_field; }
	// More content (Settings' rows), above the buttons.
	void addContent(QLayout *layout);
	// Only the default button (an About sheet, Settings).
	void setCancelVisible(bool visible);
	// For sheets that change as they go (adding a drive): the title, the
	// line under it, the default button, a button at the left, the content
	// between them (replacing what was there).
	void setTitle(const QString &title);
	// A glyph before the title, as the Tauri app's dialogs have.
	void setIcon(const QIcon &icon);
	void setMessage(const QString &message);
	void setAcceptText(const QString &text);
	void setAcceptVisible(bool visible);
	void setAcceptEnabled(bool enabled);
	void addLeftButton(QAbstractButton *button);
	void setContent(QWidget *content);
	// Size the sheet to its content again, scrolling what doesn't fit under
	// the window.
	void fitContent();
	void setError(const QString &error);
	// As if the default button were clicked.
	void submit();
	void setBusy(bool busy);
	bool busy() const { return m_busy; }

	// The field's text once accepted, or nothing.
	static std::optional<QString> ask(QWidget *parent, const QString &title, const QString &message,
									  const QString &accept, const QString &initial, const QIcon &icon = QIcon());
	static bool confirm(QWidget *parent, const QString &title, const QString &message, const QString &accept,
						bool danger, const QIcon &icon = QIcon());
	// A folder (or a file) on this computer, chosen in the window: the
	// system's file dialog is a window capture protection doesn't cover,
	// and it records the folders it shows on disk.
	static std::optional<QString> pick(QWidget *parent, const QString &title, bool folder, const QString &start = {});

signals:
	// Asked to accept; the owner decides (an unlock checks the key first).
	void submitted(const QString &text);

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QLineEdit *m_field = nullptr;
	QLabel *m_heading = nullptr;
	QLabel *m_icon = nullptr;
	QLabel *m_message = nullptr;
	QWidget *m_content = nullptr;
	QScrollArea *m_scroll = nullptr;
	QHBoxLayout *m_buttons = nullptr;
	bool m_busy = false;
	bool m_acceptAllowed = true;
	QLabel *m_error = nullptr;
	QVBoxLayout *m_column = nullptr;
	RaisedButton *m_cancel = nullptr;
	RaisedButton *m_accept = nullptr;
};
