#include "Bundle.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSysInfo>

namespace {

QString contents() { return QDir::cleanPath(QCoreApplication::applicationDirPath() + "/.."); }

#ifdef PD_REPO_ROOT
QString repo(const QString &relative) { return QStringLiteral(PD_REPO_ROOT "/") + relative; }

QString triple() {
	const QString cpu = QSysInfo::currentCpuArchitecture();
	return (cpu == "arm64" ? QStringLiteral("aarch64") : cpu) + QStringLiteral("-apple-darwin");
}
#endif

} // namespace

QString Bundle::program(const QString &name) {
	const QString beside = QCoreApplication::applicationDirPath() + "/" + name;
	if (QFileInfo(beside).isExecutable()) return beside;
#ifdef PD_REPO_ROOT
	// Development: the copies scripts/privatedrive/dev-sidecars.sh signs
	// (the Keychain trusts the daemon's with the drive list).
	const QString sidecar = repo("target/debug/" + name + "-" + triple());
	if (QFileInfo(sidecar).isExecutable()) return sidecar;
	return repo("target/debug/" + name);
#else
	return beside;
#endif
}

QString Bundle::programs() {
#ifdef PD_REPO_ROOT
	if (!QFileInfo::exists(QCoreApplication::applicationDirPath() + "/sd-vault-shell")) return repo("target/debug");
#endif
	return QCoreApplication::applicationDirPath();
}

QString Bundle::tools() {
	const QString bundled = contents() + "/Helpers/toolbox";
	if (QFileInfo::exists(bundled)) return bundled;
#ifdef PD_REPO_ROOT
	const QString built = repo("target/toolbox/" + triple() + "/bin");
	return QFileInfo::exists(built) ? built : repo("target/debug");
#else
	return bundled;
#endif
}

QString Bundle::resource(const QString &name) {
	const QString bundled = contents() + "/Resources/" + name;
	if (QFileInfo::exists(bundled)) return bundled;
#ifdef PD_REPO_ROOT
	return repo("target/toolbox/resources/" + name);
#else
	return bundled;
#endif
}
