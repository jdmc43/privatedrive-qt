#include "Preview.h"

#include "Memory.h"
#include "MessageView.h"

#include "Protection.h"
#include "Rpc.h"
#include "Dialogs.h"

#include "Daemon.h"
#include "Theme.h"
#include "Widgets.h"

#include <QAudioOutput>
#include <QBuffer>
#include <QFile>
#include <QHBoxLayout>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QMediaPlayer>
#include <QPainter>
#include <QJsonObject>
#include <QStringDecoder>
#include <QTextCursor>
#include <QTextDocument>
#include <QShortcut>
#include <QPdfDocument>
#include <QPdfView>
#include <QWheelEvent>
#include <QTimer>
#include <QScrollBar>
#include <QScrollArea>
#include <QPdfPageNavigator>
#include <QNativeGestureEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSlider>
#include <QStackedWidget>
#include <QThreadPool>
#include <QTime>
#include <QVBoxLayout>
#include <QVideoWidget>

using namespace Theme;

namespace {

constexpr qint64 TextLimit = 2 * 1024 * 1024;
// Text up to this size is read whole and can be edited (the daemon saves no
// more); larger text shows its first TextLimit bytes, read only.
constexpr qint64 EditLimit = 32 * 1024 * 1024;
// A PDF in a drive up to this size is read whole; a larger one is read in
// blocks as its pages are shown (see Vault::Device).
constexpr qint64 PdfWholeLimit = 64 * 1024 * 1024;
// A picture shows decoded at most this large (24 megapixels); a larger one
// is scaled down to fit. Decoding it is held in the work budget.
constexpr qint64 PictureBytes = 96ll << 20;

// An image, framed as photos were (a white edge and a soft shadow), fitted
// to the space or at a zoom (in a scroll area, dragged to pan).
class ImageView : public QWidget {
public:
	using QWidget::QWidget;
	void setImage(const QImage &image) {
		m_image = image;
		m_zoom = 0;
		layOut();
	}
	// 0 fits the space; otherwise the image's size times this.
	void setZoom(qreal zoom) {
		m_zoom = zoom;
		layOut();
	}
	qreal zoom() const { return m_zoom; }
	bool empty() const { return m_image.isNull(); }
	// The zoom the fitted image is shown at.
	qreal fitZoom() const {
		const QSize natural = naturalSize();
		if (natural.isEmpty() || !scrollArea()) return 1;
		const QSize room = scrollArea()->viewport()->size() - QSize(80, 80);
		return std::min({qreal(room.width()) / natural.width(), qreal(room.height()) / natural.height(), 2.0});
	}
	QScrollArea *scrollArea() const { return qobject_cast<QScrollArea *>(parentWidget() ? parentWidget()->parentWidget() : nullptr); }

protected:
	void paintEvent(QPaintEvent *) override {
		if (m_image.isNull()) return;
		QPainter painter(this);
		painter.setRenderHint(QPainter::SmoothPixmapTransform);
		painter.setRenderHint(QPainter::Antialiasing);
		const QSize shown = (QSizeF(naturalSize()) * (m_zoom > 0 ? m_zoom : fitZoom())).toSize();
		const QRect place(QPoint((width() - shown.width()) / 2, (height() - shown.height()) / 2), shown);
		painter.setPen(Qt::NoPen);
		for (int i = 6; i > 0; --i) {
			painter.setBrush(QColor(0, 0, 0, 14));
			painter.drawRoundedRect(place.adjusted(-i - 4, -i - 2, i + 4, i + 8), 6, 6);
		}
		painter.setBrush(QColor(0xf6, 0xf6, 0xf8));
		painter.drawRoundedRect(place.adjusted(-6, -6, 6, 6), 3, 3);
		painter.drawImage(place, m_image);
	}
	void resizeEvent(QResizeEvent *) override { update(); }
	void mousePressEvent(QMouseEvent *event) override { m_grab = event->globalPosition().toPoint(); }
	void mouseMoveEvent(QMouseEvent *event) override {
		QScrollArea *area = scrollArea();
		if (!area || m_zoom <= 0) return;
		const QPoint moved = event->globalPosition().toPoint() - m_grab;
		m_grab = event->globalPosition().toPoint();
		area->horizontalScrollBar()->setValue(area->horizontalScrollBar()->value() - moved.x());
		area->verticalScrollBar()->setValue(area->verticalScrollBar()->value() - moved.y());
	}

private:
	QSize naturalSize() const { return (QSizeF(m_image.size()) / m_image.devicePixelRatio()).toSize(); }
	void layOut() {
		QScrollArea *area = scrollArea();
		if (area) {
			// Fitted, it fills the space; zoomed, it's as large as it shows.
			area->setWidgetResizable(m_zoom <= 0);
			if (m_zoom > 0) resize((QSizeF(naturalSize()) * m_zoom).toSize() + QSize(80, 80));
		}
		setCursor(m_zoom > 0 ? Qt::OpenHandCursor : Qt::ArrowCursor);
		update();
	}

