#include "callcontroller.h"
#include "client.h"
#include "protocol.h"
#include "../common/callconfig.h"
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QActionGroup>
#include <QGridLayout>
#include <QMenu>
#include <QPainter>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QWidgetAction>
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

enum class CallIcon { Microphone, Speaker, Camera, Hangup };

QIcon MakeCallIcon(CallIcon icon) {
  QPixmap canvas(64, 64);
  canvas.fill(Qt::transparent);
  QPainter painter(&canvas);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.scale(2, 2);
  painter.setPen(QPen(QColor("#f0f6ff"), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  switch (icon) {
  case CallIcon::Microphone:
    painter.drawRoundedRect(QRectF(13, 5, 6, 14), 3, 3);
    painter.drawArc(QRectF(9, 8, 14, 15), 180 * 16, 180 * 16);
    painter.drawLine(16, 23, 16, 27); painter.drawLine(12, 27, 20, 27);
    break;
  case CallIcon::Speaker:
    painter.drawPolygon(QPolygon({{5, 13}, {10, 13}, {16, 8}, {16, 24}, {10, 19}, {5, 19}}));
    painter.drawArc(QRectF(14, 10, 10, 12), -55 * 16, 110 * 16);
    painter.drawArc(QRectF(12, 6, 17, 20), -55 * 16, 110 * 16);
    break;
  case CallIcon::Camera:
    painter.drawRoundedRect(QRectF(4, 9, 16, 14), 3, 3);
    painter.drawPolygon(QPolygon({{20, 14}, {27, 10}, {27, 22}, {20, 18}}));
    break;
  case CallIcon::Hangup:
    painter.drawArc(QRectF(5, 12, 22, 15), 25 * 16, 130 * 16);
    painter.drawLine(6, 16, 6, 21); painter.drawLine(26, 16, 26, 21);
    break;
  }
  return QIcon(canvas);
}

QToolButton* CallButton(QWidget* parent, CallIcon icon, const QString& text) {
  auto button = new QToolButton(parent);
  button->setProperty("callControl", true);
  button->setIcon(MakeCallIcon(icon));
  button->setIconSize(QSize(30, 30));
  button->setText(text);
  button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
  button->setFixedSize(88, 68);
  return button;
}

void OpenMenuAbove(QToolButton* button, QMenu* menu) {
  QObject::connect(button, &QToolButton::clicked, menu, [button, menu] {
    const auto size = menu->sizeHint();
    menu->popup(button->mapToGlobal(QPoint((button->width() - size.width()) / 2, -size.height() - 6)));
  });
}

void AddMenuHeading(QMenu* menu, const QString& text) {
  menu->addAction(text)->setEnabled(false);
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
  const bool videoCall = mode_ == "video";
  options_ = CallOptions{};
  options_.video = videoCall;
  microphoneMuted_ = speakerMuted_ = portrait_ = false;
  const auto devices = CallEngine::Devices();
  options_.camera = videoCall && !devices.cameras.isEmpty() ? 0 : -1;

  auto dialog = new QDialog(nullptr, Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
  window_ = dialog;
  dialog->setObjectName("callWindow");
  const QString title = videoCall ? QStringLiteral("视频通话") : QStringLiteral("语音通话");
  dialog->setWindowTitle(title + QStringLiteral(" · ") + peer_);
  dialog->setMinimumSize(356, videoCall ? 468 : 420);
  dialog->resize(420, videoCall ? 650 : 530);
  dialog->setStyleSheet(QStringLiteral(R"(
    QDialog#callWindow { background: qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 #24354d,stop:1 #111c2a); }
    QLabel { color:#eef5ff; background:transparent; }
    QLabel#callKind, QLabel#callNote, QLabel#callStatus { color:#afc0d6; }
    QLabel#callClock { color:#95ebdf; font-weight:600; }
    QLabel#callPeer { font-size:23px; font-weight:600; }
    QLabel#callAvatar { background:#325475; color:#e5f2ff; border-radius:16px; font-size:36px; font-weight:600; }
    QLabel#remoteVideo { background:#142033; border-radius:14px; color:#b9c9de; }
    QLabel#localVideo { background:#263950; border:1px solid #52708e; border-radius:8px; color:#d5e3f5; }
    QToolButton { background:#253953; color:#edf5ff; border:1px solid #416080; border-radius:8px; padding:4px 10px; }
    QToolButton:hover, QToolButton:checked { background:#355577; }
    QToolButton[callControl="true"] { border-radius:13px; padding:3px; }
    QToolButton#callEnd { background:#a83754; border-color:#cb637c; }
    QToolButton#callEnd:hover { background:#bd4262; }
    QToolButton:disabled { color:#8097b2; background:#1b2b40; }
    QPushButton#callAccept { background:#8ce2d3; color:#132b31; border:0; border-radius:8px; min-height:34px; font-weight:600; }
    QPushButton#callAccept:hover { background:#aff1e5; }
    QMenu { background:#22344b; color:#eef5ff; border:1px solid #466482; padding:6px; }
    QMenu::item { padding:7px 24px 7px 22px; }
    QMenu::item:selected { background:#355577; }
    QMenu::item:disabled { color:#8ba2be; }
    QSlider::groove:horizontal { height:4px; background:#476382; border-radius:2px; }
    QSlider::sub-page:horizontal { background:#8ce2d3; border-radius:2px; }
    QSlider::handle:horizontal { background:#e8f6ff; width:14px; margin:-5px 0; border-radius:7px; }
  )"));

  auto layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(16, 12, 16, 16);
  layout->setSpacing(10);
  auto top = new QHBoxLayout;
  auto kind = new QLabel(title, dialog); kind->setObjectName("callKind");
  auto pin = new QToolButton(dialog);
  pin->setText(QStringLiteral("置顶")); pin->setCheckable(true);
  connect(pin, &QToolButton::toggled, dialog, [dialog](bool enabled) {
    dialog->setWindowFlag(Qt::WindowStaysOnTopHint, enabled);
    dialog->show();
  });
  clock_ = new QLabel(dialog); clock_->setObjectName("callClock");
  top->addWidget(kind); top->addStretch(); top->addWidget(clock_); top->addStretch(); top->addWidget(pin);
  layout->addLayout(top);

  auto viewport = new QWidget(dialog);
  auto stage = new QGridLayout(viewport);
  stage->setContentsMargins(0, 0, 0, 0);
  remote_ = new QLabel(viewport); remote_->setObjectName("remoteVideo");
  remote_->setAlignment(Qt::AlignCenter);
  remote_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  remote_->setVisible(videoCall);
  stage->addWidget(remote_, 0, 0);
  identity_ = new QWidget(viewport);
  auto identityLayout = new QVBoxLayout(identity_);
  auto avatar = new QLabel(peer_.left(1).toUpper(), identity_); avatar->setObjectName("callAvatar");
  avatar->setFixedSize(94, 94); avatar->setAlignment(Qt::AlignCenter);
  auto peer = new QLabel(identity_); peer->setObjectName("callPeer");
  peer->setTextFormat(Qt::PlainText); peer->setText(peer_); peer->setAlignment(Qt::AlignCenter);
  peer->setWordWrap(true);
  identityLayout->addWidget(avatar, 0, Qt::AlignHCenter);
  identityLayout->addWidget(peer);
  stage->addWidget(identity_, 0, 0, Qt::AlignCenter);
  local_ = new QLabel(QStringLiteral("摄像头已关"), viewport); local_->setObjectName("localVideo");
  local_->setAlignment(Qt::AlignCenter); local_->setFixedSize(108, 82); local_->hide();
  stage->addWidget(local_, 0, 0, Qt::AlignTop | Qt::AlignRight);
  layout->addWidget(viewport, 1);

  status_ = new QLabel(incoming ? QStringLiteral("邀请你通话") : QStringLiteral("选择设备后发起呼叫"), dialog);
  status_->setObjectName("callStatus"); status_->setAlignment(Qt::AlignCenter); status_->setWordWrap(true);
  layout->addWidget(status_);
  note_ = new QLabel(dialog); note_->setObjectName("callNote");
  note_->setAlignment(Qt::AlignCenter); note_->setWordWrap(true); note_->hide();
  layout->addWidget(note_);

  accept_ = new QPushButton(incoming ? QStringLiteral("接听") : QStringLiteral("发起呼叫"), dialog);
  accept_->setObjectName("callAccept");
  layout->addWidget(accept_);
  microphone_ = CallButton(dialog, CallIcon::Microphone, QStringLiteral("麦克风"));
  speaker_ = CallButton(dialog, CallIcon::Speaker, QStringLiteral("扬声器"));
  camera_ = CallButton(dialog, CallIcon::Camera, options_.camera < 0 ? QStringLiteral("摄像头已关") : QStringLiteral("摄像头"));
  end_ = CallButton(dialog, CallIcon::Hangup, incoming ? QStringLiteral("拒绝") : QStringLiteral("取消"));
  end_->setObjectName("callEnd");
  auto controls = new QHBoxLayout;
  controls->addStretch(); controls->addWidget(microphone_);
  if (!videoCall) controls->addWidget(end_);
  controls->addWidget(speaker_);
  if (videoCall) controls->addWidget(camera_); else camera_->hide();
  controls->addStretch();
  layout->addLayout(controls);
  if (videoCall) layout->addWidget(end_, 0, Qt::AlignHCenter);

  for (bool microphone : {true, false}) {
    auto button = microphone ? microphone_ : speaker_;
    auto menu = new QMenu(button);
    menu->setMinimumWidth(250);
    AddMenuHeading(menu, microphone ? QStringLiteral("选择麦克风") : QStringLiteral("选择扬声器"));
    auto group = new QActionGroup(menu);
    const auto names = microphone ? devices.microphones : devices.speakers;
    for (int i = -1; i < names.size(); ++i) {
      auto action = menu->addAction(i < 0 ? QStringLiteral("系统默认") : names[i]);
      action->setCheckable(true); action->setData(i); group->addAction(action);
    }
    connect(group, &QActionGroup::triggered, dialog, [this, microphone](QAction* action) {
      (microphone ? options_.microphone : options_.speaker) = action->data().toInt();
    });
    menu->addSeparator();
    auto mute = menu->addAction(microphone ? QStringLiteral("关闭麦克风") : QStringLiteral("关闭扬声器"));
    connect(mute, &QAction::triggered, dialog, [this, microphone, button] {
      bool& muted = microphone ? microphoneMuted_ : speakerMuted_;
      if (!microphone && engine_ && !engine_->SetSpeakerMuted(!muted)) {
        note_->setText(QStringLiteral("当前扬声器不支持静音")); note_->show();
        return;
      }
      muted = !muted;
      if (microphone && engine_) engine_->Mute(muted);
      button->setText(microphone ? (muted ? QStringLiteral("麦克风已关") : QStringLiteral("麦克风"))
                                 : (muted ? QStringLiteral("扬声器已关") : QStringLiteral("扬声器")));
    });
    AddMenuHeading(menu, QStringLiteral("音量"));
    auto sliderAction = new QWidgetAction(menu);
    auto slider = new QSlider(Qt::Horizontal, menu);
    slider->setRange(0, 100); slider->setContentsMargins(12, 5, 12, 5);
    slider->setAccessibleName(microphone ? QStringLiteral("麦克风音量") : QStringLiteral("扬声器音量"));
    slider->setTracking(false);
    sliderAction->setDefaultWidget(slider); menu->addAction(sliderAction);
    connect(slider, &QSlider::valueChanged, dialog, [this, microphone](int value) {
      if (engine_ && !engine_->SetAudioVolume(microphone, value)) {
        note_->setText(QStringLiteral("当前设备无法调整音量")); note_->show();
      }
    });
    connect(menu, &QMenu::aboutToShow, dialog, [this, microphone, group, mute, slider] {
      const bool canChoose = !engine_;
      const int selected = microphone ? options_.microphone : options_.speaker;
      for (auto action : group->actions()) {
        action->setEnabled(canChoose);
        action->setChecked(action->data().toInt() == selected);
      }
      const bool muted = microphone ? microphoneMuted_ : speakerMuted_;
      mute->setText(microphone ? (muted ? QStringLiteral("开启麦克风") : QStringLiteral("关闭麦克风"))
                               : (muted ? QStringLiteral("开启扬声器") : QStringLiteral("关闭扬声器")));
      const int volume = engine_ ? engine_->AudioVolume(microphone) : -1;
      const QSignalBlocker block(slider);
      slider->setValue(qMax(0, volume)); slider->setEnabled(volume >= 0);
    });
    OpenMenuAbove(button, menu);
  }

  auto cameraMenu = new QMenu(camera_);
  cameraMenu->setMinimumWidth(220);
  AddMenuHeading(cameraMenu, QStringLiteral("选择摄像头"));
  auto cameraGroup = new QActionGroup(cameraMenu);
  for (int i = -1; i < devices.cameras.size(); ++i) {
    auto action = cameraMenu->addAction(i < 0 ? QStringLiteral("关闭摄像头") : devices.cameras[i]);
    action->setCheckable(true); action->setData(i); cameraGroup->addAction(action);
  }
  connect(cameraMenu, &QMenu::aboutToShow, dialog, [this, cameraGroup] {
    for (auto action : cameraGroup->actions()) action->setChecked(action->data().toInt() == options_.camera);
  });
  connect(cameraGroup, &QActionGroup::triggered, dialog, [this](QAction* action) {
    const int camera = action->data().toInt();
    const bool ok = !engine_ || engine_->Camera(camera);
    options_.camera = ok ? camera : -1;
    camera_->setText(options_.camera < 0 ? QStringLiteral("摄像头已关") : QStringLiteral("摄像头"));
    if (options_.camera < 0) local_->setText(QStringLiteral("摄像头已关"));
    if (!ok) { note_->setText(QStringLiteral("无法开启所选摄像头")); note_->show(); }
    if (phase_ == "active") Send(QJsonObject{{"action", "camera"}, {"enabled", options_.camera >= 0}});
  });
  cameraMenu->addSeparator();
  AddMenuHeading(cameraMenu, QStringLiteral("画面方向"));
  auto direction = new QActionGroup(cameraMenu);
  for (bool portrait : {false, true}) {
    auto item = cameraMenu->addAction(portrait ? QStringLiteral("竖向") : QStringLiteral("横向"));
    item->setCheckable(true); item->setChecked(!portrait); item->setData(portrait); direction->addAction(item);
  }
  connect(direction, &QActionGroup::triggered, dialog, [this](QAction* item) {
    portrait_ = item->data().toBool();
    local_->setFixedSize(portrait_ ? QSize(82, 108) : QSize(108, 82));
    if (engine_) engine_->SetPortrait(portrait_);
  });
  OpenMenuAbove(camera_, cameraMenu);

  connect(accept_, &QPushButton::clicked, this, [this, incoming] {
    if (phase_ != "preview" && phase_ != "incoming") return;
    accept_->hide(); end_->setText(incoming ? QStringLiteral("挂断") : QStringLiteral("取消"));
    phase_ = incoming ? "connecting" : "calling";
    status_->setText(incoming ? QStringLiteral("正在连接…") : QStringLiteral("等待对方接听…"));
    if (incoming) {
      if (!Media()) return;
      Send(QJsonObject{{"action", "accept"}});
    } else Send(QJsonObject{{"action", "invite"}, {"to", peer_}, {"mode", mode_}});
    if (!id_.isEmpty()) deadline_.start(incoming ? 45000 : 35000);
  });
  connect(end_, &QToolButton::clicked, dialog, &QDialog::reject);
  connect(dialog, &QDialog::rejected, this, [this] { Finish(QStringLiteral("通话已结束"), true); });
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
    if (options_.camera >= 0) { note_->setText(message); note_->show(); }
    options_.camera = -1;
    camera_->setText(QStringLiteral("摄像头已关"));
  });
  connect(engine, &CallEngine::connectionState, this, [this, engine, callId](const QString& state) {
    if (id_ != callId || engine_ != engine) return;
    if (state == "connected") {
      if (!connected_) duration_.start();
      connected_ = true; reconnecting_ = false; phase_ = "active"; deadline_.stop();
      end_->setText(QStringLiteral("挂断"));
      status_->setText(QStringLiteral("通话中"));
      Send(QJsonObject{{"action", "connected"}});
      if (mode_ == "video") Send(QJsonObject{{"action", "camera"}, {"enabled", options_.camera >= 0}});
    } else if (state == "disconnected" || state == "failed") {
      const bool startRestart = connected_ && !reconnecting_ && caller_;
      reconnecting_ = true;
      status_->setText(QStringLiteral("媒体连接中断，正在等待恢复（最多 15 秒）…"));
      if (!deadline_.isActive()) deadline_.start(15000);
      if (startRestart) engine_->RestartIce();
    }
  }, Qt::QueuedConnection);
  options_.iceServers = LoadCallConfig().value("iceServers").toArray();
  if (!engine->Start(options_)) { Finish(QStringLiteral("无法初始化媒体，请检查麦克风、扬声器及访问权限"), true); return false; }
  engine->Mute(microphoneMuted_);
  engine->SetPortrait(portrait_);
  if (speakerMuted_ && !engine->SetSpeakerMuted(true)) {
    speakerMuted_ = false; speaker_->setText(QStringLiteral("扬声器"));
    note_->setText(QStringLiteral("当前扬声器不支持静音")); note_->show();
  }
  if (options_.video) local_->show();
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
    if (!remoteCameraOn_) {
      remote_->clear(); identity_->show();
      status_->setText(QStringLiteral("对方摄像头已关闭"));
    } else if (!reconnecting_) status_->setText(QStringLiteral("通话中"));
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
  if (engine_ && speakerMuted_) engine_->SetSpeakerMuted(false);
  delete engine_; engine_ = nullptr;
  if (window_) {
    window_->disconnect(this);
    status_->setText(reason); note_->hide(); clock_->clear();
    remote_->clear(); local_->hide(); identity_->show();
    accept_->hide(); microphone_->setEnabled(false); speaker_->setEnabled(false); camera_->setEnabled(false);
    end_->setText(QStringLiteral("关闭"));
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
    if (options_.camera >= 0) ShowFrame(local_, engine_->LocalFrame());
    if (remoteCameraOn_) {
      const auto frame = engine_->RemoteFrame();
      if (!frame.isNull()) {
        identity_->hide();
        ShowFrame(remote_, frame);
      }
    }
  }
  if (connected_ && !reconnecting_) {
    const qint64 seconds = duration_.elapsed() / 1000;
    clock_->setText(QStringLiteral("%1:%2").arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0')));
  }
}
