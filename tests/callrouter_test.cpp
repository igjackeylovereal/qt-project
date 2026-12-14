#include "../Server/callrouter.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QDateTime>
#include <QTextStream>
#include <QUuid>
#include <cstdlib>
int checks = 0;
void Check(bool ok, const char* label) {
  QTextStream(stdout) << (ok ? "PASS " : "FAIL ") << label << '\n';
  if (!ok) std::exit(1);
  ++checks;
}
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  CallRouter router;
  QList<QPair<QString, QJsonObject>> events;
  router.send = [&](const QString& user, const QJsonObject& event) { events.append(qMakePair(user, event)); };
  router.online = [](const QString& user) { return user != "offline"; };
  router.friends = [](const QString&, const QString& user) { return user != "stranger"; };
  QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto request = [&](QString user, QString action, QJsonObject extra = QJsonObject()) {
    events.clear();
    extra.insert("version", 1); extra.insert("callId", id); extra.insert("action", action);
    router.Handle(user, QJsonDocument(extra).toJson(QJsonDocument::Compact));
  };
  auto invite = [&](QString target) { request("alice", "invite", {{"to", target}, {"mode", "video"}, {"from", "mallory"}}); };
  request("", "invite", {{"to", "bob"}, {"mode", "video"}});
  Check(events.isEmpty(), "unauthenticated caller rejected");
  invite("offline"); Check(events.last().second.value("reason") == "offline", "offline peer");
  invite("stranger"); Check(events.last().second.value("reason") == "forbidden", "non-friend rejected");
  invite("bob"); Check(events.size() == 1 && events[0].first == "bob" && events[0].second.value("from") == "alice", "authenticated identity replaces spoofed from");
  invite("bob"); Check(events.last().second.value("reason") == "duplicate", "duplicate invitation preserves existing call");
  request("mallory", "hangup"); Check(events.last().second.value("reason") == "forbidden", "third party cannot end a call");
  const QString active = id;
  id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  request("charlie", "invite", {{"to", "bob"}, {"mode", "audio"}});
  Check(events.last().second.value("reason") == "busy", "third caller gets busy");
  id = active;
  request("alice", "accept"); Check(events.last().second.value("reason") == "invalid_state", "caller cannot accept own invitation");
  request("bob", "accept"); Check(events.last().first == "alice" && events.last().second.value("action") == "accept", "callee accepts");
  request("bob", "offer", {{"sdp", "x"}}); Check(events.last().second.value("reason") == "invalid_state", "callee cannot send offer");
  request("alice", "offer", {{"sdp", QString(65537, 'x')}}); Check(events.last().second.value("reason") == "invalid_sdp", "oversized SDP rejected");
  request("alice", "offer", {{"sdp", "offer"}}); Check(events.last().second.value("sdp") == "offer", "offer forwarded");
  request("bob", "answer", {{"sdp", "answer"}}); Check(events.last().second.value("sdp") == "answer", "answer forwarded");
  request("alice", "ice", {{"candidate", "candidate:x"}, {"mid", "0"}, {"mline", 0}});
  Check(events.last().first == "bob" && events.last().second.value("candidate") == "candidate:x", "ICE forwarded to participant only");
  request("bob", "connected"); events.clear(); router.Expire(QDateTime::currentMSecsSinceEpoch() + 120000);
  Check(events.isEmpty(), "connected call not expired by setup timeout");
  request("alice", "camera", {{"enabled", false}});
  Check(events.last().first == "bob" && events.last().second.value("enabled") == false, "camera state forwarded without changing call mode");
  request("alice", "offer", {{"sdp", "restart-offer"}});
  Check(events.last().second.value("sdp") == "restart-offer", "caller may restart ICE after connection");
  request("bob", "answer", {{"sdp", "restart-answer"}});
  Check(events.last().second.value("sdp") == "restart-answer", "callee may answer ICE restart");
  request("bob", "connected");
  request("alice", "hangup"); Check(events.size() == 2 && events[0].second.value("action") == "end", "hangup notifies both peers");
  id = QUuid::createUuid().toString(QUuid::WithoutBraces); invite("bob");
  Check(events.last().first == "bob", "users can call again after hangup");
  request("bob", "reject"); Check(events.size() == 2 && events.last().second.value("reason") == "rejected", "reject releases both users");
  id = QUuid::createUuid().toString(QUuid::WithoutBraces); invite("bob");
  events.clear(); router.Expire(QDateTime::currentMSecsSinceEpoch() + 31000);
  Check(events.size() == 2 && events.last().second.value("reason") == "timeout", "ring timeout releases both users");
  id = QUuid::createUuid().toString(QUuid::WithoutBraces); invite("bob");
  events.clear(); router.Offline("bob");
  Check(events.size() == 2 && events.last().second.value("reason") == "offline", "disconnect terminates call");
  request("alice", "ice", {{"candidate", "late"}, {"mid", "0"}, {"mline", 0}});
  Check(events.last().second.value("reason") == "stale", "late candidate cannot revive ended call");
  events.clear(); router.Handle("alice", "not-json"); router.Handle("alice", QByteArray(100000, 'x'));
  Check(events.isEmpty(), "malformed and oversized signaling rejected");
  QTextStream(stdout) << checks << " call routing checks passed\n";
}
