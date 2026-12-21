#pragma once

#include <QJsonValue>
#include <QObject>
#include <QString>

#include <functional>

class Daemon;
class QLocalSocket;

// One request to the daemon over its local socket: the secret first, then
// the request, one JSON line each; the answer is one JSON line. Each call
// checks that the process answering is the daemon this app started, so a
// program that put its own socket in the daemon's place learns nothing.
namespace Rpc {

using Answer = std::function<void(const QJsonValue &result, const QString &error)>;

void query(Daemon *daemon, const QString &method, const QString &libraryId, const QJsonValue &payload, Answer answer);
// `timeoutMs`: how long the daemon may take (a browser sign-in waits for
// the person).
void action(Daemon *daemon, const QString &method, const QString &libraryId, const QJsonValue &payload, Answer answer,
			int timeoutMs = 120000);
void ping(Daemon *daemon, std::function<void(bool)> answered);

// Whether the connected `socket` is served by the daemon this app started.
bool servedByDaemon(QLocalSocket *socket, Daemon *daemon);

// The daemon's error, as a sentence: the innermost text of its answer.
QString readable(const QString &error);

} // namespace Rpc
