#include "callrouter.h"
#include <QDateTime>
#include <QJsonDocument>
#include <QTimer>
#include <QUuid>

CallRouter::CallRouter(QObject* parent) : QObject(parent) {
  auto timer = new QTimer(this);
  connect(timer, &QTimer::timeout, this, [this] { Expire(QDateTime::currentMSecsSinceEpoch()); });
  timer->start(1000);
}
bool CallRouter::Busy(const QString& user) const {
  for (auto it = calls_.cbegin(); it != calls_.cend(); ++it)
    if (it->caller == user || it->callee == user) return true;
  return false;
}
void CallRouter::End(const QString& id, const QString& reason) {
  if (!calls_.contains(id)) return;
  const Call call = calls_.take(id);
  QJsonObject event{{"version", 1}, {"action", "end"}, {"callId", id}, {"reason", reason}};
  send(call.caller, event);
  send(call.callee, event);
}
void CallRouter::Offline(const QString& user) {
  const auto ids = calls_.keys();
  for (const auto& id : ids)
    if (calls_.contains(id) && (calls_[id].caller == user || calls_[id].callee == user)) End(id, "offline");
}
void CallRouter::Expire(qint64 now) {
  const auto ids = calls_.keys();
  for (const auto& id : ids)
    if (calls_.contains(id) && calls_[id].deadline && calls_[id].deadline <= now) End(id, "timeout");
}
void CallRouter::Handle(const QString& user, const QByteArray& payload) {
  if (!send || user.isEmpty() || payload.size() > 96 * 1024) return;
  const auto doc = QJsonDocument::fromJson(payload);
  if (!doc.isObject()) return;
  const auto request = doc.object();
  const QString id = request.value("callId").toString();
  const QString action = request.value("action").toString();
  if (request.value("version").toInt() != 1 || id.size() != 36 || QUuid(id).isNull()) return;
  auto error = [&](const QString& reason) {
    send(user, QJsonObject{{"version", 1}, {"action", "error"}, {"callId", id}, {"reason", reason}});
  };
  if (action == "invite") {
    if (calls_.contains(id)) { error("duplicate"); return; }
    const QString peer = request.value("to").toString();
    const QString mode = request.value("mode").toString();
    if (peer.isEmpty() || peer.size() > 32 || peer == user || (mode != "audio" && mode != "video")) { error("invalid"); return; }
    if (Busy(user) || Busy(peer)) { error("busy"); return; }
    if (!online || !online(peer)) { error("offline"); return; }
    if (!friends || !friends(user, peer)) { error("forbidden"); return; }
    if (calls_.size() >= 1024) { error("capacity"); return; }
    Call call;
    call.caller = user; call.callee = peer; call.mode = mode; call.phase = "ringing";
    call.deadline = QDateTime::currentMSecsSinceEpoch() + 30000;
    calls_.insert(id, call);
    send(peer, QJsonObject{{"version", 1}, {"action", "invite"}, {"callId", id}, {"from", user}, {"mode", mode}});
    return;
  }
  auto it = calls_.find(id);
  if (it == calls_.end()) { error("stale"); return; }
  Call& call = it.value();
  if (user != call.caller && user != call.callee) { error("forbidden"); return; }
  const QString peer = user == call.caller ? call.callee : call.caller;
  if (action == "hangup") { End(id, "hangup"); return; }
  if (action == "reject" && user == call.callee && call.phase == "ringing") { End(id, "rejected"); return; }
  QJsonObject event{{"version", 1}, {"action", action}, {"callId", id}, {"from", user}};
  if (action == "accept" && user == call.callee && call.phase == "ringing") {
    call.phase = "accepted";
    call.deadline = QDateTime::currentMSecsSinceEpoch() + 45000;
  } else if (action == "offer" && user == call.caller && (call.phase == "accepted" || call.phase == "active")) {
    const QString sdp = request.value("sdp").toString();
    if (sdp.isEmpty() || sdp.toUtf8().size() > 64 * 1024) { error("invalid_sdp"); return; }
    if (call.phase == "active") {
      if (++call.restarts > 3) { End(id, "restart_limit"); return; }
      call.candidates = 0;
      call.deadline = QDateTime::currentMSecsSinceEpoch() + 15000;
    }
    call.phase = "offered"; event.insert("sdp", sdp);
  } else if (action == "answer" && user == call.callee && call.phase == "offered") {
    const QString sdp = request.value("sdp").toString();
    if (sdp.isEmpty() || sdp.toUtf8().size() > 64 * 1024) { error("invalid_sdp"); return; }
    call.phase = "active"; event.insert("sdp", sdp);
  } else if (action == "connected" && call.phase == "active") {
    call.deadline = 0;
    return;
  } else if (action == "camera" && call.mode == "video" && call.phase == "active" && request.value("enabled").isBool()) {
    event.insert("enabled", request.value("enabled"));
  } else if (action == "ice" && call.phase != "ringing") {
    const QString candidate = request.value("candidate").toString();
    const QString mid = request.value("mid").toString();
    const int index = request.value("mline").toInt(-1);
    if (candidate.isEmpty() || candidate.size() > 4096 || mid.size() > 64 || index < 0 || index > 16 || ++call.candidates > 512) {
      End(id, "invalid_ice"); return;
    }
    event.insert("candidate", candidate); event.insert("mid", mid); event.insert("mline", index);
  } else { error("invalid_state"); return; }
  send(peer, event);
}
