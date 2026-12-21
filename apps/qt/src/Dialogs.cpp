#include "Dialogs.h"

#include "Theme.h"
#include "Widgets.h"

#include <QAbstractFileIconProvider>
#include <QDir>
#include <QFrame>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QScrollArea>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>

using namespace Theme;

Sheet::Sheet(QWidget *parent, const QString &title, const QString &message, const QString &accept, bool withField,
			 bool secret, bool danger)
	: QDialog(parent) {
	setWindowFlags(Qt::Sheet | Qt::FramelessWindowHint);
	setAttribute(Qt::WA_TranslucentBackground);
	setModal(true);
	setMinimumWidth(420);
	// As the Tauri app's dialogs: a header (icon and title) over a hairline,
	// the body, the buttons at the foot.
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->setSpacing(0);
	auto *header = new QHBoxLayout;
	header->setContentsMargins(20, 15, 20, 13);
	header->setSpacing(10);
	m_icon = new QLabel;
	m_icon->setFixedSize(20, 20);
	m_icon->hide();
	header->addWidget(m_icon, 0, Qt::AlignVCenter);
	m_heading = new QLabel(title);
	m_heading->setObjectName("sheetTitle");
	m_heading->setWordWrap(true);
	header->addWidget(m_heading, 1);
	outer->addLayout(header);
	auto *rule = new QFrame;
	rule->setObjectName("rule");
	rule->setFixedHeight(1);
	outer->addWidget(rule);
	auto *column = new QVBoxLayout;
	m_column = column;
	column->setContentsMargins(20, 16, 20, 4);
	column->setSpacing(10);
	outer->addLayout(column);
	m_message = new QLabel(message);
	m_message->setWordWrap(true);
	m_message->setObjectName("sheetMessage");
	m_message->setVisible(!message.isEmpty());
	column->addWidget(m_message);
	if (withField) {
		m_field = new QLineEdit;
		if (secret) {
			m_field->setEchoMode(QLineEdit::Password);
			m_field->setStyleSheet("font-family: Menlo;");
		}
		column->addSpacing(4);
		column->addWidget(m_field);
		connect(m_field, &QLineEdit::returnPressed, this, [this] { emit submitted(m_field->text()); });
	}
	m_error = new QLabel;
	m_error->setWordWrap(true);
	m_error->setStyleSheet(QString("color: %1; font-size: 12px;").arg(Color::danger.name()));
	m_error->hide();
	column->addWidget(m_error);
	auto *buttons = new QHBoxLayout;
	buttons->setContentsMargins(20, 12, 20, 16);
	m_buttons = buttons;
	buttons->addStretch();
	auto *cancel = new RaisedButton(QIcon(), tr("Cancel"));
	m_cancel = cancel;
	cancel->setFixedHeight(30);
	connect(cancel, &QAbstractButton::clicked, this, &QDialog::reject);
	m_accept = new RaisedButton(QIcon(), accept);
	m_accept->setPrimary(true);
	m_accept->setFixedHeight(30);
	if (danger) m_accept->setToolTip(tr("This can't be undone"));
	connect(m_accept, &QAbstractButton::clicked, this, [this] { emit submitted(m_field ? m_field->text() : QString()); });
	buttons->addWidget(cancel);
	buttons->addWidget(m_accept);
	outer->addLayout(buttons);
	if (m_field) m_field->setFocus();
}

void Sheet::submit() { m_accept->click(); }

void Sheet::addContent(QLayout *layout) {
	m_column->insertLayout(m_column->indexOf(m_error), layout);
	adjustSize();
}

void Sheet::setCancelVisible(bool visible) { m_cancel->setVisible(visible); }

void Sheet::setTitle(const QString &title) { m_heading->setText(title); }

void Sheet::setIcon(const QIcon &icon) {
	m_icon->setPixmap(icon.pixmap(QSize(20, 20), devicePixelRatio()));
	m_icon->setVisible(!icon.isNull());
}

void Sheet::setMessage(const QString &message) {
	m_message->setText(message);
	m_message->setVisible(!message.isEmpty());
}

void Sheet::setAcceptText(const QString &text) {
	m_accept->setText(text);
	m_accept->updateGeometry();
}

void Sheet::setAcceptVisible(bool visible) { m_accept->setVisible(visible); }

void Sheet::setAcceptEnabled(bool enabled) {
	m_acceptAllowed = enabled;
	m_accept->setEnabled(enabled && !m_busy);
}

void Sheet::addLeftButton(QAbstractButton *button) { m_buttons->insertWidget(0, button); }

void Sheet::setContent(QWidget *content) {
	if (!m_scroll) {
		m_scroll = new QScrollArea;
		m_scroll->setFrameShape(QFrame::NoFrame);
		m_scroll->setWidgetResizable(true);
		m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		m_scroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
		m_column->insertWidget(m_column->indexOf(m_error), m_scroll);
	}
	if (m_content) m_content->deleteLater();
	m_content = content;
	m_scroll->setWidget(content);
	fitContent();
}

void Sheet::fitContent() {
	if (!m_scroll || !m_content) return adjustSize();
	// As tall as the content at the sheet's width, up to what fits under
	// the window's top.
	const int width = std::max(minimumWidth(), this->width()) - m_column->contentsMargins().left() -
					  m_column->contentsMargins().right();
	const int wanted = m_content->hasHeightForWidth() ? m_content->heightForWidth(width) : m_content->sizeHint().height();
	const int room = parentWidget() ? parentWidget()->window()->height() - 220 : 600;
	m_scroll->setFixedHeight(std::max(60, std::min(wanted, room)));
	adjustSize();
}

