#include "Drives.h"

#include "Daemon.h"
#include "OpeningSheet.h"
#include "Passphrase.h"
#include "Platform.h"
#include "Rpc.h"
#include "Theme.h"
#include "Widgets.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QSlider>
#include <QUrl>
#include <QVBoxLayout>

using namespace Theme;

namespace {

// A browser sign-in waits for the person: a long while.
constexpr int SignInTimeoutMs = 30 * 60 * 1000;

QLabel *caption(const QString &text) {
	auto *label = new QLabel(text);
	label->setObjectName("smallNote");
	label->setWordWrap(true);
	return label;
}

QLabel *fieldLabel(const QString &text) {
	auto *label = new QLabel(text);
	label->setObjectName("rowTitle");
	return label;
}

QLineEdit *secretField() {
	auto *field = new QLineEdit;
	field->setEchoMode(QLineEdit::Password);
	field->setStyleSheet("font-family: Menlo;");
	return field;
}

// A storage to choose: its picture, its name and a line under it, on a
// flat card with a hairline edge, as the Tauri app's.
class Tile : public QAbstractButton {
public:
	Tile(const Drives::Backend &backend, QWidget *parent = nullptr) : QAbstractButton(parent), m_backend(backend) {
		setFixedSize(120, 104);
		setCursor(Qt::PointingHandCursor);
		setToolTip(backend.title);
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		painter.setPen(QPen(underMouse() ? Color::inkFaint : Color::appLine, 1));
		painter.setBrush(isDown() ? Color::appSelected : underMouse() ? Color::appHover : Color::app);
		painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
		kind(m_backend.icon).paint(&painter, QRect(width() / 2 - 20, 12, 40, 40));
		QFont font = painter.font();
		font.setWeight(QFont::DemiBold);
		font.setPixelSize(12);
		painter.setFont(font);
		painter.setPen(Color::ink);
		painter.drawText(QRect(4, 56, width() - 8, 18), Qt::AlignCenter, m_backend.title);
		font.setWeight(QFont::Normal);
		font.setPixelSize(10);
		painter.setFont(font);
		painter.setPen(Color::inkFaint);
		painter.drawText(QRect(6, 74, width() - 12, 26), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
						 m_backend.subtitle);
	}
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }

private:
	Drives::Backend m_backend;
};

// How strong a passphrase is: a bar filled to its bits (128 full), red,
// amber or green.
class StrengthBar : public QWidget {
public:
	StrengthBar() { setFixedHeight(6); }
	void set(double bits, const QString &level) {
		m_bits = bits;
		m_level = level;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		painter.setPen(Qt::NoPen);
		painter.setBrush(Color::appBox);
		painter.drawRoundedRect(rect(), 3, 3);
		const QColor color = m_level == "weak" ? Color::danger : m_level == "fair" ? Color::warning : Color::success;
		painter.setBrush(color);
		QRectF filled = rect();
		filled.setWidth(width() * std::min(1.0, m_bits / 128.0));
		painter.drawRoundedRect(filled, 3, 3);
	}

private:
	double m_bits = 0;
	QString m_level;
};

// Two or three choices side by side, one checked.
RaisedButton *choice(const QString &text, bool checked) {
	auto *button = new RaisedButton(QIcon(), text);
	button->setCheckable(true);
	button->setAutoExclusive(true);
	button->setChecked(checked);
	button->setFixedHeight(26);
	return button;
}

// A field with its label above it.
QWidget *labeled(const QString &label, QWidget *field) {
	auto *box = new QWidget;
	auto *column = new QVBoxLayout(box);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(5);
	auto *title = new QLabel(label);
	title->setObjectName("rowTitle");
	column->addWidget(title);
	column->addWidget(field);
	return box;
}

// A titled group, as the Tauri app's settings: the title and a line above,
// what's in it in a card.
QWidget *card(const QString &title, const QString &description, QWidget *body) {
	auto *group = new QWidget;
	auto *column = new QVBoxLayout(group);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(8);
	auto *header = new QVBoxLayout;
	header->setContentsMargins(2, 0, 2, 0);
	header->setSpacing(2);
	auto *heading = new QLabel(title);
	heading->setObjectName("settingsTitle");
	header->addWidget(heading);
	if (!description.isEmpty()) {
		auto *line = new QLabel(description);
		line->setObjectName("settingsDescription");
		line->setWordWrap(true);
		header->addWidget(line);
	}
	column->addLayout(header);
	auto *frame = new QFrame;
	frame->setObjectName("formCard");
	auto *inside = new QVBoxLayout(frame);
	inside->setContentsMargins(14, 14, 14, 14);
	inside->addWidget(body);
	column->addWidget(frame);
	return group;
}

RaisedButton *smallButton(const QString &text, const QIcon &icon = {}) {
	auto *button = new RaisedButton(icon, text);
	button->setFixedHeight(28);
	return button;
}

} // namespace

// ---- Storages ---------------------------------------------------------------

