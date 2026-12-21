#pragma once

#include <QFrame>
#include <QHash>
#include <QJsonObject>

class QLabel;
class QVBoxLayout;
class RaisedButton;

// The jobs, as the daemon's events describe them: copies, uploads and
// deletes with their progress; a stop button each.
class JobsPanel : public QFrame {
	Q_OBJECT
public:
	explicit JobsPanel(QWidget *parent = nullptr);
	void handle(const QString &type, const QJsonObject &payload);
	int running() const;

signals:
	void cancel(const QString &jobId);
	void changed();
	void finished(const QString &jobType);

protected:
	void paintEvent(QPaintEvent *) override;

private:
	struct Job {
		QString type;
		QString title;
		QString detail;
		double progress = 0; // 0..1, or -1 while unknown
		QString state;		 // running, completed, failed, cancelled
	};
	// A job's row, kept while the job is listed and updated in place (a
	// row made anew at each progress event would take its Stop button
	// from under the pointer).
	struct Row {
		QWidget *widget = nullptr;
		QLabel *title = nullptr;
		class Bar *bar = nullptr;
		QLabel *detail = nullptr;
		RaisedButton *stop = nullptr;
	};
	void rebuild();
	static QString titleOf(const QString &type, const QJsonObject &progress);

	QVBoxLayout *m_rows = nullptr;
	QLabel *m_none = nullptr;
	QHash<QString, Job> m_jobs;
	QHash<QString, Row> m_rowOf;
	QStringList m_order;
};
