#pragma once
#include "callengine.h"
#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
class QDialog;
class QLabel;
class QPushButton;
class QComboBox;
class CallController : public QObject {
  Q_OBJECT
 public:
  static CallController& Get();
  void Start(const QString& peer, bool video);
  void Handle(const QJsonObject& event);
  void Offline();
 private:
  explicit CallController(QObject* parent);
  void Window(bool incoming);
  bool Media();
  void Send(QJsonObject event);
  void Finish(const QString& reason, bool notify);
  void Refresh();
  QString id_, peer_, mode_, phase_;
  QPointer<QDialog> window_;
  QLabel *status_ = nullptr, *note_ = nullptr, *local_ = nullptr, *remote_ = nullptr;
  QComboBox *microphone_ = nullptr, *speaker_ = nullptr, *camera_ = nullptr;
  QPushButton *accept_ = nullptr, *mute_ = nullptr, *video_ = nullptr;
  CallEngine* engine_ = nullptr;
  QTimer deadline_, frames_;
  QElapsedTimer duration_;
  bool connected_ = false, reconnecting_ = false;
  bool caller_ = false, remoteCameraOn_ = true;
};