	QImage m_image;
	qreal m_zoom = 0;
	QPoint m_grab;
};

QString clock(qint64 ms) {
	return QTime(0, 0).addMSecs(int(ms)).toString(ms >= 3600000 ? "h:mm:ss" : "m:ss");
}

QString driveOf(const Entry &entry) { return entry.sdPath.value("Cloud").toObject().value("identifier").toString(); }
QString pathOf(const Entry &entry) { return entry.sdPath.value("Cloud").toObject().value("path").toString(); }

} // namespace

Preview::Preview(Daemon *daemon, QWidget *parent) : QWidget(parent), m_daemon(daemon) {
	setFocusPolicy(Qt::StrongFocus);
	auto *column = new QVBoxLayout(this);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(0);

	auto *header = new QHBoxLayout;
	header->setContentsMargins(14, 10, 14, 10);
	auto *back = new RaisedButton(glyph("arrow-left", Color::ink, "bold"));
	auto *next = new RaisedButton(glyph("arrow-right", Color::ink, "bold"));
	back->setToolTip(tr("Previous"));
	next->setToolTip(tr("Next"));
	connect(back, &QAbstractButton::clicked, this, [this] { if (mayLeave()) emit step(-1); });
	connect(next, &QAbstractButton::clicked, this, [this] { if (mayLeave()) emit step(1); });
	m_title = new QLabel;
	m_title->setAlignment(Qt::AlignCenter);
	m_title->setObjectName("heading");
	auto *close = new RaisedButton(glyph("x", Color::ink, "bold"));
	close->setToolTip(tr("Close"));
	connect(close, &QAbstractButton::clicked, this, [this] { if (mayLeave()) leave(); });
	// Files on this Mac can also open in their app; a drive's can't (the
	// app would get them decrypted onto the disk).
	m_outside = new RaisedButton(glyph("arrow-square-out", Color::ink, "bold"));
	m_outside->setToolTip(tr("Open With Default App"));
	connect(m_outside, &QAbstractButton::clicked, this, [this] { emit openOutside(m_entry); });
	header->addWidget(back);
	header->addWidget(next);
	// Zoom, for PDFs and pictures: out, the zoom (click to fit), in.
	m_zoomOut = new RaisedButton(glyph("magnifying-glass-minus", Color::ink, "bold"));
	m_zoomOut->setToolTip(tr("Zoom Out"));
	m_zoomLabel = new RaisedButton(QIcon(), tr("Fit"));
	m_zoomLabel->setToolTip(tr("Fit"));
	m_zoomLabel->setObjectName("zoomLabel");
	m_zoomLabel->setFixedHeight(30);
	m_zoomIn = new RaisedButton(glyph("magnifying-glass-plus", Color::ink, "bold"));
	m_zoomIn->setToolTip(tr("Zoom In"));
	connect(m_zoomOut, &QAbstractButton::clicked, this, [this] { zoomBy(1 / 1.25); });
	connect(m_zoomIn, &QAbstractButton::clicked, this, [this] { zoomBy(1.25); });
	connect(m_zoomLabel, &QAbstractButton::clicked, this, [this] { zoomToFit(); });
	// The title, and whether the file is encrypted where it's stored.
	auto *titled = new QHBoxLayout;
	titled->setSpacing(8);
	titled->addStretch();
	titled->addWidget(m_title);
	m_protection = new ProtectionBadge;
	m_protection->setObjectName("previewProtection");
	titled->addWidget(m_protection, 0, Qt::AlignVCenter);
	titled->addStretch();
	header->addLayout(titled, 1);
	header->addWidget(m_zoomOut);
	header->addWidget(m_zoomLabel);
	header->addWidget(m_zoomIn);
	m_saveState = new QLabel;
	m_saveState->setObjectName("rowDetail");
	header->addWidget(m_saveState);
	header->addWidget(m_outside);
	header->addWidget(close);
	column->addLayout(header);

	m_stack = new QStackedWidget;
	column->addWidget(m_stack, 1);
	m_message = new MessageView;
	m_stack->addWidget(m_message);
	connect(m_message, &MessageView::attachmentOpened, this, [this](const Entry &attachment) {
		const Entry message = m_entry;
		showEntry(attachment);
		m_messageBehind = message;
	});
	connect(m_message, &MessageView::attachmentCopied, this, &Preview::copyAsked);
	m_loading = new QLabel(tr("Loading…"));
	m_loading->setObjectName("emptyNote");
	m_loading->setAlignment(Qt::AlignCenter);
	m_loadingTimer = new QTimer(this);
	m_loadingTimer->setInterval(300);
	connect(m_loadingTimer, &QTimer::timeout, this, [this] {
		if (m_stack->currentWidget() != m_loading) return m_loadingTimer->stop();
		const auto size = [](qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); };
		const qint64 sofar = m_sofar ? std::min(m_sofar->load(), m_entry.size) : 0;
		m_loading->setText(sofar > 0 ? tr("Loading… %1 of %2").arg(size(sofar), size(m_entry.size)) : tr("Loading…"));
	});
	m_stack->addWidget(m_loading);
	m_image = new ImageView;
	m_imageArea = new QScrollArea;
	m_imageArea->setFrameShape(QFrame::NoFrame);
	m_imageArea->setWidgetResizable(true);
	m_imageArea->setAlignment(Qt::AlignCenter);
	m_imageArea->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
	m_imageArea->setWidget(m_image);
	m_stack->addWidget(m_imageArea);
	// Text is edited here and saved with Command-S through the daemon, which
	// writes beside the file and swaps it in (inside a drive, encrypted).
	// The text lives only in this window's memory.
	m_text = new QPlainTextEdit;
	m_text->setObjectName("previewText");
	m_text->setTabStopDistance(QFontMetricsF(m_text->font()).horizontalAdvance(' ') * 4);
	m_stack->addWidget(m_text);
	connect(m_text, &QPlainTextEdit::textChanged, this, [this] {
		if (m_loadingText || m_text->isReadOnly()) return;
		m_edited = true;
		showSaveState(tr("Edited · %1 saves").arg(QKeySequence(QKeySequence::Save).toString(QKeySequence::NativeText)));
	});
	for (const auto &[keys, by] : {std::pair{QKeySequence(QKeySequence::ZoomIn), 1.25}, std::pair{QKeySequence(Qt::CTRL | Qt::Key_Equal), 1.25},
								   std::pair{QKeySequence(QKeySequence::ZoomOut), 1 / 1.25}}) {
		auto *zoomKey = new QShortcut(keys, this, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
		connect(zoomKey, &QShortcut::activated, this, [this, by] { zoomBy(by); });
	}
	auto *fitKey = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_0), this, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
	connect(fitKey, &QShortcut::activated, this, [this] { zoomToFit(); });
	auto *saveKey = new QShortcut(QKeySequence::Save, this, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
	connect(saveKey, &QShortcut::activated, this, [this] { save(false); });
	// Zoom shows for PDFs and pictures only, whatever shows.
	connect(m_stack, &QStackedWidget::currentChanged, this, [this] { showZoom(); });
	m_playerDone = new QTimer(this);
	m_playerDone->setSingleShot(true);
	m_playerDone->setInterval(1500);
	connect(m_playerDone, &QTimer::timeout, this, &Preview::dropPlayer);
	m_pdfDocument = new QPdfDocument(this);
	m_pdf = new QPdfView;
	m_pdf->setDocument(m_pdfDocument);
	m_pdf->setPageMode(QPdfView::PageMode::MultiPage);
	m_pdf->setZoomMode(QPdfView::ZoomMode::FitToWidth);
	m_pdf->setObjectName("previewPdf");
	m_stack->addWidget(m_pdf);
	// Pinching and Command-scrolling zoom too.
	m_pdf->viewport()->installEventFilter(this);
	m_imageArea->viewport()->installEventFilter(this);

	m_mediaPane = new QWidget;
	m_media = new QVBoxLayout(m_mediaPane);
	auto *media = m_media;
	media->setContentsMargins(24, 0, 24, 16);
	auto *controls = new QHBoxLayout;
	m_play = new RaisedButton(glyph("pause", Color::ink, "fill"));
	m_play->setToolTip(tr("Play or Pause (Space)"));
	m_seek = new QSlider(Qt::Horizontal);
	m_time = new QLabel;
	m_time->setObjectName("caption");
	m_mute = new RaisedButton(glyph("speaker-high", Color::ink, "fill"));
	m_mute->setToolTip(tr("Mute"));
	m_volume = new QSlider(Qt::Horizontal);
	m_volume->setRange(0, 100);
	m_volume->setValue(100);
	m_volume->setFixedWidth(90);
	m_volume->setToolTip(tr("Volume"));
	m_fullScreen = new RaisedButton(glyph("arrows-out", Color::ink, "bold"));
	m_fullScreen->setToolTip(tr("Full Screen"));
	controls->addWidget(m_play);
	controls->addWidget(m_seek, 1);
	controls->addWidget(m_time);
	controls->addWidget(m_mute);
	controls->addWidget(m_volume);
	controls->addWidget(m_fullScreen);
	media->addLayout(controls);
	m_stack->addWidget(m_mediaPane);
	connect(m_play, &QAbstractButton::clicked, this, [this] {
		if (!m_player) return;
		m_player->playbackState() == QMediaPlayer::PlayingState ? m_player->pause() : m_player->play();
	});
	// Dragging shows where; letting go (or clicking the track) goes there:
	// every step of a drag would be a seek, each one a fetch from a drive.
	connect(m_seek, &QSlider::sliderMoved, this, [this](int position) {
		if (m_player) m_time->setText(clock(position) + " / " + clock(m_player->duration()));
	});
	connect(m_seek, &QSlider::sliderReleased, this, [this] {
		if (m_player) m_player->setPosition(m_seek->value());
	});
	connect(m_seek, &QSlider::actionTriggered, this, [this](int action) {
		if (action == QAbstractSlider::SliderMove || !m_player) return;
		QTimer::singleShot(0, this, [this] { m_player->setPosition(m_seek->value()); });
	});
	connect(m_volume, &QSlider::valueChanged, this, [this](int value) {
		if (m_audio) m_audio->setVolume(value / 100.0);
	});
	connect(m_mute, &QAbstractButton::clicked, this, [this] {
		if (!m_audio) return;
		m_audio->setMuted(!m_audio->isMuted());
		m_mute->setIcon(glyph(m_audio->isMuted() ? "speaker-slash" : "speaker-high", Color::ink, "fill"));
	});
	connect(m_fullScreen, &QAbstractButton::clicked, this, [this] {
		if (m_video) m_video->setFullScreen(!m_video->isFullScreen());
	});

	m_other = new QWidget;

	auto *other = new QVBoxLayout(m_other);
	other->addStretch();
	m_otherIcon = new QLabel;
	m_otherIcon->setAlignment(Qt::AlignCenter);
	m_otherNote = new QLabel;
	m_otherNote->setObjectName("emptyNote");
	m_otherNote->setAlignment(Qt::AlignCenter);
	m_otherNote->setWordWrap(true);
	other->addWidget(m_otherIcon);
	other->addWidget(m_otherNote);
	other->addStretch();
	m_stack->addWidget(m_other);
}

