#pragma once

#include "Dialogs.h"

class Daemon;
class QLabel;
class QProgressBar;
class QTimer;

// How the opening of an archive or a container is going, as its helper
// tells it: how much of its list of files is read, or else how much its
// drive has sent.
class OpeningProgress : public QObject {
	Q_OBJECT
public:
	explicit OpeningProgress(Daemon *daemon, QObject *parent);
	void start();
	void stop();

signals:
	// `part` from 0 to 1, or -1 when it isn't known.
	void changed(const QString &text, double part);

private:
	Daemon *m_daemon;
	QTimer *m_timer;
	bool m_asking = false;
	qint64 m_last = 0;
	qint64 m_lastAt = 0;
	double m_rate = 0;
};

// Shown while a zip archive or a mailbox opens, once it's taken a moment.
// Cancelling it ends the opening.
class OpeningSheet : public Sheet {
	Q_OBJECT
public:
	OpeningSheet(Daemon *daemon, const QString &name, QWidget *parent);
	// It opened, or couldn't: goes, cancelling nothing.
	void finish();

private:
	bool m_finished = false;
	OpeningProgress *m_progress;
};