const QList<Drives::Backend> &Drives::backends() {
	static const QList<Backend> list = [] {
		QList<Backend> all;
		all.append({"drive", QObject::tr("Google Drive"), QObject::tr("Sign in with Google"), "Drive-GoogleDrive", {},
					QObject::tr("Folder in your Google Drive"), "Vaults/Photos", "Google", "Google Cloud",
					"https://console.cloud.google.com/apis/credentials",
					QObject::tr("In a Google Cloud project: enable the Google Drive API; set up the OAuth consent screen "
								"(External) and publish it, so sign-ins don’t expire after a week; then create an OAuth "
								"client ID of type Desktop app."),
					QObject::tr("PrivateDrive can see only the files it makes in your Drive, not the rest of it. Let it "
								"make the folder.")});
		all.append({"dropbox", QObject::tr("Dropbox"), QObject::tr("Sign in with Dropbox"), "Drive-Dropbox", {},
					QObject::tr("Folder in your Dropbox"), "Vaults/Photos", "Dropbox", "Dropbox",
					"https://www.dropbox.com/developers/apps",
					QObject::tr("Create an app with Full Dropbox access, add http://localhost:53682/ as a redirect URI, "
								"and use its App key and App secret."),
					{}});
		all.append({"ssh", QObject::tr("SSH server"), QObject::tr("A host in ~/.ssh/config"), "Terminal",
					{{"host", QObject::tr("Host"), "my-server"}},
					QObject::tr("Folder on the server, from your home folder"), "vaults/photos", {}, {}, {}, {},
					QObject::tr("Uses your SSH setup: keys, agent and jump hosts. Only servers offering post-quantum key "
								"exchange are accepted.")});
		all.append({"sftp", QObject::tr("SFTP"), QObject::tr("Password or SSH key"), "Server",
					{{"host", QObject::tr("Host"), "nas.local"},
					 {"port", QObject::tr("Port"), "22", false, true},
					 {"user", QObject::tr("User")},
					 {"pass", QObject::tr("Password"), {}, true, true},
					 {"key_file", QObject::tr("SSH private key"), "~/.ssh/id_ed25519", false, true, "~/.ssh"},
					 {"key_file_pass", QObject::tr("Key passphrase"), {}, true, true}},
					QObject::tr("Folder on the server"), "vaults/photos", {}, {}, {}, {},
					QObject::tr("With neither a password nor a key, your SSH agent is used. The server is checked against "
								"~/.ssh/known_hosts.")});
		all.append({"smb", QObject::tr("SMB share"), QObject::tr("Windows or NAS sharing"), "Node",
					{{"host", QObject::tr("Host"), "nas.local"}, {"user", QObject::tr("User")},
					 {"pass", QObject::tr("Password"), {}, true}},
					QObject::tr("Share and folder"), "share/vaults/photos"});
		all.append({"webdav", QObject::tr("WebDAV"), QObject::tr("Nextcloud, ownCloud…"), "Drive-DAV",
					{{"url", QObject::tr("URL"), "https://dav.example.com"},
					 {"user", QObject::tr("User"), {}, false, true},
					 {"pass", QObject::tr("Password"), {}, true, true}},
					QObject::tr("Folder"), "vaults/photos"});
		all.append({"s3", QObject::tr("S3-compatible"), QObject::tr("AWS, B2, Wasabi, MinIO…"), "Drive-AmazonS3",
					{{"provider", QObject::tr("Provider"), "AWS, Other, Minio…"},
					 {"access_key_id", QObject::tr("Access key ID")},
					 {"secret_access_key", QObject::tr("Secret access key"), {}, true},
					 {"endpoint", QObject::tr("Endpoint"), QObject::tr("leave empty for AWS"), false, true},
					 {"region", QObject::tr("Region"), {}, false, true}},
					QObject::tr("Bucket and folder"), "my-bucket/vault"});
		all.append({"local", Platform::thisComputer(), QObject::tr("A folder or attached disk"), "HDD", {},
					QObject::tr("Folder"), Platform::exampleDiskFolder()});
		return all;
	}();
	return list;
}

const Drives::Backend *Drives::backend(const QString &id) {
	for (const Backend &each : backends())
		if (each.id == id) return &each;
	return nullptr;
}

bool Drives::canBePlain(const QString &backend) {
	// Google Drive: PrivateDrive's access sees only what it makes. This Mac:
	// its folders are in the sidebar already (development builds offer it,
	// for tests without a server).
#ifdef PD_DEV_HOOKS
	if (backend == "local") return qEnvironmentVariableIsSet("PRIVATEDRIVE_QT_SCRIPT");
#endif
	return backend != "drive" && backend != "local";
}

QString Drives::iconOf(const QString &backend) {
	if (backend == "drive") return "Drive-GoogleDrive";
	if (backend == "dropbox") return "Drive-Dropbox";
	if (backend == "onedrive") return "Drive-OneDrive";
	if (backend == "s3") return "Drive-AmazonS3";
	if (backend == "webdav") return "Drive-DAV";
	if (backend == "smb") return "Node";
	if (backend == "ssh" || backend == "sftp") return "Server";
	return "Drive";
}

QJsonObject Drives::parseKey(const QString &text) {
	const QString key = text.trimmed();
	const qsizetype split = key.lastIndexOf(':');
	return {{"password", split < 0 ? key : key.left(split)}, {"salt", split < 0 ? QString() : key.mid(split + 1)}};
}

QString Drives::formatKey(const QJsonObject &keys) {
	const QString salt = keys.value("salt").toString();
	return salt.isEmpty() ? keys.value("password").toString() : keys.value("password").toString() + ":" + salt;
}

void Drives::showNewKey(QWidget *parent, const QJsonObject &drive, const QJsonObject &keys) {
	Sheet sheet(parent, QObject::tr("%1 is ready").arg(drive.value("name").toString()),
				QObject::tr("This key is shown once and is not stored anywhere. Save it in your password manager now: you "
							"need it every time you open this drive, and without it nobody can read the files."),
				QObject::tr("I have saved the key"));
	sheet.setCancelVisible(false);
	auto *row = new QHBoxLayout;
	auto *key = new QLineEdit(formatKey(keys));
	key->setReadOnly(true);
	key->setStyleSheet("font-family: Menlo;");
	key->setCursorPosition(0);
	auto *copy = smallButton(QObject::tr("Copy"), glyph("copy", Color::ink, "bold"));
	// Only when asked: the clipboard is readable by other apps.
	QObject::connect(copy, &QAbstractButton::clicked, &sheet, [key, copy] {
		QApplication::clipboard()->setText(key->text());
		copy->setText(QObject::tr("Copied"));
	});
	row->addWidget(key, 1);
	row->addWidget(copy);
	sheet.addContent(row);
	sheet.setMinimumWidth(520);
	QObject::connect(&sheet, &Sheet::submitted, &sheet, &QDialog::accept);
	sheet.exec();
	key->clear();
}

// ---- Adding a drive ---------------------------------------------------------