Preview::~Preview() { stop(); }

// The player is made on the first video or song, not at launch: setting up
// media asks the system about audio devices, the microphone among them.
void Preview::ensurePlayer() {
	if (m_player) return;
	m_video = new QVideoWidget;
	m_video->setStyleSheet("background: black;");
	// Full screen: Escape leaves it, Space pauses, a double-click toggles it.
	m_video->installEventFilter(this);
	m_media->insertWidget(0, m_video, 1);
	m_player = new QMediaPlayer(this);
	// Kept between players: it has the volume, and whether it's muted.
	if (!m_audio) {
		m_audio = new QAudioOutput(this);
		m_audio->setVolume(m_volume->value() / 100.0);
	}
	m_player->setAudioOutput(m_audio);
	m_player->setVideoOutput(m_video);
	connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
		m_play->setIcon(glyph(state == QMediaPlayer::PlayingState ? "pause" : "play", Color::ink, "fill"));
	});
	connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64 duration) { m_seek->setRange(0, int(duration)); });
	connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
		if (!m_seek->isSliderDown()) m_seek->setValue(int(position));
		m_time->setText(clock(position) + " / " + clock(m_player->duration()));
	});
}

void Preview::stop() {
	++m_request;
	// A read waiting on a slow drive ends now, so the player stops at once.
	if (m_device) m_device->abort();
	if (m_player) {
		m_player->stop();
		m_player->setSourceDevice(nullptr);
		m_player->setSource(QUrl());
	}
	m_device.reset();
	m_pdfDocument->close();
	delete m_pdfBuffer;
	m_pdfBuffer = nullptr;
	if (m_pdfDevice) m_pdfDevice->abort();
	m_pdfDevice.reset();
	m_message->clear();
	// The picture goes too: tens of megabytes, and from a drive a decrypted
	// copy, otherwise kept until the next picture.
	static_cast<ImageView *>(m_image)->setImage({});
	if (m_player) m_playerDone->start();
}

