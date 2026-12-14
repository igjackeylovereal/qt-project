#include "callcontroller.h"
#include "client.h"
#include "protocol.h"
#include "../common/callconfig.h"
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QComboBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QJsonDocument>
#include <QUuid>
#include <QApplication>

namespace {
QString Explain(const QString& reason) {
  if (reason == "busy") return QStringLiteral("对方忙线，或你已有一通呼叫");
  if (reason == "offline") return QStringLiteral("对方已离线");
  if (reason == "forbidden") return QStringLiteral("无法呼叫：请确认双方为好友");
  if (reason == "rejected") return QStringLiteral("对方已拒绝");
  if (reason == "timeout") return QStringLiteral("等待或连接超时");
  if (reason == "hangup") return QStringLiteral("通话已结束");
  return QStringLiteral("通话已结束：") + reason;
}
void ShowFrame(QLabel* label, const QImage& image) {
  if (!image.isNull()) label->setPixmap(QPixmap::fromImage(image).scaled(label->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}
}
CallController& CallController::Get() {
  static auto instance = new CallController(&Client::GetInstance());
  return *instance;
}
CallController::CallController(QObject* parent) : QObject(parent) {
  deadline_.setSingleShot(true);
  connect(&deadline_, &QTimer::timeout, this, [this] { Finish(Explain("timeout"), true); });
  frames_.setInterval(100);
  connect(&frames_, &QTimer::timeout, this, &CallController::Refresh);
  connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { Finish(QStringLiteral("客户端退出"), true); });
}
void CallController::Send(QJsonObject event) {
  auto& client = Client::GetInstance();
  if (id_.isEmpty() || !client.logged_in_ || client.socket_.state() != QAbstractSocket::ConnectedState) return;
  event.insert("version", 1); event.insert("callId", id_);
  const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact);
  if (bytes.size() > 96 * 1024 || client.socket_.bytesToWrite() > 2 * 1024 * 1024) {
    Finish(QStringLiteral("信令发送缓冲已满"), false); return;
  }
  auto pdu = MakePdu(uint(bytes.size())); pdu->type = kCallSignal;
  memcpy(pdu->msg, bytes.constData(), size_t(bytes.size()));
  client.SendMsg(pdu);
}
void CallController::Start(const QString& peer, bool video) {
  if (!CallEngine::Available()) { QMessageBox::information(nullptr, QStringLiteral("通话"), QStringLiteral("请使用启用 WebRTC 的 Qt 6 Release 客户端")); return; }
  if (!id_.isEmpty()) { if (window_) { window_->show(); window_->raise(); } return; }
  if (!Client::GetInstance().logged_in_ || peer.isEmpty()) return;
  id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
  caller_ = true; remoteCameraOn_ = true;
  peer_ = peer; mode_ = video ? "video" : "audio"; phase_ = "preview";
  Window(false);
}
void CallController::Window(bool incoming) {
  auto dialog = new QDialog;
  window_ = dialog;
  dialog->setWindowTitle((mode_ == "video" ? QStringLiteral("视频通话 · ") : QStringLiteral("语音通话 · ")) + peer_);
  dialog->resize(820, 600);
  auto layout = new QVBoxLayout(dialog);
  status_ = new QLabel(incoming ? peer_ + QStringLiteral(" 来电，请选择设备后接听") : QStringLiteral("选择设备后发起呼叫"));
  layout->addWidget(status_);
  auto row = new QHBoxLayout;
  microphone_ = new QComboBox(dialog); speaker_ = new QComboBox(dialog); camera_ = new QComboBox(dialog);
  const auto devices = CallEngine::Devices();
  microphone_->addItem(QStringLiteral("系统默认麦克风"), -1);
  speaker_->addItem(QStringLiteral("系统默认扬声器"), -1);
  for (int i = 0; i < devices.microphones.size(); ++i) microphone_->addItem(devices.microphones[i], i);
  for (int i = 0; i < devices.speakers.size(); ++i) speaker_->addItem(devices.speakers[i], i);
  camera_->addItem(QStringLiteral("关闭本地摄像头"), -1);
  for (int i = 0; i < devices.cameras.size(); ++i) camera_->addItem(devices.cameras[i], i);
  if (!devices.cameras.isEmpty()) camera_->setCurrentIndex(1);
  row->addWidget(microphone_); row->addWidget(speaker_);
  if (mode_ == "video") row->addWidget(camera_); else camera_->hide();
  layout->addLayout(row);
  auto pictures = new QHBoxLayout;
  local_ = new QLabel(QStringLiteral("本地摄像头未开启")); remote_ = new QLabel(QStringLiteral("等待对方画面"));
  for (auto label : {local_, remote_}) {
    label->setAlignment(Qt::AlignCenter); label->setMinimumSize(300, 240);
    label->setStyleSheet("background:#142135;color:#dbeafe;border-radius:8px;");
    pictures->addWidget(label);
  }
  if (mode_ == "video") layout->addLayout(pictures);
  else { local_->hide(); remote_->hide(); layout->addLayout(pictures); }
  note_ = new QLabel(mode_ == "video" ? QStringLiteral("没有摄像头也可以继续接听音频和观看远端画面") : QStringLiteral("语音呼叫不会打开摄像头"));
  note_->setWordWrap(true); layout->addWidget(note_);
  auto buttons = new QHBoxLayout;
  accept_ = new QPushButton(incoming ? QStringLiteral("接听") : QStringLiteral("发起呼叫"));
  auto end = new QPushButton(incoming ? QStringLiteral("拒绝 / 挂断") : QStringLiteral("取消 / 挂断"));
  mute_ = new QPushButton(QStringLiteral("静音")); mute_->setCheckable(true); mute_->setEnabled(false);
  video_ = new QPushButton(QStringLiteral("关闭摄像头"), dialog); video_->setCheckable(true); video_->setEnabled(false);
  buttons->addWidget(accept_); buttons->addWidget(mute_);
  if (mode_ == "video") buttons->addWidget(video_); else video_->hide();
  buttons->addWidget(end); layout->addLayout(buttons);
  connect(accept_, &QPushButton::clicked, this, [this, incoming] {
    if (phase_ != "preview" && phase_ != "incoming") return;
    microphone_->setEnabled(false); speaker_->setEnabled(false); camera_->setEnabled(false); accept_->hide();
    phase_ = incoming ? "connecting" : "calling";
    status_->setText(incoming ? QStringLiteral("正在连接…") : QStringLiteral("等待对方接听…"));
    if (incoming) {
      if (!Media()) return;
      Send(QJsonObject{{"action", "accept"}});
    } else Send(QJsonObject{{"action", "invite"}, {"to", peer_}, {"mode", mode_}});
    deadline_.start(incoming ? 45000 : 35000);
  });
  connect(end, &QPushButton::clicked, dialog, &QDialog::reject);
  connect(dialog, &QDialog::rejected, this, [this] { Finish(QStringLiteral("通话已结束"), true); });
  connect(mute_, &QPushButton::toggled, this, [this](bool muted) {
    if (engine_) engine_->Mute(muted);
    mute_->setText(muted ? QStringLiteral("恢复麦克风") : QStringLiteral("静音"));
  });
  connect(video_, &QPushButton::toggled, this, [this](bool disabled) {
    if (!engine_) return;
    if (!engine_->Camera(!disabled)) {
      video_->blockSignals(true); video_->setChecked(true); video_->blockSignals(false);
      note_->setText(QStringLiteral("摄像头不可用，可继续使用音频及远端画面"));
      disabled = true;
    }
    video_->setText(disabled ? QStringLiteral("开启摄像头") : QStringLiteral("关闭摄像头"));
    if (phase_ == "active") Send(QJsonObject{{"action", "camera"}, {"enabled", !disabled}});
    if (disabled) { local_->clear(); local_->setText(QStringLiteral("本地摄像头已关闭")); }
  });
  dialog->show();
}
bool CallController::Media() {
  if (engine_) return true;
  auto engine = new CallEngine(this); engine_ = engine;
  const QString callId = id_;
  connect(engine, &CallEngine::outgoing, this, [this, engine, callId](const QJsonObject& event) { if (id_ == callId && engine_ == engine) Send(event); }, Qt::QueuedConnection);
  connect(engine, &CallEngine::failed, this, [this, engine, callId](const QString& reason) { if (id_ == callId && engine_ == engine) Finish(reason, true); }, Qt::QueuedConnection);
  connect(engine, &CallEngine::notice, this, [this, callId](const QString& message) {
    if (id_ != callId) return;
    note_->setText(message); video_->blockSignals(true); video_->setChecked(true); video_->blockSignals(false);
    video_->setText(QStringLiteral("开启摄像头"));
  });
  connect(engine, &CallEngine::connectionState, this, [this, engine, callId](const QString& state) {
    if (id_ != callId || engine_ != engine) return;
    if (state == "connected") {
      if (!connected_) duration_.start();
      connected_ = true; reconnecting_ = false; phase_ = "active"; deadline_.stop();
      Send(QJsonObject{{"action", "connected"}});
      if (mode_ == "video") Send(QJsonObject{{"action", "camera"}, {"enabled", !video_->isChecked()}});
    } else if (state == "disconnected" || state == "failed") {
      const bool startRestart = connected_ && !reconnecting_ && caller_;
      reconnecting_ = true;
      status_->setText(QStringLiteral("媒体连接中断，正在等待恢复（最多 15 秒）…"));
      if (!deadline_.isActive()) deadline_.start(15000);
      if (startRestart) engine_->RestartIce();
    }
  }, Qt::QueuedConnection);
  CallOptions options;
  options.video = mode_ == "video";
  options.microphone = microphone_->currentData().toInt(); options.speaker = speaker_->currentData().toInt();
  options.camera = camera_->currentData().toInt();
  options.iceServers = LoadCallConfig().value("iceServers").toArray();
  if (!engine->Start(options)) { Finish(QStringLiteral("无法初始化媒体，请检查麦克风、扬声器及访问权限"), true); return false; }
  mute_->setEnabled(true); video_->setEnabled(options.video && options.camera >= 0);
  frames_.start(); return true;
}
void CallController::Handle(const QJsonObject& event) {
  if (event.value("version").toInt() != 1) return;
  const QString id = event.value("callId").toString();
  const QString action = event.value("action").toString();
  if (action == "invite") {
    if (!id_.isEmpty() || !CallEngine::Available()) {
      auto& client = Client::GetInstance();
      const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"callId", id}, {"action", "reject"}}).toJson(QJsonDocument::Compact);
      auto pdu = MakePdu(uint(bytes.size())); pdu->type = kCallSignal;
      memcpy(pdu->msg, bytes.constData(), size_t(bytes.size())); client.SendMsg(pdu); return;
    }
    if (!Client::GetInstance().logged_in_) return;
    id_ = id; peer_ = event.value("from").toString(); mode_ = event.value("mode").toString(); phase_ = "incoming";
    caller_ = false; remoteCameraOn_ = true;
    Window(true); deadline_.start(35000); return;
  }
  if (id_.isEmpty() || id != id_) return;
  if (action == "end" || action == "error") { Finish(Explain(event.value("reason").toString()), action == "error"); return; }
  if (action == "camera" && mode_ == "video") {
    remoteCameraOn_ = event.value("enabled").toBool();
    if (!remoteCameraOn_) { remote_->clear(); remote_->setText(QStringLiteral("对方摄像头已关闭")); }
    return;
  }
  if (action == "accept" && phase_ == "calling") {
    phase_ = "connecting"; status_->setText(QStringLiteral("对方已接听，正在建立媒体连接…"));
    deadline_.start(45000);
    if (Media()) engine_->Offer();
  } else if (engine_ && (action == "offer" || action == "answer" || action == "ice")) engine_->Receive(event);
}
void CallController::Finish(const QString& reason, bool notify) {
  if (id_.isEmpty()) return;
  if (notify && phase_ != "preview") Send(QJsonObject{{"action", phase_ == "incoming" ? "reject" : "hangup"}});
  id_.clear(); phase_.clear(); connected_ = false; reconnecting_ = false;
  deadline_.stop(); frames_.stop();
  delete engine_; engine_ = nullptr;
  if (window_) {
    window_->disconnect(this);
    status_->setText(reason); note_->setText(QStringLiteral("关闭窗口后可以再次呼叫"));
    accept_->hide(); mute_->setEnabled(false); video_->setEnabled(false);
    window_->setAttribute(Qt::WA_DeleteOnClose);
    // Keep the result visible, but avoid retaining an earlier window across calls.
    auto old = window_; window_ = nullptr;
    old->show();
  }
}
void CallController::Offline() { Finish(QStringLiteral("信令连接已断开，请重新登录后呼叫"), false); }
void CallController::Refresh() {
  if (!engine_ || !window_) return;
  if (mode_ == "video") {
    if (!video_->isChecked()) ShowFrame(local_, engine_->LocalFrame());
    if (remoteCameraOn_) ShowFrame(remote_, engine_->RemoteFrame());
  }
  if (connected_ && !reconnecting_) {
    const qint64 seconds = duration_.elapsed() / 1000;
    status_->setText(QStringLiteral("通话中  %1:%2").arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0')));
  }
}
