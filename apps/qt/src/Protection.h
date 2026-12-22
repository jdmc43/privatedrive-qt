#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QWidget>

// Whether files are encrypted where they're stored, and how: said wherever
// files show (the top bar, the inspector, Quick Preview), as the Tauri
// app's protection badge and storage section say it.
struct Protection {
	bool encrypted = false;
	// "Encrypted drive “Photos”", "VeraCrypt container “a.hc”", "This Mac".
	QString where;
	// Where the encrypted data is kept: the vault, the container's file.
	QString storedAt;
	// The ciphers, for contents and for names.
	QString contents;
	QString names;
	// What that means for the files shown, in a sentence or two.
	QString note;

	// For a place (an SdPath), from the drives and containers listed.
	static Protection of(const QJsonObject &sdPath, const QJsonArray &drives, const QJsonArray &containers);
	// Where an opened container is: its path, and the drive that's in.
	static QString containerPlace(const QJsonObject &container, const QJsonArray &drives, const QJsonArray &containers);
};

// "Encrypted" in blue with a closed lock, or "Not encrypted" in red with an
// open one; its tooltip says what that means.
class ProtectionBadge : public QWidget {
	Q_OBJECT
public:
	explicit ProtectionBadge(QWidget *parent = nullptr);
	void setProtection(const Protection &protection);
	bool encrypted() const { return m_encrypted; }
	QString text() const;
	QSize sizeHint() const override;

protected:
	void paintEvent(QPaintEvent *) override;

private:
	bool m_encrypted = false;
	bool m_set = false;
};