// The player goes a moment after its film or song does, unless another
// starts by then. Idle, it keeps its decoder, the frames decoded and the
// video's own buffers on the screen: over 100 MB for a 1080p film.
void Preview::dropPlayer() {
	if (!m_player || m_device || !m_player->source().isEmpty()) return;
	delete std::exchange(m_player, nullptr);
	delete std::exchange(m_video, nullptr);
}

void Preview::loadImage(const Entry &entry) {
	const int request = m_request;
	QPointer<Preview> self(this);
	const auto show = [self, request, entry](const Memory::Decoded &decoded) {
		QMetaObject::invokeMethod(self, [self, request, entry, decoded] {
			if (!self || request != self->m_request) return;
			if (!decoded.image.isNull()) return self->showImage(decoded.image);
			if (decoded.tooLarge)
				return self->showOther(entry, tr("Too large to show here (%1 × %2 pixels)")
												  .arg(decoded.size.width())
												  .arg(decoded.size.height()));
			self->showOther(entry, tr("This picture can't be shown"));
		});
	};
	// Decoded straight from the file, or from the drive in blocks: never
	// the whole file in memory first.
	if (!entry.localPath.isEmpty()) {
		QThreadPool::globalInstance()->start([entry, show] {
			QImageReader reader(entry.localPath);
			show(Memory::decodeWithin(reader, PictureBytes, 60000));
		});
		return;
	}
	Vault::access(m_daemon, driveOf(entry), [self, request, entry, show](std::optional<Vault::Access> access, const QString &error) {
		if (!self || request != self->m_request) return;
		if (!access) return self->showOther(entry, error);
		QThreadPool::globalInstance()->start([access, path = pathOf(entry), show, sofar = self->m_sofar] {
			Vault::Device device(*access, path, Vault::Device::measure(*access, path));
			device.setSofar(sofar);
			if (!device.open(QIODevice::ReadOnly)) return show({});
			QImageReader reader(&device);
			show(Memory::decodeWithin(reader, PictureBytes, 60000));
		});
	});
}