void Sheet::setError(const QString &error) {
	m_error->setText(error);
	m_error->setVisible(!error.isEmpty());
	adjustSize();
}

void Sheet::setBusy(bool busy) {
	m_busy = busy;
	m_accept->setEnabled(!busy && m_acceptAllowed);
	if (m_field) m_field->setEnabled(!busy);
}

void Sheet::paintEvent(QPaintEvent *) {
	// Flat, as the Tauri app's dialogs: the box colour, a hairline edge.
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing);
	const QRectF panel = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	painter.setPen(QPen(Color::appLine, 1));
	painter.setBrush(Color::appBox);
	painter.drawRoundedRect(panel, 12, 12);
}

std::optional<QString> Sheet::ask(QWidget *parent, const QString &title, const QString &message, const QString &accept,
								  const QString &initial, const QIcon &icon) {
	Sheet sheet(parent, title, message, accept, true);
	if (!icon.isNull()) sheet.setIcon(icon);
	sheet.field()->setText(initial);
	// The name without its extension, as Finder selects it.
	const qsizetype dot = initial.lastIndexOf('.');
	sheet.field()->setSelection(0, dot > 0 ? dot : initial.size());
	connect(&sheet, &Sheet::submitted, &sheet, [&sheet](const QString &text) {
		if (!text.trimmed().isEmpty()) sheet.accept();
	});
	if (sheet.exec() != QDialog::Accepted) return std::nullopt;
	return sheet.field()->text().trimmed();
}

namespace {
// PrivateDrive's own icons: the system's would be asked of the system for
// every file shown.
class KindIcons : public QAbstractFileIconProvider {
public:
	QIcon icon(IconType type) const override { return Theme::kind(type == File ? "Document" : "Folder"); }
	QIcon icon(const QFileInfo &info) const override {
		if (info.isDir()) return Theme::kind(info.absoluteFilePath() == QDir::homePath() ? "Home" : "Folder");
		return Theme::kind("Document");
	}
};
} // namespace

std::optional<QString> Sheet::pick(QWidget *parent, const QString &title, bool folder, const QString &start) {
	Sheet sheet(parent, title, folder ? tr("Choose a folder, or type its path.") : tr("Choose a file, or type its path."),
				tr("Choose"), true);
	const QString from = start.isEmpty() ? QDir::homePath() : start;
	static KindIcons icons;
	auto *model = new QFileSystemModel(&sheet);
	model->setIconProvider(&icons);
	model->setReadOnly(true);
	// Hidden files show when the place to start is hidden (~/.ssh).
	const QDir::Filters hidden = from.contains("/.") ? QDir::Hidden : QDir::Filters();
	model->setFilter((folder ? QDir::AllDirs : QDir::AllDirs | QDir::Files) | QDir::NoDotAndDotDot | hidden);
	model->setRootPath(QDir::rootPath());
	auto *tree = new QTreeView;
	tree->setModel(model);
	tree->setRootIndex(model->index(QDir::rootPath()));
	for (int column = 1; column < model->columnCount(); ++column) tree->hideColumn(column);
	tree->setHeaderHidden(true);
	tree->setIconSize(QSize(18, 18));
	tree->setMinimumSize(520, 300);
	tree->setObjectName("pickTree");
	auto *box = new QVBoxLayout;
	box->addWidget(tree);
	sheet.addContent(box);
	const QString startAt = QFileInfo::exists(from) ? from : QFileInfo(from).absolutePath();
	const QModelIndex at = model->index(startAt);
	tree->setCurrentIndex(at);
	tree->scrollTo(at, QAbstractItemView::PositionAtCenter);
	sheet.field()->setText(QFileInfo::exists(from) ? from : QString());
	connect(tree->selectionModel(), &QItemSelectionModel::currentChanged, &sheet, [&sheet, model](const QModelIndex &current) {
		if (current.isValid()) sheet.field()->setText(model->filePath(current));
	});
	connect(tree, &QTreeView::doubleClicked, &sheet, [&sheet, model, folder](const QModelIndex &index) {
		if (!folder && !model->isDir(index)) sheet.submit();
	});
	connect(&sheet, &Sheet::submitted, &sheet, [&sheet, folder](const QString &typed) {
		QString path = typed.trimmed();
		if (path.startsWith("~")) path.replace(0, 1, QDir::homePath());
		const QFileInfo info(path);
		if (path.isEmpty() || !info.isAbsolute()) return sheet.setError(tr("Choose one, or type its full path."));
		if (folder && info.exists() && !info.isDir()) return sheet.setError(tr("That's a file, not a folder."));
		if (!folder && !info.isFile()) return sheet.setError(tr("There's no file there."));
		sheet.field()->setText(QDir::cleanPath(path));
		sheet.accept();
	});
	if (sheet.exec() != QDialog::Accepted) return std::nullopt;
	return sheet.field()->text();
}

bool Sheet::confirm(QWidget *parent, const QString &title, const QString &message, const QString &accept, bool danger,
					const QIcon &icon) {
	Sheet sheet(parent, title, message, accept, false, false, danger);
	if (!icon.isNull()) sheet.setIcon(icon);
	connect(&sheet, &Sheet::submitted, &sheet, &QDialog::accept);
	return sheet.exec() == QDialog::Accepted;
}
