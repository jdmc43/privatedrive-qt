#include "Passphrase.h"

#include <QFile>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <cmath>

namespace {

const QStringList &words() {
	static const QStringList list = [] {
		QFile file(QStringLiteral(":/eff_large_wordlist.txt"));
		// Built into the app: it opens, or there are no words to offer.
		if (!file.open(QIODevice::ReadOnly)) return QStringList();
		return QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
	}();
	return list;
}

bool isWord(const QString &token) {
	static const QSet<QString> set(words().cbegin(), words().cend());
	return set.contains(token.toLower());
}

const double BitsPerWord = std::log2(7776.0);
// A word not on the list, as if from the most common few thousand.
constexpr double CommonWordBits = 11;
// A two- or three-letter word: a, my, to, the...
constexpr double ShortWordBits = 7;

int poolSize(const QString &text) {
	int pool = 0;
	if (text.contains(QRegularExpression("[a-z]"))) pool += 26;
	if (text.contains(QRegularExpression("[A-Z]"))) pool += 26;
	if (text.contains(QRegularExpression("[0-9]"))) pool += 10;
	if (text.contains(QRegularExpression(R"([!-/:-@\[-`{-~])"))) pool += 33;
	if (text.contains(QRegularExpression(R"(\s)"))) pool += 1;
	if (text.contains(QRegularExpression(R"([^\x00-\x7f])"))) pool += 100;
	return std::max(pool, 2);
}

bool isLetter(const QString &text, qsizetype at) {
	if (at < 0 || at >= text.size()) return false;
	const QChar c = text.at(at);
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

double capitalBits(const QString &run) {
	if (run == run.toLower()) return 0;
	if (run.at(0) != run.at(0).toLower() && run.mid(1) == run.mid(1).toLower()) return 1;
	if (run == run.toUpper()) return 1;
	return run.size();
}

// The estimate passphrase.ts makes: what an attacker trying the likely
// guesses first would pay for each part.
double estimate(const QString &text) {
	if (text.isEmpty()) return 0;
	const double perChar = std::log2(double(poolSize(text)));
	const QString lower = text.toLower();
	QSet<QChar> separators;
	double bits = 0;
	qsizetype i = 0;
	static const QRegularExpression lettersOnly("^[a-z]+$");
	static const QRegularExpression separator(R"([\s\-_.,])");
	while (i < text.size()) {
		const QChar c = text.at(i);
		// A word: a run of letters starting here.
		if (isLetter(text, i) && !isLetter(text, i - 1)) {
			qsizetype end = i;
			while (isLetter(text, end)) ++end;
			const QString run = text.mid(i, end - i);
			const QString word = lower.mid(i, end - i);
			if (run.size() <= 12) {
				const double cost = isWord(word) ? BitsPerWord : run.size() <= 3 ? ShortWordBits : CommonWordBits;
				bits += std::min(cost, run.size() * perChar) + capitalBits(run);
				i = end;
				continue;
			}
		}
		// Words run together: the longest from the list starting here.
		qsizetype word = 0;
		for (qsizetype end = std::min(text.size(), i + 9); end - i >= 3; --end) {
			const QString part = lower.mid(i, end - i);
			if (lettersOnly.match(part).hasMatch() && isWord(part)) {
				word = end - i;
				break;
			}
		}
		if (word) {
			bits += BitsPerWord + capitalBits(text.mid(i, word));
			i += word;
			continue;
		}
		// A separator costs its choice once.
		if (separator.match(QString(c)).hasMatch()) {
			if (!separators.contains(c)) bits += 2;
			separators.insert(c);
			i += 1;
			continue;
		}
		// Something seen already.
		qsizetype repeat = 0;
		for (qsizetype len = std::min<qsizetype>(text.size() - i, 16); len >= 3; --len) {
			if (text.left(i).contains(text.mid(i, len))) {
				repeat = len;
				break;
			}
		}
		if (repeat) {
			bits += 2;
			i += repeat;
			continue;
		}
		// A run: abc, 321, aaa.
		const int step = i > 0 ? text.at(i).unicode() - text.at(i - 1).unicode() : 1000;
		bits += std::abs(step) <= 1 ? 1 : perChar;
		i += 1;
	}
	return bits;
}

} // namespace

namespace {
// A uniform index below `n` from the system's secure generator, without
// the bias of a plain modulo.
quint32 randomIndex(quint32 n) {
	const quint64 limit = ((quint64(1) << 32) / n) * n;
	for (;;) {
		const quint32 value = QRandomGenerator::system()->generate();
		if (value < limit) return value % n;
	}
}
} // namespace

QString Passphrase::generate(int count) {
	const QStringList &list = words();
	QStringList picked;
	for (int i = 0; i < count; ++i) picked << list.at(randomIndex(quint32(list.size())));
	return picked.join(' ');
}

Passphrase::Strength Passphrase::strength(const QString &text, const QString &generated) {
	const QString value = text.trimmed();
	Strength measured;
	if (!generated.isEmpty() && value == generated) {
		measured.bits = generated.split(' ').size() * BitsPerWord;
		measured.exact = true;
	} else {
		measured.bits = estimate(value);
	}
	measured.level = measured.bits < MinBits ? "weak" : measured.bits < 75 ? "fair" : measured.bits < 100 ? "strong" : "very strong";
	return measured;
}