AddDriveSheet::AddDriveSheet(Daemon *daemon, QJsonArray drives, QWidget *parent)
	: Sheet(parent, tr("Add a drive"), {}, tr("Create vault")),
	  m_daemon(daemon), m_drives(std::move(drives)) {
	setIcon(glyph("hard-drives", Color::ink, "bold"));
	setFixedWidth(600);
	m_back = smallButton(tr("Back"));
	m_back->setFixedHeight(30);
	addLeftButton(m_back);
	connect(m_back, &QAbstractButton::clicked, this, &AddDriveSheet::showPicker);
	connect(this, &Sheet::submitted, this, &AddDriveSheet::submit);
	showPicker();
}

AddDriveSheet::~AddDriveSheet() {
	// A sign-in still waiting in the browser ends with the sheet.
	if (m_signingIn)
		Rpc::action(m_daemon, "drives.sign_in", {}, QJsonObject{{"backend", ""}, {"cancel", true}, {"app", QJsonValue::Null},
																{"drive", QJsonValue::Null}},
					[](const QJsonValue &, const QString &) {});
}

void AddDriveSheet::showPicker() {
	cancelSignIn();
	m_backend = nullptr;
	m_fields.clear();
	// The form goes with its page.
	m_path = m_name = m_clientId = m_clientSecret = m_key = m_passphrase = m_repeat = nullptr;
	m_signInNote = m_vaultNote = m_wordCount = m_strengthNote = m_strengthLevel = m_mismatch = m_estimateNote = nullptr;
	m_signInButton = m_newVault = m_existingVault = m_generated = m_usePassphrase = nullptr;
	m_reuse = m_ownApp = nullptr;
	m_appPanel = m_existingPanel = m_newPanel = m_passphrasePanel = m_strengthBar = nullptr;
	m_words = nullptr;
	setTitle(tr("Add a drive"));
	setMessage({});
	setError({});
	setAcceptVisible(false);
	m_back->hide();
	auto *page = new QWidget;
	auto *column = new QVBoxLayout(page);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(14);

	// Encrypted (a vault on the storage), or the storage's files as they are
	// (another computer's whole file system, a share).
	auto *modes = new QHBoxLayout;
	modes->setSpacing(6);
	auto *encrypted = choice(tr("Encrypted drive"), m_encrypted);
	auto *plain = choice(tr("Files as they are"), !m_encrypted);
	encrypted->setToolTip(tr("Files encrypted on %1 before they're stored").arg(Platform::thisComputerInText()));
	plain->setToolTip(tr("Another computer's files, a share or a bucket, shown without encrypting them"));
	modes->addWidget(encrypted);
	modes->addWidget(plain);
	modes->addStretch();
	column->addLayout(modes);
	column->addWidget(caption(m_encrypted
								  ? tr("Files are encrypted on %1 before anything leaves it. The storage sees only "
									   "encrypted names and contents, sizes and dates; the key is never stored.")
										.arg(Platform::thisComputerInText())
								  : tr("Show another computer's files (its whole file system, or a folder), a NAS share or "
									   "a bucket, as they are. PrivateDrive encrypts nothing here: anyone with access to "
									   "that storage can read them.")));
	connect(encrypted, &QAbstractButton::clicked, this, [this] {
		m_encrypted = true;
		showPicker();
	});
	connect(plain, &QAbstractButton::clicked, this, [this] {
		m_encrypted = false;
		showPicker();
	});

	auto *grid = new QGridLayout;
	grid->setSpacing(8);
	int at = 0;
	for (const Drives::Backend &each : Drives::backends()) {
		if (!m_encrypted && !Drives::canBePlain(each.id)) continue;
		auto *tile = new Tile(each);
		connect(tile, &QAbstractButton::clicked, this, [this, id = each.id] { showForm(id); });
		grid->addWidget(tile, at / 4, at % 4);
		++at;
	}
	column->addLayout(grid);
	if (!m_encrypted)
		column->addWidget(caption(tr("Google Drive isn't offered here: PrivateDrive's access to it sees only the files "
									 "PrivateDrive makes. Folders on %1 are in the sidebar already.")
									  .arg(Platform::thisComputerInText())));
	setContent(page);
}

