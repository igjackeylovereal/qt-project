#pragma once
#include <QObject>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <memory>

struct CallDevices { QStringList microphones, speakers, cameras; };
struct CallOptions {
  bool video = false;
  int microphone = -1, speaker = -1, camera = 0;
  QJsonArray iceServers;
};
class CallEngine : public QObject {
  Q_OBJECT
 public:
  explicit CallEngine(QObject* parent = nullptr);
  ~CallEngine();
  static bool Available();
  static CallDevices Devices();
  static int CheckMedia(); // In-process synthetic media check; no devices or accounts.
  bool Start(const CallOptions& options);
  void Offer();
  void RestartIce();
  void Receive(const QJsonObject& event);
  void Mute(bool muted);
  bool Camera(bool enabled);
  QImage LocalFrame();
  QImage RemoteFrame();
 signals:
  void outgoing(const QJsonObject& event);
  void connectionState(const QString& state);
  void failed(const QString& reason);
  void notice(const QString& message);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