void Preview::loadPdfInBlocks(const Entry &entry) {
	const int request = m_request;
	QPointer<Preview> self(this);
	Vault::access(m_daemon, driveOf(entry), [self, request, entry](std::optional<Vault::Access> access, const QString &error) {
		if (!self || request != self->m_request) return;
		if (!access) return self->showOther(entry, error);
		const QString path = pathOf(entry);
		// Its size is asked away from the window, which a slow network
		// would otherwise stop.
		QThreadPool::globalInstance()->start([self, request, entry, path, access] {
			const qint64 size = Vault::Device::measure(*access, path);
			QMetaObject::invokeMethod(self, [self, request, entry, path, access, size] {
				if (!self || request != self->m_request) return;
				self->m_pdfDevice = std::make_unique<Vault::Device>(*access, path, size);
				if (!self->m_pdfDevice->open(QIODevice::ReadOnly)) return self->showOther(entry, tr("The file can't be read"));
				self->m_pdfDocument->load(self->m_pdfDevice.get());
				if (self->m_pdfDocument->status() == QPdfDocument::Status::Error)
					return self->showOther(entry, tr("This PDF can't be shown"));
				self->m_pdf->setZoomMode(QPdfView::ZoomMode::FitToWidth);
				self->m_stack->setCurrentWidget(self->m_pdf);
				self->showZoom();
			});
		});
	});
}

void Preview::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.fillRect(rect(), Color::app);
	painter.setPen(Color::appLine);
	painter.drawLine(0, 52, width(), 52);
}

void Preview::keyPressEvent(QKeyEvent *event) {
	// A film or a song: Space pauses, the arrows go back and on 5 seconds.
	if (m_player && m_stack->currentWidget() == m_mediaPane) {
		switch (event->key()) {
		case Qt::Key_Space: return m_play->click();
		case Qt::Key_Left: return m_player->setPosition(std::max<qint64>(0, m_player->position() - 5000));
		case Qt::Key_Right: return m_player->setPosition(m_player->position() + 5000);
		default: break;
		}
	}
	switch (event->key()) {
	case Qt::Key_Escape:
	case Qt::Key_Space:
		if (mayLeave()) leave();
		return;
	case Qt::Key_Left:
	case Qt::Key_Up:
		if (mayLeave()) emit step(-1);
		return;
	case Qt::Key_Right:
	case Qt::Key_Down:
		if (mayLeave()) emit step(1);
		return;
	default: QWidget::keyPressEvent(event);
	}
}

void Preview::loadBytes(const Entry &entry, qint64 limit, std::function<void(const QByteArray &)> show) {
	const int request = m_request;
	QPointer<Preview> self(this);
	if (!entry.localPath.isEmpty()) {
		// Read away from the window, so a large or slow file doesn't stop it.
		QThreadPool::globalInstance()->start([self, request, entry, limit, show] {
			QFile file(entry.localPath);
			const bool opened = file.open(QIODevice::ReadOnly);
			const QByteArray bytes = opened ? file.read(limit) : QByteArray();
			const QString error = opened ? QString() : file.errorString();
			QMetaObject::invokeMethod(self, [self, request, entry, bytes, error, show] {
				if (!self || request != self->m_request) return;
				if (!error.isEmpty()) return self->showOther(entry, error);
				show(bytes);
			});
		});
		return;
	}
	Vault::access(m_daemon, driveOf(entry), [self, request, entry, limit, show](std::optional<Vault::Access> access, const QString &error) {
		if (!self || request != self->m_request) return;
		if (!access) return self->showOther(entry, error);
		QThreadPool::globalInstance()->start([self, request, entry, limit, show, access, sofar = self->m_sofar] {
			const Vault::Reply reply = Vault::get(*access, pathOf(entry), 0, limit - 1, Vault::ReadLimit, sofar.get());
			QMetaObject::invokeMethod(self, [self, request, entry, reply, show] {
				if (!self || request != self->m_request) return;
				if (!reply.error.isEmpty()) return self->showOther(entry, reply.error);
				show(reply.body);
			});
		});
	});
}

bool Preview::shows(const Entry &entry) {
	if (entry.directory) return false;
	const QString kind = FileModel::kindOf(entry);
	return kind == "Image" || kind.startsWith("Text") || kind == "Document_srt" || kind == "Document_pdf" || kind == "Video" ||
		   kind == "Audio";
}

