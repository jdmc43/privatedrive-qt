#pragma once

#include <QString>

// Passphrases for vaults, as the Tauri app makes them (passphrase.ts):
// words from the EFF large wordlist picked with the system's secure random
// numbers, and an estimate of how hard a passphrase is to guess. Whoever
// holds the encrypted files can guess offline as long as they like, so a
// vault asks for at least MinBits.
namespace Passphrase {

constexpr int MinWords = 5;
constexpr int MaxWords = 12;
constexpr int DefaultWords = 7;
constexpr double MinBits = 60;

// `count` words picked at random, separated by spaces.
QString generate(int count);

struct Strength {
	double bits = 0;
	bool exact = false; // a generated passphrase left as it was
	QString level;		// weak, fair, strong, very strong
};

// How hard `text` is to guess; exact when it is `generated` unchanged.
Strength strength(const QString &text, const QString &generated = {});

} // namespace Passphrase