void AddDriveSheet::showForm(const QString &id) {
	m_backend = Drives::backend(id);
	if (!m_backend) return;
	m_token.clear();
	m_generatedPhrase.clear();
	m_fields.clear();
	setTitle(m_encrypted ? tr("Encrypted drive on %1").arg(m_backend->title) : tr("%1, not encrypted").arg(m_backend->title));
	setMessage({});
	setError({});
	setAcceptVisible(true);
	m_back->show();

	// A drive of this storage already signed in with the person's own app:
	// another account signs in with it too (the daemon copies it over).
	m_reusable.clear();
	for (const QJsonValue &value : std::as_const(m_drives)) {
		const QJsonObject drive = value.toObject();
		if (drive.value("backend").toString() == id && drive.value("own_app").toBool()) {
			m_reusable = drive.value("id").toString();
			break;
		}
	}

	auto *page = new QWidget;
	auto *column = new QVBoxLayout(page);
	column->setContentsMargins(0, 0, 0, 0);
	column->setSpacing(18);

	// ---- Account: signing in on the provider's page.
	if (!m_backend->signIn.isEmpty()) {
		auto *body = new QWidget;
		auto *account = new QVBoxLayout(body);
		account->setContentsMargins(0, 0, 0, 0);
		account->setSpacing(10);
		auto *row = new QHBoxLayout;
		m_signInNote = caption({});
		m_signInButton = smallButton({});
		m_signInButton->setPrimary(true);
		row->addWidget(m_signInNote, 1);
		row->addWidget(m_signInButton);
		connect(m_signInButton, &QAbstractButton::clicked, this, [this] { m_signingIn ? cancelSignIn() : startSignIn(); });
		account->addLayout(row);
		if (!m_reusable.isEmpty()) {
			QString name;
			for (const QJsonValue &value : std::as_const(m_drives))
				if (value.toObject().value("id").toString() == m_reusable) name = value.toObject().value("name").toString();
			m_reuse = new QCheckBox(tr("Sign in with your %1 app from “%2”").arg(m_backend->consoleName, name));
			m_reuse->setChecked(true);
			m_reuse->setToolTip(tr("Any account can use it; rclone’s shared one is often turned away"));
			connect(m_reuse, &QCheckBox::toggled, this, [this] {
				m_token.clear();
				updateSignIn();
			});
			account->addWidget(m_reuse);
		} else {
			m_reuse = nullptr;
		}
		m_ownApp = new QCheckBox(tr("Use your own %1 app instead of rclone’s shared one").arg(m_backend->consoleName));
		m_ownApp->setToolTip(tr("%1 can turn rclone’s shared app away").arg(m_backend->signIn));
		connect(m_ownApp, &QCheckBox::toggled, this, [this] {
			m_token.clear();
			updateSignIn();
		});
		account->addWidget(m_ownApp);
		m_appPanel = new QWidget;
		auto *app = new QGridLayout(m_appPanel);
		app->setContentsMargins(0, 4, 0, 0);
		app->setHorizontalSpacing(12);
		app->setVerticalSpacing(10);
		app->addWidget(caption(m_backend->consoleSteps), 0, 0, 1, 2);
		auto *console = smallButton(tr("Open %1").arg(m_backend->consoleName));
		connect(console, &QAbstractButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl(m_backend->consoleUrl)); });
		app->addWidget(console, 1, 0, 1, 2, Qt::AlignLeft);
		m_clientId = new QLineEdit;
		m_clientSecret = secretField();
		m_clientId->setPlaceholderText(id == "dropbox" ? tr("App key") : tr("Client ID"));
		m_clientSecret->setPlaceholderText(id == "dropbox" ? tr("App secret") : tr("Client secret"));
		app->addWidget(labeled(id == "dropbox" ? tr("App key") : tr("Client ID"), m_clientId), 2, 0);
		app->addWidget(labeled(id == "dropbox" ? tr("App secret") : tr("Client secret"), m_clientSecret), 2, 1);
		for (QLineEdit *field : {m_clientId, m_clientSecret})
			connect(field, &QLineEdit::textChanged, this, [this] {
				// A token belongs to the app it was signed in with.
				m_token.clear();
				updateSignIn();
			});
		account->addWidget(m_appPanel);
		column->addWidget(card(tr("Account"), {}, body));
	} else {
		m_signInNote = nullptr;
		m_signInButton = nullptr;
		m_reuse = nullptr;
		m_ownApp = nullptr;
		m_appPanel = nullptr;
		m_clientId = nullptr;
		m_clientSecret = nullptr;
	}

	// ---- Connection: what the storage asks for, two to a row.
	if (!m_backend->fields.isEmpty()) {
		auto *body = new QWidget;
		auto *grid = new QGridLayout(body);
		grid->setContentsMargins(0, 0, 0, 0);
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(12);
		int row = 0, col = 0;
		for (const Drives::Field &each : m_backend->fields) {
			if (!each.file.isEmpty() && col == 1) {
				++row;
				col = 0;
			}
			auto *field = each.secret ? secretField() : new QLineEdit;
			field->setPlaceholderText(each.placeholder);
			m_fields.insert(each.key, field);
			connect(field, &QLineEdit::textChanged, this, &AddDriveSheet::updateComplete);
			QWidget *control = field;
			if (!each.file.isEmpty()) {
				control = new QWidget;
				auto *cell = new QHBoxLayout(control);
				cell->setContentsMargins(0, 0, 0, 0);
				cell->setSpacing(8);
				cell->addWidget(field, 1);
				auto *choose = smallButton(tr("Choose…"));
				connect(choose, &QAbstractButton::clicked, this, [this, field, each] {
					const QString start = QString(each.file).replace(0, 1, QDir::homePath());
					if (const auto picked = Sheet::pick(this, each.label, false, start)) field->setText(*picked);
				});
				cell->addWidget(choose);
			}
			const int span = each.file.isEmpty() ? 1 : 2;
			grid->addWidget(labeled(each.optional ? tr("%1 (optional)").arg(each.label) : each.label, control), row, col, 1, span);
			col += span;
			if (col >= 2) {
				col = 0;
				++row;
			}
		}
		grid->setColumnStretch(0, 1);
		grid->setColumnStretch(1, 1);
		column->addWidget(card(tr("Connection"), m_backend->note, body));
	}

	// ---- Where: the folder, and the drive's name in the sidebar.
	{
		auto *body = new QWidget;
		auto *where = new QVBoxLayout(body);
		where->setContentsMargins(0, 0, 0, 0);
		where->setSpacing(12);
		m_path = new QLineEdit;
		const bool shell = id == "ssh" || id == "sftp";
		m_path->setPlaceholderText(m_encrypted ? m_backend->pathPlaceholder
									: shell	   ? tr("/ for the whole computer, or a folder")
											   : tr("Empty for everything, or a folder"));
		if (!m_encrypted && shell) m_path->setText("/");
		QWidget *pathControl = m_path;
		if (id == "local") {
			pathControl = new QWidget;
			auto *pathRow = new QHBoxLayout(pathControl);
			pathRow->setContentsMargins(0, 0, 0, 0);
			pathRow->setSpacing(8);
			pathRow->addWidget(m_path, 1);
			auto *choose = smallButton(tr("Choose…"));
			connect(choose, &QAbstractButton::clicked, this, [this] {
				if (const auto picked = Sheet::pick(this, tr("Folder for the vault"), true, m_path->text())) m_path->setText(*picked);
			});
			pathRow->addWidget(choose);
		}
		const QString pathLabel = m_encrypted ? m_backend->pathLabel
								  : id == "ssh" ? tr("Folder on the computer (from your home folder, or / for all of it)")
												: tr("Folder to show");
		where->addWidget(labeled(pathLabel, pathControl));
		m_name = new QLineEdit;
		m_name->setPlaceholderText(tr("e.g. Photos"));
		where->addWidget(labeled(tr("Name in PrivateDrive"), m_name));
		connect(m_path, &QLineEdit::textChanged, this, [this] {
			m_name->setPlaceholderText(driveName().isEmpty() ? tr("e.g. Photos") : driveName());
			updateComplete();
		});
		connect(m_name, &QLineEdit::textChanged, this, &AddDriveSheet::updateComplete);
		for (QLineEdit *field : std::as_const(m_fields))
			connect(field, &QLineEdit::textChanged, this, [this] {
				if (m_name->text().isEmpty()) m_name->setPlaceholderText(driveName().isEmpty() ? tr("e.g. Photos") : driveName());
			});
		column->addWidget(card(m_encrypted ? tr("Vault folder") : tr("Folder"),
							   m_encrypted ? tr("Where the encrypted files go. A new vault's folder is made if it isn't "
												"there.")
										   : QString(),
							   body));
	}

	// ---- The vault: new (a generated key or a passphrase) or existing.
	m_newVault = choice(tr("New vault"), true);
	m_existingVault = choice(tr("Existing vault"), false);
	m_generated = choice(tr("Generated key"), true);
	m_usePassphrase = choice(tr("Passphrase"), false);
	auto *kindNote = caption({});
	m_vaultNote = caption({});
	{
		auto *body = new QWidget;
		auto *vault = new QVBoxLayout(body);
		vault->setContentsMargins(0, 0, 0, 0);
		vault->setSpacing(10);
		auto *vaults = new QHBoxLayout;
		vaults->setSpacing(6);
		vaults->addWidget(m_newVault);
		vaults->addWidget(m_existingVault);
		vaults->addStretch();
		vault->addLayout(vaults);
		vault->addWidget(m_vaultNote);

		m_existingPanel = new QWidget;
		auto *existing = new QVBoxLayout(m_existingPanel);
		existing->setContentsMargins(0, 4, 0, 0);
		m_key = secretField();
		m_key->setPlaceholderText(tr("Paste from your password manager"));
		existing->addWidget(labeled(tr("Vault key or passphrase"), m_key));
		connect(m_key, &QLineEdit::textChanged, this, &AddDriveSheet::updateComplete);
		vault->addWidget(m_existingPanel);

		m_newPanel = new QWidget;
		auto *fresh = new QVBoxLayout(m_newPanel);
		fresh->setContentsMargins(0, 4, 0, 0);
		fresh->setSpacing(10);
		auto *rule = new QFrame;
		rule->setObjectName("rule");
		rule->setFixedHeight(1);
		fresh->addWidget(rule);
		auto *kinds = new QHBoxLayout;
		kinds->setSpacing(6);
		kinds->addWidget(m_generated);
		kinds->addWidget(m_usePassphrase);
		kinds->addStretch();
		fresh->addLayout(kinds);
		fresh->addWidget(kindNote);

		m_passphrasePanel = new QWidget;
		auto *phrase = new QVBoxLayout(m_passphrasePanel);
		phrase->setContentsMargins(0, 2, 0, 0);
		phrase->setSpacing(8);
		auto *phraseRow = new QWidget;
		auto *phraseLine = new QHBoxLayout(phraseRow);
		phraseLine->setContentsMargins(0, 0, 0, 0);
		phraseLine->setSpacing(6);
		m_passphrase = new QLineEdit;
		m_passphrase->setStyleSheet("font-family: Menlo;");
		m_passphrase->setPlaceholderText(tr("Generate one, or type your own"));
		auto *show = smallButton({}, glyph("eye-slash", Color::ink, "bold"));
		show->setToolTip(tr("Hide"));
		auto *copy = smallButton({}, glyph("copy", Color::ink, "bold"));
		copy->setToolTip(tr("Copy"));
		auto *generate = smallButton(tr("Generate"), glyph("arrow-clockwise", Color::ink, "bold"));
		phraseLine->addWidget(m_passphrase, 1);
		phraseLine->addWidget(show);
		phraseLine->addWidget(copy);
		phraseLine->addWidget(generate);
		phrase->addWidget(labeled(tr("Passphrase"), phraseRow));
		auto *wordsRow = new QHBoxLayout;
		wordsRow->setSpacing(10);
		m_wordCount = caption({});
		m_wordCount->setFixedWidth(110);
		m_words = new QSlider(Qt::Horizontal);
		m_words->setRange(Passphrase::MinWords, Passphrase::MaxWords);
		m_words->setValue(Passphrase::DefaultWords);
		m_words->setAccessibleName(tr("Number of words"));
		wordsRow->addWidget(m_wordCount);
		wordsRow->addWidget(m_words, 1);
		phrase->addLayout(wordsRow);
		auto *bar = new StrengthBar;
		m_strengthBar = bar;
		phrase->addWidget(bar);
		auto *strengthRow = new QHBoxLayout;
		m_strengthNote = caption({});
		m_strengthLevel = caption({});
		m_strengthLevel->setAlignment(Qt::AlignRight);
		strengthRow->addWidget(m_strengthNote, 1);
		strengthRow->addWidget(m_strengthLevel);
		phrase->addLayout(strengthRow);
		m_repeat = secretField();
		m_repeat->setPlaceholderText(tr("The same passphrase"));
		phrase->addSpacing(2);
		phrase->addWidget(labeled(tr("Type it again"), m_repeat));
		m_mismatch = caption(tr("Doesn’t match."));
		m_mismatch->setObjectName("rowFailed");
		phrase->addWidget(m_mismatch);
		m_estimateNote = caption({});
		phrase->addWidget(m_estimateNote);
		fresh->addWidget(m_passphrasePanel);
		vault->addWidget(m_newPanel);

		const auto regenerate = [this] {
			m_generatedPhrase = Passphrase::generate(m_words->value());
			m_passphrase->setText(m_generatedPhrase);
			m_passphrase->setCursorPosition(0);
			m_repeat->clear();
		};
		connect(generate, &QAbstractButton::clicked, this, regenerate);
		connect(m_words, &QSlider::valueChanged, this, regenerate);
		connect(show, &QAbstractButton::clicked, this, [this, show] {
			const bool shown = m_passphrase->echoMode() == QLineEdit::Normal;
			m_passphrase->setEchoMode(shown ? QLineEdit::Password : QLineEdit::Normal);
			show->setIcon(glyph(shown ? "eye" : "eye-slash", Color::ink, "bold"));
			show->setToolTip(shown ? tr("Show") : tr("Hide"));
		});
		// Only when asked: the clipboard is readable by other apps.
		connect(copy, &QAbstractButton::clicked, this,
				[this] { QApplication::clipboard()->setText(m_passphrase->text().trimmed()); });
		connect(m_passphrase, &QLineEdit::textChanged, this, &AddDriveSheet::updatePassphrase);
		connect(m_repeat, &QLineEdit::textChanged, this, &AddDriveSheet::updatePassphrase);

		QWidget *vaultCard = card(tr("Vault"), tr("The key that encrypts the files, and opens the drive each time."), body);
		vaultCard->setVisible(m_encrypted);
		column->addWidget(vaultCard);
	}

	// ---- Not encrypted: said plainly.
	if (!m_encrypted) {
		auto *warning = new QLabel(tr("Files are shown as they are on %1: PrivateDrive encrypts nothing here. They're "
									  "read over the connection into PrivateDrive's memory only, and what you change is "
									  "changed there. Anyone with access to that storage can read them.")
									   .arg(m_backend->title));
		warning->setObjectName("plainNote");
		warning->setWordWrap(true);
		column->addWidget(warning);
	}

	const auto arrange = [this, kindNote] {
		const bool existing = m_existingVault->isChecked();
		m_vaultNote->setText(existing ? tr("Open a vault already in that folder with its key or passphrase.")
									  : tr("Makes a vault in an empty or new folder."));
		m_existingPanel->setVisible(existing);
		m_newPanel->setVisible(!existing);
		const bool phrase = m_usePassphrase->isChecked();
		kindNote->setText(phrase ? tr("Words you can remember or type. Generate one, or use your own.")
								 : tr("Two random 256-bit secrets, shown once for your password manager. The strongest "
									  "choice."));
		m_passphrasePanel->setVisible(phrase);
		if (phrase && m_passphrase->text().isEmpty()) {
			m_generatedPhrase = Passphrase::generate(m_words->value());
			m_passphrase->setText(m_generatedPhrase);
			m_passphrase->setCursorPosition(0);
		}
		setAcceptText(!m_encrypted ? tr("Add Drive") : existing ? tr("Open vault") : tr("Create vault"));
		updateComplete();
		fitContent();
	};
	for (RaisedButton *button : {m_newVault, m_existingVault, m_generated, m_usePassphrase})
		connect(button, &QAbstractButton::toggled, this, arrange);

	column->addStretch();
	setContent(page);
	arrange();
	updatePassphrase();
	updateSignIn();
	if (!m_backend->fields.isEmpty()) m_fields.value(m_backend->fields.first().key)->setFocus();
	else m_path->setFocus();
}

