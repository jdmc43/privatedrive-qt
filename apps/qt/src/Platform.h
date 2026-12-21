#pragma once

#include <QCoreApplication>
#include <QString>

// What this system calls its parts, for the words the app shows: "This Mac"
// and the Keychain on macOS, "This PC" and Credential Manager on Windows,
// "This Computer" and the keyring elsewhere.
namespace Platform {

// The computer as a place, named (a sidebar row, a kind of storage).
inline QString thisComputer() {
#if defined(Q_OS_MACOS)
	return QCoreApplication::translate("Platform", "This Mac");
#elif defined(Q_OS_WIN)
	return QCoreApplication::translate("Platform", "This PC");
#else
	return QCoreApplication::translate("Platform", "This Computer");
#endif
}

// The same within a sentence: "every app on this Mac".
inline QString thisComputerInText() {
#if defined(Q_OS_MACOS)
	return QCoreApplication::translate("Platform", "this Mac");
#elif defined(Q_OS_WIN)
	return QCoreApplication::translate("Platform", "this PC");
#else
	return QCoreApplication::translate("Platform", "this computer");
#endif
}

// Where drives' settings are kept, starting a sentence.
inline QString keyring() {
#if defined(Q_OS_MACOS)
	return QCoreApplication::translate("Platform", "The Keychain");
#elif defined(Q_OS_WIN)
	return QCoreApplication::translate("Platform", "Credential Manager");
#else
	return QCoreApplication::translate("Platform", "Your keyring");
#endif
}

// A folder on an attached disk, as an example.
inline QString exampleDiskFolder() {
#if defined(Q_OS_MACOS)
	return QStringLiteral("/Volumes/External/Vault");
#elif defined(Q_OS_WIN)
	return QStringLiteral("E:\\Vault");
#else
	return QStringLiteral("/mnt/External/Vault");
#endif
}

} // namespace Platform
