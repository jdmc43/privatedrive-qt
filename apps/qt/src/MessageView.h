#pragma once

#include "FileModel.h"

#include <QHash>
#include <QJsonObject>
#include <QWidget>

class QHBoxLayout;
class QLabel;
class QVBoxLayout;

// A mail message: who, when and about what, its text, and its attachments.
// It reaches nothing outside itself: no picture, style or font is fetched,
// and a link opens only once its whole address was shown and agreed to.
class MessageView : public QWidget {
	Q_OBJECT
public:
	explicit MessageView(QWidget *parent = nullptr);
	void show(const Entry &message, const QJsonObject &view, const QHash<QString, QByteArray> &pictures);
	void clear();
	// What it shows, as text (for tests).
	QString text() const;

signals:
	void attachmentOpened(const Entry &attachment);
	void attachmentCopied(const Entry &attachment);

private:
	QLabel *m_subject;
	QLabel *m_people;
	QLabel *m_note;
	QWidget *m_attachments;
	QVBoxLayout *m_attachmentRows;
	class MessageBody *m_body;
};