QString AddDriveSheet::driveName() const {
	if (!m_name) return {};
	const QString typed = m_name->text().trimmed();
	if (!typed.isEmpty()) return typed;
	// The folder's last part; for all of a computer, the computer's name.
	const QString folder = m_path->text().trimmed().split('/', Qt::SkipEmptyParts).value(-1);
	if (!folder.isEmpty()) return folder;
	if (m_encrypted) return {};
	for (const char *key : {"host", "url", "provider"})
		if (QLineEdit *field = m_fields.value(QString::fromLatin1(key)); field && !field->text().trimmed().isEmpty())
			return QUrl::fromUserInput(field->text().trimmed()).host().isEmpty()
					   ? field->text().trimmed()
					   : QUrl::fromUserInput(field->text().trimmed()).host();
	return m_backend ? m_backend->title : QString();
}

void AddDriveSheet::updatePassphrase() {
	if (!m_passphrase) return;
	const Passphrase::Strength measured = Passphrase::strength(m_passphrase->text(), m_generatedPhrase);
	static_cast<StrengthBar *>(m_strengthBar)->set(measured.bits, measured.level);
	m_wordCount->setText(tr("%1 random words").arg(m_words->value()));
	m_strengthNote->setText(measured.exact ? tr("%1 bits: %2 words picked at random from 7,776")
												 .arg(measured.bits, 0, 'f', 1)
												 .arg(m_generatedPhrase.split(' ').size())
										   : tr("≈ %1 bits, estimated").arg(int(measured.bits)));
	const bool weak = measured.level == "weak" && !m_passphrase->text().trimmed().isEmpty();
	QString level = measured.level;
	level[0] = level.at(0).toUpper();
	m_strengthLevel->setText(weak ? tr("Too weak: needs %1 bits").arg(int(Passphrase::MinBits)) : level);
	if (m_strengthLevel->objectName() != (weak ? "rowFailed" : "smallNote")) {
		m_strengthLevel->setObjectName(weak ? "rowFailed" : "smallNote");
		m_strengthLevel->style()->unpolish(m_strengthLevel);
		m_strengthLevel->style()->polish(m_strengthLevel);
	}
	m_mismatch->setVisible(!m_repeat->text().isEmpty() && m_repeat->text().trimmed() != m_passphrase->text().trimmed());
	m_estimateNote->setText((measured.exact ? QString()
											: tr("Your own wording is estimated as if its words were picked at random; a "
												 "sentence is easier to guess. ")) +
							tr("Save it in your password manager. It isn’t stored anywhere, and without it nobody can "
							   "read the files, you included."));
	updateComplete();
}

