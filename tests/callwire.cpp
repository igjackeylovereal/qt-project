#include "../Server/mytcpserver.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QThread>
#include <QTextStream>
#include <QUuid>
#include <cstdlib>

void Check(bool ok, const char* label) {
  QTextStream(stdout) << (ok ? "PASS " : "FAIL ") << label << '\n';
  if (!ok) std::exit(1);
}
bool Wait(const std::function<bool()>& predicate) {
  QElapsedTimer clock; clock.start();
  while (clock.elapsed() < 5000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    if (predicate()) return true;
    QThread::msleep(1);
  }
  return false;
}
class Harness : public QTcpServer {
 public:
  QHash<QString, MyTcpSocket*> peers;
  void incomingConnection(qintptr handle) override {
    auto peer = new MyTcpSocket;
    const QString name = peers.isEmpty() ? "alice" : "bob";
    peers.insert(name, peer); peer->setParent(this);
    peer->str_login_name_ = name; // Test-only identity injection. No account authentication tested.
    peer->setSocketDescriptor(handle);
    connect(peer, &QTcpSocket::readyRead, peer, &MyTcpSocket::RecvMsg);
    connect(peer, &QTcpSocket::disconnected, this, [name] { MyTcpServer::GetInstance().calls_.Offline(name); });
  }
};
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  Harness harness;
  auto& router = MyTcpServer::GetInstance().calls_;
  router.online = [&](const QString& name) { return harness.peers.contains(name) && harness.peers[name]->state() == QAbstractSocket::ConnectedState; };
  router.friends = [](const QString&, const QString&) { return true; }; // No database access in this fixture.
  router.send = [&](const QString& name, const QJsonObject& event) {
    if (!harness.peers.contains(name)) return;
    const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact);
    auto pdu = MakePdu(uint(bytes.size())); pdu->type = kCallSignal;
    memcpy(pdu->msg, bytes.constData(), size_t(bytes.size())); harness.peers[name]->SendMsg(pdu);
  };
  Check(harness.listen(QHostAddress::LocalHost), "listen on isolated loopback port");
  QTcpSocket a, b;
  a.connectToHost(QHostAddress::LocalHost, harness.serverPort());
  Check(Wait([&] { return harness.peers.size() == 1; }), "first injected TCP identity");
  b.connectToHost(QHostAddress::LocalHost, harness.serverPort());
  Check(Wait([&] { return harness.peers.size() == 2; }), "second injected TCP identity");
  const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto frame = [&](QString action, QJsonObject event = QJsonObject()) {
    event.insert("version", 1); event.insert("callId", id); event.insert("action", action);
    const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact);
    auto pdu = MakePdu(uint(bytes.size())); pdu->type = kCallSignal;
    memcpy(pdu->msg, bytes.constData(), size_t(bytes.size()));
    QByteArray result(reinterpret_cast<char*>(pdu), int(pdu->total_len)); free(pdu); return result;
  };
  QHash<QTcpSocket*, QByteArray> buffers;
  auto receive = [&](QTcpSocket& socket) {
    QJsonObject result;
    Wait([&] {
      auto& buffer = buffers[&socket]; buffer += socket.readAll();
      if (buffer.size() < int(sizeof(Pdu))) return false;
      uint length = 0; memcpy(&length, buffer.constData(), sizeof(length));
      if (buffer.size() < int(length)) return false;
      auto pdu = reinterpret_cast<const Pdu*>(buffer.constData());
      result = QJsonDocument::fromJson(QByteArray(pdu->msg, int(pdu->msg_len))).object();
      buffer.remove(0, int(length)); return true;
    });
    return result;
  };
  const auto invite = frame("invite", {{"to", "bob"}, {"mode", "audio"}, {"from", "mallory"}});
  a.write(invite.left(9)); a.flush();
  QCoreApplication::processEvents();
  Check(b.bytesAvailable() == 0, "incomplete signaling frame not dispatched");
  a.write(invite.mid(9));
  auto event = receive(b);
  Check(event.value("action") == "invite" && event.value("from") == "alice", "fragmented frame routes with authenticated identity");
  b.write(frame("accept") + frame("ice", {{"candidate", "candidate:test"}, {"mid", "0"}, {"mline", 0}}));
  Check(receive(a).value("action") == "accept", "coalesced accept routes first");
  Check(receive(a).value("action") == "ice", "coalesced ICE routes second");
  a.write(frame("offer", {{"sdp", "test-offer"}})); Check(receive(b).value("sdp") == "test-offer", "offer over production socket dispatcher");
  b.write(frame("answer", {{"sdp", "test-answer"}})); Check(receive(a).value("sdp") == "test-answer", "answer over production socket dispatcher");
  b.abort(); Check(receive(a).value("reason") == "offline", "peer disconnect ends call over TCP");
  a.abort();
  router.send = [](const QString&, const QJsonObject&) {};
  router.online = [](const QString&) { return false; };
  QTextStream(stdout) << "10 injected-identity TCP call checks passed\n";
}
