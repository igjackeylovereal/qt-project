#pragma once
#include <QObject>
#include <QHash>
#include <QJsonObject>
#include <functional>

// All operations run on the server socket event loop. No database state is added.
class CallRouter : public QObject {
 public:
  explicit CallRouter(QObject* parent = nullptr);
  std::function<bool(const QString&)> online;
  std::function<bool(const QString&, const QString&)> friends;
  std::function<void(const QString&, const QJsonObject&)> send;
  void Handle(const QString& authenticatedUser, const QByteArray& payload);
  void Offline(const QString& user);
  void Expire(qint64 now);
 private:
  struct Call {
    QString caller, callee, mode, phase;
    qint64 deadline = 0;
    int candidates = 0;
    int restarts = 0;
  };
  QHash<QString, Call> calls_;
  void End(const QString& id, const QString& reason);
  bool Busy(const QString& user) const;
};
