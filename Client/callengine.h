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
  // 音频设备选 -1 使用系统默认，摄像头选 -1 表示关闭本地采集。
  int microphone = -1, speaker = -1, camera = 0;
  QJsonArray iceServers;
};

// 封装单通呼叫的 WebRTC 连接、音视频设备和轨道。
// Qt 控制层调用此接口，WebRTC 的网络、工作和信令线程由实现层管理。
class CallEngine : public QObject {
  Q_OBJECT
 public:
  explicit CallEngine(QObject* parent = nullptr);
  ~CallEngine();
  // 取决于当前构建是否启用 WebRTC。
  static bool Available();
  static CallDevices Devices();
  static int CheckMedia(); // 进程内合成媒体自检，使用虚拟音频和合成画面。
  // 初始化连接和所选设备，返回是否初始化成功。
  bool Start(const CallOptions& options);
  // 主叫在收到 accept 后生成初始 SDP offer。
  void Offer();
  void RestartIce();
  // 接收经信令服务转发的 offer、answer 或 ICE 候选。
  void Receive(const QJsonObject& event);
  void Mute(bool muted);
  bool Camera(int device);
  void SetPortrait(bool portrait);
  int AudioVolume(bool microphone) const;
  bool SetAudioVolume(bool microphone, int percent);
  bool SetSpeakerMuted(bool muted);
  // 由 Qt 界面定时拉取最近一帧，尚无画面时返回空图像。
  QImage LocalFrame();
  QImage RemoteFrame();
 signals:
  // 由控制器把引擎生成的 SDP 和 ICE 消息封装成信令包发出。
  void outgoing(const QJsonObject& event);
  void connectionState(const QString& state);
  void failed(const QString& reason);
  void notice(const QString& message);
 private:
  struct Impl;
  // 引擎独占 WebRTC 实现及其资源，销毁时通过 Impl 清理。
  std::unique_ptr<Impl> impl_;
};