void AddDriveSheet::updateSignIn() {
	if (!m_signInButton) return;
	const bool reusing = m_reuse && m_reuse->isChecked();
	if (m_ownApp) m_ownApp->setVisible(!reusing);
	if (m_appPanel) m_appPanel->setVisible(!reusing && m_ownApp->isChecked());
	const bool appGiven = !m_clientId->text().trimmed().isEmpty() && !m_clientSecret->text().trimmed().isEmpty();
	if (!m_token.isEmpty()) {
		m_signInNote->setText(tr("Signed in to %1").arg(m_backend->title));
		m_signInButton->setText(tr("Sign in again"));
		m_signInButton->setPrimary(false);
	} else if (m_signingIn) {
		m_signInNote->setText(tr("Finish signing in on the %1 page in your browser. If it says the app reached its sign-in "
								 "limit, cancel and use your own app below.")
								  .arg(m_backend->signIn));
		m_signInButton->setText(tr("Cancel"));
		m_signInButton->setPrimary(false);
	} else {
		m_signInNote->setText(tr("Opens %1’s sign-in page in your browser.").arg(m_backend->signIn));
		m_signInButton->setText(tr("Sign in with %1").arg(m_backend->signIn));
		m_signInButton->setPrimary(true);
	}
	m_signInButton->setEnabled(m_signingIn || reusing || !m_ownApp->isChecked() || appGiven);
	m_signInButton->updateGeometry();
	updateComplete();
	fitContent();
}