void Preview::showEntry(Entry shown) {
	stop();
	if (m_video && m_video->isFullScreen()) m_video->setFullScreen(false);
	m_edited = false;
	m_messageBehind.reset();
	showSaveState({});
	m_entry = std::move(shown);
	const Entry &entry = m_entry;
	m_title->setText(entry.name);
	m_protection->setProtection(m_protectionOf ? m_protectionOf(entry) : Protection{});
	m_outside->setVisible(!entry.localPath.isEmpty());
	m_loading->setText(tr("Loading…"));
	m_sofar = std::make_shared<std::atomic<qint64>>(0);
	m_loadingTimer->start();
	m_stack->setCurrentWidget(m_loading);
	setFocus();
	const QString kind = FileModel::kindOf(entry);
	if (entry.directory) return showOther(entry, tr("A folder"));
	if (m_isMessage && m_isMessage(entry)) return loadMessage(entry);
	if (kind == "Image") return loadImage(entry);
	if (kind.startsWith("Text") || kind == "Document_srt")
		return loadBytes(entry, entry.size > EditLimit ? TextLimit : EditLimit + 1,
						 [this](const QByteArray &bytes) { showText(bytes); });
	if (kind == "Document_pdf") {
		if (!entry.localPath.isEmpty()) return showPdf({}, entry.localPath);
		if (entry.size <= PdfWholeLimit) return loadBytes(entry, PdfWholeLimit, [this](const QByteArray &bytes) { showPdf(bytes, {}); });
		return loadPdfInBlocks(entry);
	}
	if (kind == "Video" || kind == "Audio") {
		if (!entry.localPath.isEmpty()) return showMedia(entry, std::nullopt);
		const int request = m_request;
		QPointer<Preview> self(this);
		return Vault::access(m_daemon, driveOf(entry), [self, request, entry](std::optional<Vault::Access> access, const QString &error) {
			if (!self || request != self->m_request) return;
			if (!access) return self->showOther(entry, error);
			self->showMedia(entry, access);
		});
	}
	showOther(entry, entry.localPath.isEmpty() ? tr("No preview for this kind of file") : tr("No preview: Open shows it in its app"));
}

bool Preview::mayLeave() {
	if (!m_edited) return true;
	if (!Sheet::confirm(this, tr("Discard your changes to “%1”?").arg(m_entry.name),
						tr("They aren’t saved. %1 saves them.").arg(QKeySequence(QKeySequence::Save).toString(QKeySequence::NativeText)),
						tr("Discard"), true))
		return false;
	m_edited = false;
	return true;
}

void Preview::showSaveState(const QString &state) { m_saveState->setText(state); }

void Preview::save(bool overwrite) {
	if (m_stack->currentWidget() != m_text || m_text->isReadOnly() || m_saving || (!m_edited && !overwrite)) return;
	m_saving = true;
	showSaveState(tr("Saving…"));
	// The document as typed (toPlainText would turn no-break spaces into
	// spaces), with the file's own line endings.
	QString contents = m_text->document()->toRawText();
	contents.replace(QChar::ParagraphSeparator, '\n').replace(QChar::LineSeparator, '\n');
	if (m_crlf) contents.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
	const QJsonObject input{{"path", m_entry.sdPath},
							{"contents", contents},
							{"expected_modified", overwrite || m_loadedModified.isEmpty() ? QJsonValue(QJsonValue::Null)
																						 : QJsonValue(m_loadedModified)}};
	QPointer<Preview> self(this);
	const int request = m_request;
	Rpc::action(m_daemon, "files.writeText", m_library, input, [self, request, contents](const QJsonValue &result, const QString &error) {
		if (!self || request != self->m_request) return;
		self->m_saving = false;
		if (!error.isEmpty()) {
			// Changed since it was opened: overwritten only after asking.
			if (error.contains("changed on disk")) {
				if (Sheet::confirm(self, tr("“%1” changed since you opened it").arg(self->m_entry.name),
								   tr("Replace it with your version?"), tr("Replace"), true))
					return self->save(true);
				return self->showSaveState(tr("Not saved: the file changed"));
			}
			return self->showSaveState(tr("Not saved: %1").arg(Rpc::readable(error)));
		}
		self->m_loadedModified = result.toObject().value("modified").toString();
		// Typing during the save leaves the newer text unsaved.
		QString now = self->m_text->document()->toRawText();
		now.replace(QChar::ParagraphSeparator, '\n').replace(QChar::LineSeparator, '\n');
		if (self->m_crlf) now.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
		self->m_edited = now != contents;
		self->showSaveState(self->m_edited ? tr("Edited") : tr("Saved"));
		emit self->saved();
	});
}

