#pragma once

#include "Protection.h"

#include "FileModel.h"
#include "Vault.h"

#include <QWidget>

#include <memory>

class Daemon;
class QAudioOutput;
class QBuffer;
class QLabel;
class QMediaPlayer;
class QPdfDocument;
class QPdfView;
class QPlainTextEdit;
class QSlider;
class QScrollArea;
class QStackedWidget;
class RaisedButton;
class QVBoxLayout;
class QVideoWidget;
class RaisedButton;

// Quick Preview, over the workspace: an image, text, a PDF, a video or a
// song, read from this Mac or from an opened drive (through its socket,
// in memory only). Space or Escape closes it; the arrow keys step through
// the folder.
class Preview : public QWidget {
	Q_OBJECT
public:
	Preview(Daemon *daemon, QWidget *parent);
	~Preview() override;
	void showEntry(Entry entry);
	// What shows, while something does.
	const Entry &entry() const { return m_entry; }
	// What it says about a file it can't show (empty while it shows one).
	QString note() const;
	bool holdsPicture() const;
	bool holdsPlayer() const { return m_player; }
	void stop();
	// Whether a file shows here (pictures, films, music, text, PDFs).
	static bool shows(const Entry &entry);
	// The library text is saved in (files.writeText is a library action).
	void setLibrary(const QString &library) { m_library = library; }
	// Whether a file is encrypted where it's stored, for the header.
	// Whether an entry is a message in an opened mailbox: shown as mail.
	void setIsMessage(std::function<bool(const Entry &)> isMessage) { m_isMessage = std::move(isMessage); }
	// What a message shown says, for tests.
	QString messageText() const;
	void setProtectionOf(std::function<Protection(const Entry &)> protectionOf) { m_protectionOf = std::move(protectionOf); }
	// Text edited and not saved: whether to leave it (asks first).
	bool mayLeave();
	// Whether it can be left without asking (nothing edited and unsaved).
	bool mayLeaveQuietly() const { return !m_edited; }

signals:
	void closed();
	void step(int delta);
	// Open the file on this Mac in its default app, as asked.
	void openOutside(const Entry &entry);
	// An attachment, to be pasted somewhere.
	void copyAsked(const Entry &entry);
	// Text was saved over the file.
	void saved();

protected:
	void paintEvent(QPaintEvent *) override;
	void keyPressEvent(QKeyEvent *event) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void showImage(const QImage &image);
	void showText(const QByteArray &bytes);
	void showPdf(const QByteArray &bytes, const QString &localPath);
	void showMedia(const Entry &entry, const std::optional<Vault::Access> &access);
	void showOther(const Entry &entry, const QString &note);
	void loadBytes(const Entry &entry, qint64 limit, std::function<void(const QByteArray &)> show);
	// A picture, decoded within the memory budget (see Memory).
	void loadImage(const Entry &entry);
	void loadPdfInBlocks(const Entry &entry);
	void loadMessage(const Entry &entry);
	// How much of the file being loaded has come, told while it's awaited.
	std::shared_ptr<std::atomic<qint64>> m_sofar;
	QTimer *m_loadingTimer = nullptr;
	// Closes; from an attachment, back to its message.
	void leave();
	std::function<bool(const Entry &)> m_isMessage;
	class MessageView *m_message = nullptr;
	std::optional<Entry> m_messageBehind;

	Daemon *m_daemon;
	int m_request = 0;
	Entry m_entry;
	QLabel *m_title = nullptr;
	class ProtectionBadge *m_protection = nullptr;
	std::function<Protection(const Entry &)> m_protectionOf;
	QStackedWidget *m_stack = nullptr;
	QLabel *m_loading = nullptr;
	QWidget *m_image = nullptr;
	QScrollArea *m_imageArea = nullptr;
	// Zoom, for PDFs and pictures.
	void showZoom();
	void zoomBy(qreal factor);
	void zoomToFit();
	qreal currentZoom() const;
	RaisedButton *m_zoomOut = nullptr;
	RaisedButton *m_zoomLabel = nullptr;
	RaisedButton *m_zoomIn = nullptr;
	QPlainTextEdit *m_text = nullptr;
	QPdfDocument *m_pdfDocument = nullptr;
	QPdfView *m_pdf = nullptr;
	QWidget *m_mediaPane = nullptr;
	QVideoWidget *m_video = nullptr;
	QVBoxLayout *m_media = nullptr;
	RaisedButton *m_outside = nullptr;
	// Editing text.
	void save(bool overwrite);
	void showSaveState(const QString &state);
	QString m_library;
	QLabel *m_saveState = nullptr;
	QString m_loadedModified;
	bool m_loadingText = false;
	bool m_edited = false;
	bool m_saving = false;
	bool m_crlf = false;
	void ensurePlayer();
	void dropPlayer();
	QTimer *m_playerDone = nullptr;
	QMediaPlayer *m_player = nullptr;
	QAudioOutput *m_audio = nullptr;
	RaisedButton *m_play = nullptr;
	RaisedButton *m_mute = nullptr;
	RaisedButton *m_fullScreen = nullptr;
	QSlider *m_volume = nullptr;
	QSlider *m_seek = nullptr;
	QLabel *m_time = nullptr;
	QWidget *m_other = nullptr;
	QLabel *m_otherIcon = nullptr;
	QLabel *m_otherNote = nullptr;
	std::unique_ptr<Vault::Device> m_device;
	QBuffer *m_pdfBuffer = nullptr;
	// A large PDF in a drive, read in blocks as its pages show.
	std::unique_ptr<Vault::Device> m_pdfDevice;
};