void AddDriveSheet::startSignIn() {
	if (!m_backend) return;
	setError({});
	m_token.clear();
	m_signingIn = true;
	updateSignIn();
	const bool reusing = m_reuse && m_reuse->isChecked();
	const bool appGiven = !reusing && m_ownApp->isChecked();
	QJsonObject input{{"backend", m_backend->id}, {"cancel", false}, {"drive", QJsonValue::Null}};
	input.insert("app", appGiven ? QJsonValue(QJsonObject{{"client_id", m_clientId->text().trimmed()},
														  {"client_secret", m_clientSecret->text().trimmed()}})
								 : QJsonValue(QJsonValue::Null));
	input.insert("app_from", reusing ? QJsonValue(m_reusable) : QJsonValue(QJsonValue::Null));
	QPointer<AddDriveSheet> self(this);
	Rpc::action(
		m_daemon, "drives.sign_in", {}, input,
		[self](const QJsonValue &result, const QString &error) {
			if (!self) return;
			self->m_signingIn = false;
			if (error.isEmpty()) self->m_token = result.toObject().value("token").toString();
			else if (!error.contains("cancelled")) self->setError(Rpc::readable(error));
			self->updateSignIn();
		},
		SignInTimeoutMs);
}

void AddDriveSheet::cancelSignIn() {
	if (!m_signingIn) return;
	m_signingIn = false;
	Rpc::action(m_daemon, "drives.sign_in", {}, QJsonObject{{"backend", ""}, {"cancel", true}, {"app", QJsonValue::Null},
															{"drive", QJsonValue::Null}},
				[](const QJsonValue &, const QString &) {});
	if (m_signInButton) updateSignIn();
}

void AddDriveSheet::updateComplete() {
	if (!m_backend || !m_path) return setAcceptEnabled(false);
	// Files as they are may be all of the storage: no folder needed.
	bool complete = !driveName().isEmpty() && (!m_encrypted || !m_path->text().trimmed().isEmpty());
	if (!m_backend->signIn.isEmpty()) {
		complete = complete && !m_token.isEmpty();
		const bool reusing = m_reuse && m_reuse->isChecked();
		if (!reusing && m_ownApp->isChecked())
			complete = complete && !m_clientId->text().trimmed().isEmpty() && !m_clientSecret->text().trimmed().isEmpty();
	}
	for (const Drives::Field &each : m_backend->fields)
		complete = complete && (each.optional || !m_fields.value(each.key)->text().trimmed().isEmpty());
	if (!m_encrypted) {
	} else if (m_existingVault->isChecked()) {
		complete = complete && !m_key->text().trimmed().isEmpty();
	} else if (m_usePassphrase->isChecked()) {
		const QString phrase = m_passphrase->text().trimmed();
		complete = complete && Passphrase::strength(phrase, m_generatedPhrase).bits >= Passphrase::MinBits &&
				   phrase.size() >= 16 && m_repeat->text().trimmed() == phrase;
	}
	setAcceptEnabled(complete);
}

void AddDriveSheet::submit() {
	if (!m_backend) return;
	setError({});
	QJsonObject options;
	for (const Drives::Field &each : m_backend->fields) {
		const QString value = m_fields.value(each.key)->text().trimmed();
		if (!value.isEmpty()) options.insert(each.key, value);
	}
	const bool reusing = m_reuse && m_reuse->isChecked();
	if (!m_backend->signIn.isEmpty()) {
		options.insert("token", m_token);
		if (!reusing && m_ownApp->isChecked()) {
			options.insert("client_id", m_clientId->text().trimmed());
			options.insert("client_secret", m_clientSecret->text().trimmed());
		}
	}
	const bool existing = m_encrypted && m_existingVault->isChecked();
	const bool phrase = m_encrypted && !existing && m_usePassphrase->isChecked();
	const QJsonObject input{
		{"name", driveName()},
		{"storage", QJsonObject{{"backend", m_backend->id}, {"options", options}, {"path", m_path->text().trimmed()}}},
		{"keys", existing ? QJsonValue(Drives::parseKey(m_key->text())) : QJsonValue(QJsonValue::Null)},
		{"passphrase", phrase ? QJsonValue(m_passphrase->text().trimmed()) : QJsonValue(QJsonValue::Null)},
		{"app_from", !m_backend->signIn.isEmpty() && reusing ? QJsonValue(m_reusable) : QJsonValue(QJsonValue::Null)},
		{"encrypted", m_encrypted},
	};
	setBusy(true);
	QPointer<AddDriveSheet> self(this);
	Rpc::action(m_daemon, "drives.add", {}, input, [self, phrase](const QJsonValue &result, const QString &error) {
		if (!self) return;
		self->setBusy(false);
		if (!error.isEmpty()) return self->setError(Rpc::readable(error));
		const QJsonObject out = result.toObject();
		self->m_key->clear();
		self->m_passphrase->clear();
		self->m_repeat->clear();
		self->accept();
		emit self->added(out.value("drive").toObject(), out.value("keys").toObject(), phrase);
	});
}

// ---- Signing in again -------------------------------------------------------