// The zoom controls show for PDFs and pictures, with the zoom in use.
void Preview::showZoom() {
	if (!m_zoomOut || !m_pdf || !m_imageArea) return;
	const bool pdf = m_stack->currentWidget() == m_pdf;
	const bool image = m_stack->currentWidget() == m_imageArea;
	for (QWidget *control : {static_cast<QWidget *>(m_zoomOut), static_cast<QWidget *>(m_zoomLabel), static_cast<QWidget *>(m_zoomIn)})
		control->setVisible(pdf || image);
	QString shown = tr("Fit");
	if (pdf && m_pdf->zoomMode() == QPdfView::ZoomMode::Custom) shown = QStringLiteral("%1%").arg(qRound(m_pdf->zoomFactor() * 100));
	if (image && static_cast<ImageView *>(m_image)->zoom() > 0)
		shown = QStringLiteral("%1%").arg(qRound(static_cast<ImageView *>(m_image)->zoom() * 100));
	m_zoomLabel->setText(shown);
	m_zoomLabel->updateGeometry();
}

// The zoom shown now, fitted or not, as a factor of actual size.
qreal Preview::currentZoom() const {
	if (m_stack->currentWidget() == m_imageArea) {
		auto *view = static_cast<ImageView *>(m_image);
		return view->zoom() > 0 ? view->zoom() : view->fitZoom();
	}
	if (m_pdf->zoomMode() == QPdfView::ZoomMode::Custom) return m_pdf->zoomFactor();
	// Fitted to the width: the page's width in the view's.
	const QSizeF page = m_pdfDocument->pagePointSize(std::max(0, m_pdf->pageNavigator()->currentPage()));
	if (page.isEmpty()) return 1;
	const qreal pixelsPerPoint = logicalDpiX() / 72.0;
	return (m_pdf->viewport()->width() - 2 * m_pdf->documentMargins().left()) / (page.width() * pixelsPerPoint);
}

void Preview::zoomBy(qreal factor) {
	const qreal next = std::clamp(currentZoom() * factor, 0.1, 8.0);
	if (m_stack->currentWidget() == m_pdf) {
		m_pdf->setZoomMode(QPdfView::ZoomMode::Custom);
		m_pdf->setZoomFactor(next);
	} else if (m_stack->currentWidget() == m_imageArea) {
		static_cast<ImageView *>(m_image)->setZoom(next);
	} else {
		return;
	}
	showZoom();
}

void Preview::zoomToFit() {
	if (m_stack->currentWidget() == m_pdf) m_pdf->setZoomMode(QPdfView::ZoomMode::FitToWidth);
	else if (m_stack->currentWidget() == m_imageArea) static_cast<ImageView *>(m_image)->setZoom(0);
	showZoom();
}

bool Preview::eventFilter(QObject *watched, QEvent *event) {
	// Pinching, or scrolling with Command held, zooms a PDF or a picture.
	if (watched == m_pdf->viewport() || watched == m_imageArea->viewport()) {
		if (event->type() == QEvent::NativeGesture) {
			auto *gesture = static_cast<QNativeGestureEvent *>(event);
			if (gesture->gestureType() == Qt::ZoomNativeGesture) {
				zoomBy(1 + gesture->value());
				return true;
			}
		}
		if (event->type() == QEvent::Wheel && (static_cast<QWheelEvent *>(event)->modifiers() & Qt::ControlModifier)) {
			zoomBy(static_cast<QWheelEvent *>(event)->angleDelta().y() > 0 ? 1.1 : 1 / 1.1);
			return true;
		}
	}
	if (watched == m_video) {
		if (event->type() == QEvent::MouseButtonDblClick) {
			m_video->setFullScreen(!m_video->isFullScreen());
			return true;
		}
		if (event->type() == QEvent::KeyPress && m_video->isFullScreen()) {
			const int key = static_cast<QKeyEvent *>(event)->key();
			if (key == Qt::Key_Escape) m_video->setFullScreen(false);
			else if (key == Qt::Key_Space) m_play->click();
			else if (key == Qt::Key_Left || key == Qt::Key_Right) keyPressEvent(static_cast<QKeyEvent *>(event));
			return true;
		}
	}
	return QWidget::eventFilter(watched, event);
}

void Preview::showImage(const QImage &image) {
	static_cast<ImageView *>(m_image)->setImage(image);
	m_stack->setCurrentWidget(m_imageArea);
	showZoom();
}

void Preview::showText(const QByteArray &bytes) {
	// Larger files, or ones that aren't text, show without editing (the
	// daemon refuses to save more than 32 MB too).
	const bool binary = bytes.left(8192).contains('\0');
	const bool tooLarge = bytes.size() > EditLimit || m_entry.size > EditLimit;
	// Saving writes back what's edited: only text read whole, as UTF-8.
	QStringDecoder utf8(QStringDecoder::Utf8);
	QString text = utf8(bytes);
	const bool notUtf8 = utf8.hasError();
	if (notUtf8) text = QString::fromLatin1(bytes);
	// Lines kept as the file ends them.
	m_crlf = text.contains(QStringLiteral("\r\n"));
	if (m_crlf) text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
	m_loadingText = true;
	m_text->setReadOnly(binary || tooLarge || notUtf8);
	m_text->setPlainText(text);
	m_text->moveCursor(QTextCursor::Start);
	m_loadingText = false;
	m_edited = false;
	m_loadedModified = m_entry.modified.isValid() ? m_entry.modified.toUTC().toString(Qt::ISODate) : QString();
	showSaveState(binary	 ? tr("A binary file: shown, not editable")
				  : tooLarge ? tr("Too large to edit here (32 MB at most)")
				  : notUtf8	 ? tr("Not UTF-8 text: shown, not editable")
							 : QString());
	m_stack->setCurrentWidget(m_text);
	if (!m_text->isReadOnly()) m_text->setFocus();
}

