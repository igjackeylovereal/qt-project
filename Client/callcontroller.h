#pragma once
#include "callengine.h"
#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
class QDialog;
class QLabel;
class QPushButton;
class QToolButton;

// 在客户端 Qt 主线程管理单通呼叫、设备选择和窗口，通过现有 TCP 连接收发信令。
class CallController : public QObject {
  Q_OBJECT
 public:
  static CallController& Get();
  // 从聊天窗口进入设备选择，确认发起后才发送 invite。
  void Start(const QString& peer, bool video);
  // 处理来电及当前 callId 的信令，按状态推进或交给媒体引擎。
  void Handle(const QJsonObject& event);
  // 信令连接断开时结束本地通话并释放媒体资源。
  void Offline();
 private:
  explicit CallController(QObject* parent);
  void Window(bool incoming);
  // 按窗口选项初始化媒体。排队回调需匹配当前呼叫和引擎实例。
  bool Media();
  // 将 JSON 封装为 kCallSignal PDU，发送后由 Client 释放 PDU。
  void Send(QJsonObject event);
  // 停止定时器并销毁引擎，按当前状态决定是否发送结束信令。
  void Finish(const QString& reason, bool notify);
  // 定时拉取最新画面并更新通话时长。
  void Refresh();
  // id_ 为空表示没有呼叫。phase_ 依次记录预备、响铃、连接和通话等界面阶段。
  QString id_, peer_, mode_, phase_;
  // 窗口销毁后自动置空，其子控件随窗口释放。
  QPointer<QDialog> window_;
  QLabel *status_ = nullptr, *note_ = nullptr, *local_ = nullptr, *remote_ = nullptr, *clock_ = nullptr;
  QWidget* identity_ = nullptr;
  QToolButton *microphone_ = nullptr, *speaker_ = nullptr, *camera_ = nullptr, *end_ = nullptr;
  QPushButton* accept_ = nullptr;
  CallOptions options_;
  bool microphoneMuted_ = false, speakerMuted_ = false, portrait_ = false;
  CallEngine* engine_ = nullptr;
  QTimer deadline_, frames_;
  QElapsedTimer duration_;
  bool connected_ = false, reconnecting_ = false;
  bool caller_ = false, remoteCameraOn_ = true;
};