SignInAgainSheet::SignInAgainSheet(Daemon *daemon, const QJsonObject &drive, QWidget *parent)
	: Sheet(parent, tr("Sign in to %1 again").arg(drive.value("name").toString()), {},
			tr("Sign in with %1").arg(drive.value("backend").toString() == "dropbox" ? tr("Dropbox") : tr("Google"))),
	  m_daemon(daemon) {
	const QString provider = drive.value("backend").toString() == "dropbox" ? tr("Dropbox") : tr("Google");
	setMessage(tr("Opens %1’s sign-in page in your browser. Sign in with the same account as before. The drive’s files "
				  "stay as they are, and its key or passphrase isn’t needed for this.")
				   .arg(provider));
	connect(this, &Sheet::submitted, this, [this, drive, provider] {
		setError({});
		setBusy(true);
		m_pending = true;
		setMessage(tr("Finish signing in on the %1 page in your browser.").arg(provider));
		QPointer<SignInAgainSheet> self(this);
		Rpc::action(
			m_daemon, "drives.sign_in", {},
			QJsonObject{{"backend", drive.value("backend").toString()}, {"cancel", false}, {"app", QJsonValue::Null},
						{"drive", drive.value("id").toString()}},
			[self](const QJsonValue &, const QString &error) {
				if (!self) return;
				self->m_pending = false;
				self->setBusy(false);
				if (!error.isEmpty()) {
					if (!error.contains("cancelled")) self->setError(Rpc::readable(error));
					return;
				}
				self->accept();
				emit self->signedIn();
			},
			SignInTimeoutMs);
	});
}

SignInAgainSheet::~SignInAgainSheet() {
	if (m_pending)
		Rpc::action(m_daemon, "drives.sign_in", {}, QJsonObject{{"backend", ""}, {"cancel", true}, {"app", QJsonValue::Null},
																{"drive", QJsonValue::Null}},
					[](const QJsonValue &, const QString &) {});
}

// ---- Containers -------------------------------------------------------------

ContainerSheet::ContainerSheet(Daemon *daemon, const QJsonObject &target, const QString &name, QWidget *parent)
	: Sheet(parent, tr("Open encrypted container"), {}, tr("Open"), true, true), m_daemon(daemon), m_target(target) {
	setIcon(glyph("lock-key", Color::accent, "fill"));
	const bool disk = target.contains("device");
	const bool inDrive = target.value("path").toObject().contains("Cloud");
	setMessage(name + "\n\n" +
			   (disk ? tr("A disk encrypted with LUKS or VeraCrypt, decrypted inside PrivateDrive: its files open here and "
						  "nowhere else, and nothing is mounted. The password isn’t kept. Your system may ask an "
						  "administrator to approve PrivateDrive reading and writing this disk. Close it in the sidebar "
						  "before unplugging it.")
			   : inDrive
				   ? tr("A VeraCrypt container or LUKS volume kept in a drive. PrivateDrive reads the parts it needs from "
						"the drive and decrypts them in its memory: the container isn’t downloaded whole, and nothing "
						"is written to disk. The password isn’t kept.")
				   : tr("A VeraCrypt container or LUKS volume, decrypted inside PrivateDrive: its files open here and "
						"nowhere else, and nothing is mounted. The password isn’t kept.")));
	field()->setPlaceholderText(tr("Password"));
	auto *rows = new QVBoxLayout;
	rows->setSpacing(6);
	auto *pimLink = smallButton(tr("Uses a PIM?"));
	m_pim = new QLineEdit;
	m_pim->setPlaceholderText(tr("PIM, for VeraCrypt (leave empty for its default)"));
	m_pim->setValidator(new QIntValidator(0, 99999999, m_pim));
	m_pim->hide();
	connect(pimLink, &QAbstractButton::clicked, this, [this, pimLink] {
		pimLink->hide();
		m_pim->show();
		m_pim->setFocus();
		fitContent();
	});
	rows->addWidget(pimLink, 0, Qt::AlignLeft);
	rows->addWidget(m_pim);
	m_readOnly = new QCheckBox(tr("Open read only"));
	if (inDrive) {
		// Storage can't change the middle of a file: every edit would send
		// the whole container again.
		m_readOnly->setText(tr("Read only: to change its files, copy the container out of the drive"));
		m_readOnly->setChecked(true);
		m_readOnly->setEnabled(false);
	}
	rows->addWidget(m_readOnly);
	m_checking = caption(inDrive ? tr("Reading it from the drive and checking the password…")
								 : tr("Checking the password; this takes a few seconds…"));
	m_checking->hide();
	rows->addWidget(m_checking);
	addContent(rows);
	setMinimumWidth(480);
	auto *progress = new OpeningProgress(daemon, this);
	connect(progress, &OpeningProgress::changed, this, [this, text = m_checking->text()](const QString &sent, double) {
		// Only what its drive sent: nothing else is known of a container.
		const QString from = sent.section('\n', 1);
		if (!from.isEmpty()) m_checking->setText(text + "  " + from);
	});
	// Closed while it opens: it stops.
	connect(this, &QDialog::rejected, this, [daemon, this] {
		if (busy()) Rpc::action(daemon, "containers.cancel", {}, QJsonObject{}, [](const QJsonValue &, const QString &) {});
	});

	connect(this, &Sheet::submitted, this, [this, disk, progress](const QString &password) {
		if (password.isEmpty()) return;
		setError({});
		setBusy(true);
		m_checking->show();
		if (!disk) progress->start();
		QJsonObject input{{"password", password}, {"pim", m_pim->text().toInt()}, {"read_only", m_readOnly->isChecked()}};
		if (disk) input.insert("device", m_target.value("device"));
		else input.insert("path", m_target.value("path"));
		QPointer<ContainerSheet> self(this);
		QPointer<OpeningProgress> going(progress);
		Rpc::action(m_daemon, disk ? "containers.open_disk" : "containers.open", {}, input,
					[self, going](const QJsonValue &result, const QString &error) {
						if (!self) return;
						if (going) going->stop();
						self->setBusy(false);
						self->m_checking->hide();
						if (!error.isEmpty()) return self->setError(Rpc::readable(error));
						self->field()->clear();
						self->accept();
						emit self->opened(result.toObject());
					},
					// From a drive, as long as slow storage may take.
					5 * 60 * 1000);
	});
}