void Preview::showPdf(const QByteArray &bytes, const QString &localPath) {
	if (!localPath.isEmpty()) {
		m_pdfDocument->load(localPath);
	} else {
		m_pdfBuffer = new QBuffer(this);
		m_pdfBuffer->setData(bytes);
		m_pdfBuffer->open(QIODevice::ReadOnly);
		m_pdfDocument->load(m_pdfBuffer);
	}
	if (m_pdfDocument->status() == QPdfDocument::Status::Error) return showOther(m_entry, tr("This PDF can't be shown"));
	m_pdf->setZoomMode(QPdfView::ZoomMode::FitToWidth);
	m_stack->setCurrentWidget(m_pdf);
	showZoom();
}

void Preview::showMedia(const Entry &entry, const std::optional<Vault::Access> &access) {
	m_playerDone->stop();
	ensurePlayer();
	if (access) {
		// Streamed from the drive in blocks (fetched ahead, in memory only;
		// see Vault::Device). Its size is asked away from the window, which
		// a slow network would otherwise stop.
		const int request = m_request;
		QPointer<Preview> self(this);
		const QString path = pathOf(entry);
		QThreadPool::globalInstance()->start([self, request, entry, path, access] {
			const qint64 size = Vault::Device::measure(*access, path);
			QMetaObject::invokeMethod(self, [self, request, entry, path, access, size] {
				if (!self || request != self->m_request) return;
				self->m_device = std::make_unique<Vault::Device>(*access, path, size);
				if (!self->m_device->open(QIODevice::ReadOnly)) return self->showOther(entry, tr("The file can't be read"));
				self->m_player->setSourceDevice(self->m_device.get(), QUrl(entry.name));
				self->m_video->setVisible(FileModel::kindOf(entry) == "Video");
				self->m_stack->setCurrentWidget(self->m_mediaPane);
				self->m_player->play();
			});
		});
		return;
	} else {
		m_player->setSource(QUrl::fromLocalFile(entry.localPath));
	}
	m_video->setVisible(FileModel::kindOf(entry) == "Video");
	m_stack->setCurrentWidget(m_mediaPane);
	m_player->play();
}

bool Preview::holdsPicture() const { return !static_cast<ImageView *>(m_image)->empty(); }

void Preview::leave() {
	if (m_messageBehind) return showEntry(*std::exchange(m_messageBehind, std::nullopt));
	emit closed();
}

// A message of a mailbox: its text and what's attached, and the pictures it
// carries within itself. Pictures it only links to are never fetched: they
// tell the sender when, and from where, it's read.
void Preview::loadMessage(const Entry &entry) {
	const int request = m_request;
	QPointer<Preview> self(this);
	Vault::access(m_daemon, driveOf(entry), [self, request, entry](std::optional<Vault::Access> access, const QString &error) {
		if (!self || request != self->m_request) return;
		if (!access) return self->showOther(entry, error);
		QThreadPool::globalInstance()->start([self, request, entry, access] {
			const Vault::Reply reply = Vault::get(*access, pathOf(entry) + "/.view");
			const QJsonObject message = QJsonDocument::fromJson(reply.body).object();
			QHash<QString, QByteArray> pictures;
			qint64 left = 24ll << 20;
			const QString html = message.value("html").toString();
			for (const QJsonValue &value : message.value("attachments").toArray()) {
				const QJsonObject part = value.toObject();
				const QString cid = part.value("cid").toString();
				const qint64 size = part.value("size").toInteger();
				if (cid.isEmpty() || size > left || !html.contains("cid:" + cid)) continue;
				left -= size;
				pictures.insert(cid, Vault::get(*access, pathOf(entry) + "/" + part.value("path").toString()).body);
			}
			QMetaObject::invokeMethod(self, [self, request, entry, reply, message, pictures] {
				if (!self || request != self->m_request) return;
				if (!reply.error.isEmpty()) return self->showOther(entry, reply.error);
				self->m_message->show(entry, message, pictures);
				self->m_stack->setCurrentWidget(self->m_message);
			});
		});
	});
}

QString Preview::messageText() const { return m_stack->currentWidget() == m_message ? m_message->text() : QString(); }

QString Preview::note() const { return m_stack->currentWidget() == m_other ? m_otherNote->text() : QString(); }

void Preview::showOther(const Entry &entry, const QString &note) {
	m_otherIcon->setPixmap(kind(FileModel::kindOf(entry)).pixmap(QSize(128, 128), devicePixelRatio()));
	m_otherNote->setText(entry.name + "\n" + note);
	m_stack->setCurrentWidget(m_other);
}
