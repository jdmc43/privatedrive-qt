#pragma once

#include <QAbstractButton>
#include <QIcon>
#include <QWidget>

class QMimeData;

// A raised button: round (icon only) or a pill (icon and text). Checked,
// it takes the glossy selection.
class RaisedButton : public QAbstractButton {
	Q_OBJECT
public:
	RaisedButton(const QIcon &icon, const QString &text = {}, QWidget *parent = nullptr);
	void setTrailing(const QIcon &icon) { m_trailing = icon; update(); }
	// The default action of a dialog: always the glossy accent.
	void setPrimary(bool primary) { m_primary = primary; update(); }
	// A count drawn in a small accent badge (jobs running); 0 for none.
	void setBadge(int count) { m_badge = count; update(); }
	QSize sizeHint() const override;

protected:
	void paintEvent(QPaintEvent *) override;
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }

private:
	QIcon m_trailing;
	bool m_primary = false;
	int m_badge = 0;
};

// Back and forward as one segmented control.
class SegmentedPair : public QWidget {
	Q_OBJECT
public:
	SegmentedPair(const QIcon &left, const QIcon &right, QWidget *parent = nullptr);
	QAbstractButton *left() const { return m_left; }
	QAbstractButton *right() const { return m_right; }
	QSize sizeHint() const override { return {72, 32}; }

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QAbstractButton *m_left;
	QAbstractButton *m_right;
};

// A sidebar row: icon and title; checked, the glossy selection.
class SidebarItem : public QAbstractButton {
	Q_OBJECT
public:
	SidebarItem(const QIcon &icon, const QString &title, const QString &target, QWidget *parent = nullptr);
	QString target() const { return m_target; }
	void setStatus(const QString &tooltip, bool dim);
	// A small mark at the right: a drive's lock, closed or open.
	void setMark(const QIcon &mark) {
		m_mark = mark;
		update();
	}
	QSize sizeHint() const override { return {200, 32}; }

signals:
	// Files dropped on the row: they go to its folder or drive.
	void dropped(const QMimeData *data);

protected:
	void paintEvent(QPaintEvent *) override;
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }
	void dragEnterEvent(QDragEnterEvent *event) override;
	void dragLeaveEvent(QDragLeaveEvent *event) override;
	void dropEvent(QDropEvent *event) override;

private:
	QIcon m_mark;
	QString m_target;
	bool m_dim = false;
	bool m_dropping = false;
};

// A section caption in the sidebar: small, uppercase, embossed.
class SidebarHeading : public QWidget {
	Q_OBJECT
public:
	explicit SidebarHeading(const QString &title, QWidget *parent = nullptr);
	QSize sizeHint() const override { return {200, 24}; }

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QString m_title;
};
