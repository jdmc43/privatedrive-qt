#pragma once

#include "Dialogs.h"

#include <QString>

class Daemon;
class QLabel;
class QProgressBar;
class QTimer;

// How fast something comes, evened out, and how long the rest will take.
class Rate {
public:
	void reset();
	// `sofar` has come by now.
	void add(qint64 sofar);
	double perSecond() const { return m_rate; }
	// "1.2 of 2.8 GB, 5.4 MB a second, about 5 minutes left", as far as known.
	QString words(qint64 done, qint64 total) const;

private:
	qint64 m_last = 0;
	qint64 m_lastAt = 0;
	double m_rate = 0;
};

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
	// What's going on, how much and how fast; `part` from 0 to 1, or -1 when
	// it isn't known.
	void changed(const QString &stage, const QString &detail, double part);

private:
	Daemon *m_daemon;
	QTimer *m_timer;
	bool m_asking = false;
	Rate m_rate;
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
