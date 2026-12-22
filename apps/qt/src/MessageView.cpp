#include "MessageView.h"

#include "Dialogs.h"
#include "Theme.h"
#include "Widgets.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QImageReader>
#include <QBuffer>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QRegularExpression>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

using namespace Theme;

// The message's text. Whatever it asks for comes from the message itself or
// not at all.
class MessageBody : public QTextBrowser {
public:
	MessageBody() {
		setOpenLinks(false);
		setFrameShape(QFrame::NoFrame);
		setInputMethodHints(Qt::ImhSensitiveData);
		setContextMenuPolicy(Qt::NoContextMenu);
	}
	QHash<QString, QByteArray> pictures;

	QVariant loadResource(int type, const QUrl &name) override {
		if (type != QTextDocument::ImageResource || name.scheme() != "cid") return QByteArray("");
		QByteArray bytes = pictures.value(name.path());
		QBuffer buffer(&bytes);
		buffer.open(QIODevice::ReadOnly);
		QImageReader reader(&buffer);
		// A picture as large as the text is wide, at most.
		if (const QSize size = reader.size(); size.width() > 900) reader.setScaledSize(size.scaled(900, 4000, Qt::KeepAspectRatio));
		return reader.read();
	}
};

MessageView::MessageView(QWidget *parent) : QWidget(parent) {
	auto *column = new QVBoxLayout(this);
	column->setContentsMargins(28, 6, 28, 18);
	column->setSpacing(6);
	const auto label = [&](const char *name) {
		auto *made = new QLabel;
		// Never read as HTML: a sender writes these.
		made->setTextFormat(Qt::PlainText);
		made->setWordWrap(true);
		made->setObjectName(name);
		column->addWidget(made);
		return made;
	};
	m_subject = label("heading");
	m_people = label("rowDetail");
	m_note = label("caption");
	m_attachments = new QWidget;
	m_attachmentRows = new QVBoxLayout(m_attachments);
	m_attachmentRows->setContentsMargins(0, 2, 0, 4);
	m_attachmentRows->setSpacing(4);
	column->addWidget(m_attachments);
	m_body = new MessageBody;
	m_body->setObjectName("messageBody");
	column->addWidget(m_body, 1);
	connect(m_body, &QTextBrowser::anchorClicked, this, [this](const QUrl &link) {
		if (link.scheme() != "https" && link.scheme() != "http" && link.scheme() != "mailto") return;
		// Where it goes, which its words needn't say.
		if (Sheet::confirm(this, tr("Open this link in your browser?"), link.toString(QUrl::FullyEncoded).left(600), tr("Open Link"), false))
			QDesktopServices::openUrl(link);
	});
}

void MessageView::show(const Entry &message, const QJsonObject &view, const QHash<QString, QByteArray> &pictures) {
	clear();
	const QString subject = view.value("subject").toString().simplified();
	m_subject->setText(subject.isEmpty() ? tr("No subject") : subject);
	QStringList people;
	if (const QString from = view.value("from").toString(); !from.isEmpty()) people << tr("From %1").arg(from);
	if (const QString to = view.value("to").toString(); !to.isEmpty()) people << tr("To %1").arg(to.left(600));
	if (const QString cc = view.value("cc").toString(); !cc.isEmpty()) people << tr("Cc %1").arg(cc.left(600));
	if (view.value("date").isDouble())
		people << QLocale().toString(QDateTime::fromSecsSinceEpoch(view.value("date").toInteger()), QLocale::LongFormat);
	m_people->setText(people.join('\n'));

	const QJsonObject cloud = message.sdPath.value("Cloud").toObject();
	for (const QJsonValue &value : view.value("attachments").toArray()) {
		const QJsonObject part = value.toObject();
		// Within the text already.
		if (pictures.contains(part.value("cid").toString())) continue;
		Entry attachment;
		attachment.name = part.value("name").toString();
		attachment.size = part.value("size").toInteger();
		attachment.modified = message.modified;
		QJsonObject at = cloud;
		at.insert("path", cloud.value("path").toString() + "/" + part.value("path").toString());
		attachment.sdPath = {{"Cloud", at}};
		auto *row = new QHBoxLayout;
		row->setSpacing(6);
		auto *open = new RaisedButton(glyph("paperclip", Color::ink, "bold"),
									  attachment.name + "  " + QLocale().formattedDataSize(attachment.size, 0, QLocale::DataSizeSIFormat));
		open->setToolTip(tr("Show “%1”").arg(attachment.name));
		auto *copy = new RaisedButton(glyph("copy", Color::ink, "bold"));
		copy->setToolTip(tr("Copy “%1”").arg(attachment.name));
		connect(open, &QAbstractButton::clicked, this, [this, attachment] { emit attachmentOpened(attachment); });
		connect(copy, &QAbstractButton::clicked, this, [this, attachment] { emit attachmentCopied(attachment); });
		row->addWidget(open);
		row->addWidget(copy);
		row->addStretch();
		m_attachmentRows->addLayout(row);
	}
	m_attachments->setVisible(m_attachmentRows->count() > 0);

	m_body->pictures = pictures;
	const QString html = view.value("html").toString();
	QStringList notes;
	if (view.value("shortened").toBool()) notes << tr("A very long message: its beginning is shown.");
	if (html.isEmpty()) {
		m_body->setStyleSheet({});
		m_body->setPlainText(view.value("text").toString());
	} else {
		static const QRegularExpression remote("(src|background)\\s*=\\s*[\"']?\\s*(https?:)?//", QRegularExpression::CaseInsensitiveOption);
		if (html.contains(remote)) notes << tr("Pictures from the internet aren’t loaded: they tell the sender you opened this.");
		// Written for a white page, as most mail is.
		m_body->setStyleSheet("QTextBrowser { background: white; color: #1c1c1e; border-radius: 6px; padding: 10px; }");
		m_body->setHtml(html);
	}
	m_note->setText(notes.join(' '));
	m_note->setVisible(!notes.isEmpty());
	m_body->moveCursor(QTextCursor::Start);
}

void MessageView::clear() {
	m_body->pictures.clear();
	m_body->clear();
	m_subject->clear();
	m_people->clear();
	m_note->clear();
	while (QLayoutItem *item = m_attachmentRows->takeAt(0)) {
		if (QLayout *row = item->layout())
			while (QLayoutItem *inner = row->takeAt(0)) {
				if (inner->widget()) inner->widget()->deleteLater();
				delete inner;
			}
		delete item;
	}
}

QString MessageView::text() const {
	return QStringList{m_subject->text(), m_people->text(), m_note->isVisibleTo(this) ? m_note->text() : QString(), m_body->toPlainText()}.join(" | ").simplified();
}
