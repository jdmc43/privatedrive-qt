#pragma once

#include "Dialogs.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>

class Daemon;
class QCheckBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QSlider;
class QStackedWidget;
class QVBoxLayout;
class RaisedButton;

// Encrypted drives and containers, as the Tauri app manages them
// (packages/interface/src/components/Drives): adding a drive on some
// storage (signing in for Google Drive and Dropbox), showing a new vault's
// key once, signing in again, mounting for other apps, and opening a
// VeraCrypt container or LUKS volume with its password.
namespace Drives {

// One thing a storage asks for; `key` is rclone's own option name.
struct Field {
	QString key;
	QString label;
	QString placeholder;
	bool secret = false;
	bool optional = false;
	// A file on this Mac, with Choose… opening at this folder.
	QString file;
};

struct Backend {
	QString id;
	QString title;
	QString subtitle;
	QString icon; // a kind picture
	QList<Field> fields;
	QString pathLabel;
	QString pathPlaceholder;
	// Signed in to on the provider's page: the provider's name.
	QString signIn;
	// Where to make one's own OAuth app.
	QString consoleName;
	QString consoleUrl;
	QString consoleSteps;
	QString note;
};

// Each storage, in the order offered.
const QList<Backend> &backends();
const Backend *backend(const QString &id);

// The kind picture for a drive's storage.
QString iconOf(const QString &backend);
// Whether a storage can be added as it is, not encrypted.
bool canBePlain(const QString &backend);

// "password:salt" (a saved key) or a passphrase, as the daemon takes it.
QJsonObject parseKey(const QString &text);
QString formatKey(const QJsonObject &keys);

// Show a new vault's key once, to be saved; PrivateDrive keeps no copy.
void showNewKey(QWidget *parent, const QJsonObject &drive, const QJsonObject &keys);

} // namespace Drives

// Add a drive: an encrypted one (where its files live, then a new vault with
// a generated key or a passphrase, or an existing one), or a storage's files
// as they are (another computer's whole file system over SSH, a share).
class AddDriveSheet : public Sheet {
	Q_OBJECT
public:
	AddDriveSheet(Daemon *daemon, QJsonArray drives, QWidget *parent);
	~AddDriveSheet() override;

signals:
	// Added: the drive, and a new vault's keys (empty for an existing vault
	// or one a passphrase opens).
	void added(const QJsonObject &drive, const QJsonObject &keys, bool passphrase);

private:
	void showPicker();
	void showForm(const QString &backend);
	void startSignIn();
	void cancelSignIn();
	void updateSignIn();
	void updateComplete();
	void updatePassphrase();
	void submit();
	QString driveName() const;

	Daemon *m_daemon;
	QJsonArray m_drives;
	const Drives::Backend *m_backend = nullptr;
	RaisedButton *m_back = nullptr;
	// A vault on the storage, or the storage's files as they are.
	bool m_encrypted = true;

	// The form.
	QHash<QString, QLineEdit *> m_fields;
	QLineEdit *m_path = nullptr;
	QLineEdit *m_name = nullptr;
	QLabel *m_signInNote = nullptr;
	RaisedButton *m_signInButton = nullptr;
	QCheckBox *m_reuse = nullptr;
	QCheckBox *m_ownApp = nullptr;
	QWidget *m_appPanel = nullptr;
	QLineEdit *m_clientId = nullptr;
	QLineEdit *m_clientSecret = nullptr;
	RaisedButton *m_newVault = nullptr;
	RaisedButton *m_existingVault = nullptr;
	QLabel *m_vaultNote = nullptr;
	QWidget *m_existingPanel = nullptr;
	QLineEdit *m_key = nullptr;
	QWidget *m_newPanel = nullptr;
	RaisedButton *m_generated = nullptr;
	RaisedButton *m_usePassphrase = nullptr;
	QWidget *m_passphrasePanel = nullptr;
	QLineEdit *m_passphrase = nullptr;
	QLineEdit *m_repeat = nullptr;
	QSlider *m_words = nullptr;
	QLabel *m_wordCount = nullptr;
	QWidget *m_strengthBar = nullptr;
	QLabel *m_strengthNote = nullptr;
	QLabel *m_strengthLevel = nullptr;
	QLabel *m_mismatch = nullptr;
	QLabel *m_estimateNote = nullptr;
	QString m_generatedPhrase;

	// Signing in.
	bool m_signingIn = false;
	QString m_token;
	QString m_reusable; // a drive of this storage signed in with the person's own app
};

// Sign in again to a drive's cloud storage, when the provider ended its
// sign-in. The new token is kept with the drive; its key isn't involved.
class SignInAgainSheet : public Sheet {
	Q_OBJECT
public:
	SignInAgainSheet(Daemon *daemon, const QJsonObject &drive, QWidget *parent);
	~SignInAgainSheet() override;

signals:
	void signedIn();

private:
	Daemon *m_daemon;
	bool m_pending = false;
};

// Open a VeraCrypt container or LUKS volume (a file, or a disk) with its
// password: decrypted inside PrivateDrive, nothing mounted.
class ContainerSheet : public Sheet {
	Q_OBJECT
public:
	// `target`: {"path": SdPath} for a file, {"device": "disk4s2"} for a disk.
	ContainerSheet(Daemon *daemon, const QJsonObject &target, const QString &name, QWidget *parent);

signals:
	void opened(const QJsonObject &container);

private:
	Daemon *m_daemon;
	QJsonObject m_target;
	QLineEdit *m_pim = nullptr;
	QCheckBox *m_readOnly = nullptr;
	QLabel *m_checking = nullptr;
};
