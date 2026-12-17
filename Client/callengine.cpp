#ifdef QT_PROJECT_WITH_WEBRTC
#include "qt_project_webrtc_build_config.h"
#include "api/audio/create_audio_device_module.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_peerconnection_factory.h"
#include "api/environment/environment_factory.h"
#include "api/make_ref_counted.h"
#include "api/video_codecs/builtin_video_decoder_factory.h"
#include "api/video_codecs/builtin_video_encoder_factory.h"
#include "media/base/adapted_video_track_source.h"
#include "modules/video_capture/video_capture_factory.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"
#include "rtc_base/time_utils.h"
#include "rtc_base/win32_socket_init.h"
#include "api/video/i420_buffer.h"
#include "third_party/libyuv/include/libyuv/convert_argb.h"
#include <objbase.h>
#include <atomic>
#include <functional>
#include <mutex>
#endif
#include "callengine.h"
#include <QJsonDocument>
#include <QTransform>
#include <QEventLoop>
#include <QTimer>
#include <QTextStream>

#ifdef QT_PROJECT_WITH_WEBRTC
namespace {
class Apartment {
 public:
  explicit Apartment(DWORD mode = COINIT_MULTITHREADED) : result(CoInitializeEx(nullptr, mode)) {}
  ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
  // Qt's Windows GUI thread can already own an STA apartment. Only release
  // successful calls made by this object; the audio worker owns its own MTA.
  bool ok() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
 private:
  HRESULT result;
};
class FrameSink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
 public:
  void OnFrame(const webrtc::VideoFrame& frame) override {
    auto buffer = frame.video_frame_buffer()->ToI420();
    if (!buffer || buffer->width() > 4096 || buffer->height() > 2160) return;
    QImage next(buffer->width(), buffer->height(), QImage::Format_RGBA8888);
    if (next.isNull()) return;
    libyuv::I420ToABGR(buffer->DataY(), buffer->StrideY(), buffer->DataU(), buffer->StrideU(),
                      buffer->DataV(), buffer->StrideV(), next.bits(), next.bytesPerLine(), next.width(), next.height());
    if (frame.rotation() != webrtc::kVideoRotation_0) next = next.transformed(QTransform().rotate(int(frame.rotation())));
    std::lock_guard<std::mutex> lock(mutex);
    latest = std::move(next); // One latest frame, never an unbounded queued UI backlog.
  }
  QImage Read() { std::lock_guard<std::mutex> lock(mutex); return latest; }
 private:
  std::mutex mutex;
  QImage latest;
};
class CameraSource : public webrtc::AdaptedVideoTrackSource,
                     public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
 public:
  SourceState state() const override { return kLive; }
  bool remote() const override { return false; }
  bool is_screencast() const override { return false; }
  std::optional<bool> needs_denoising() const override { return std::nullopt; }
  void OnFrame(const webrtc::VideoFrame& frame) override {
    if (!portrait_) {
      webrtc::AdaptedVideoTrackSource::OnFrame(frame);
      return;
    }
    auto rotated = frame;
    rotated.set_rotation(webrtc::VideoRotation((int(frame.rotation()) + 90) % 360));
    webrtc::AdaptedVideoTrackSource::OnFrame(rotated);
  }
  void SetPortrait(bool portrait) { portrait_ = portrait; }
  bool Start(int index) {
    if (capture) return true;
    std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> info(webrtc::VideoCaptureFactory::CreateDeviceInfo());
    char name[256] = {}, id[256] = {};
    if (!info || index < 0 || info->GetDeviceName(uint32_t(index), name, sizeof(name), id, sizeof(id)) != 0) return false;
    capture = webrtc::VideoCaptureFactory::Create(id);
    if (!capture) return false;
    webrtc::VideoCaptureCapability desired;
    desired.width = 640; desired.height = 480; desired.maxFPS = 15; desired.videoType = webrtc::VideoType::kI420;
    webrtc::VideoCaptureCapability actual;
    if (info->GetBestMatchedCapability(id, desired, actual) < 0) { capture = nullptr; return false; }
    capture->RegisterCaptureDataCallback(this);
    if (capture->StartCapture(actual) != 0) { Stop(); return false; }
    return true;
  }
  void Stop() {
    if (!capture) return;
    capture->StopCapture(); capture->DeRegisterCaptureDataCallback(); capture = nullptr;
  }
  ~CameraSource() override { Stop(); }
 private:
  std::atomic<bool> portrait_{false};
  webrtc::scoped_refptr<webrtc::VideoCaptureModule> capture;
};
class SetObserver : public webrtc::SetSessionDescriptionObserver {
 public:
  explicit SetObserver(std::function<void(bool)> done) : done_(std::move(done)) {}
  void OnSuccess() override { done_(true); }
  void OnFailure(webrtc::RTCError) override { done_(false); }
 private:
  std::function<void(bool)> done_;
};
class CreateObserver : public webrtc::CreateSessionDescriptionObserver {
 public:
  explicit CreateObserver(std::function<void(QString)> done) : done_(std::move(done)) {}
  void OnSuccess(webrtc::SessionDescriptionInterface* raw) override {
    std::unique_ptr<webrtc::SessionDescriptionInterface> description(raw);
    std::string sdp;
    if (description) description->ToString(&sdp);
    done_(QString::fromStdString(sdp));
  }
  void OnFailure(webrtc::RTCError) override { done_(QString()); }
 private:
  std::function<void(QString)> done_;
};
}
struct CallEngine::Impl : webrtc::PeerConnectionObserver {
  struct Gate { std::atomic<bool> live{true}; CallEngine* owner; Impl* impl; };
  std::shared_ptr<Gate> gate = std::make_shared<Gate>();
  Apartment com;
  webrtc::WinsockInitializer winsock;
  webrtc::Environment environment = webrtc::CreateEnvironment();
  std::unique_ptr<webrtc::Thread> network = webrtc::Thread::CreateWithSocketServer();
  std::unique_ptr<webrtc::Thread> worker = webrtc::Thread::Create();
  std::unique_ptr<webrtc::Thread> signaling = webrtc::Thread::Create();
  std::unique_ptr<Apartment> workerCom;
  webrtc::scoped_refptr<webrtc::AudioDeviceModule> audio;
  webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory;
  webrtc::scoped_refptr<webrtc::PeerConnectionInterface> pc;
  webrtc::scoped_refptr<webrtc::AudioTrackInterface> audioTrack;
  webrtc::scoped_refptr<webrtc::VideoTrackInterface> videoTrack, remoteTrack;
  webrtc::scoped_refptr<CameraSource> camera;
  FrameSink localSink, remoteSink;
  QList<QJsonObject> pendingIce;
  CallOptions options;
  bool networkStarted = false, workerStarted = false, signalingStarted = false, ssl = false;
  bool remoteReady = false, localReady = false;
  bool diagnostic = false;
  QList<QJsonObject> localIce;
  explicit Impl(CallEngine* owner) { gate->owner = owner; gate->impl = this; }
  static void Post(const std::shared_ptr<Gate>& g, std::function<void(Impl*)> task) {
    if (!g->live) return;
    QMetaObject::invokeMethod(g->owner, [g, task] { if (g->live) task(g->impl); }, Qt::QueuedConnection);
  }
  ~Impl() {
    gate->live = false;
    if (pc) { pc->Close(); pc = nullptr; }
    if (signalingStarted) signaling->BlockingCall([this] {
      if (remoteTrack) remoteTrack->RemoveSink(&remoteSink);
      remoteTrack = nullptr;
      if (videoTrack) videoTrack->RemoveSink(&localSink);
      videoTrack = nullptr; audioTrack = nullptr;
    });
    if (workerStarted) worker->BlockingCall([this] { if (camera) camera->Stop(); });
    camera = nullptr;
    factory = nullptr;
    if (workerStarted) worker->BlockingCall([this] { if (audio) audio->Terminate(); audio = nullptr; workerCom.reset(); });
    if (signalingStarted) signaling->Stop();
    if (workerStarted) worker->Stop();
    if (networkStarted) network->Stop();
    if (ssl) webrtc::CleanupSSL();
  }
  bool Init() {
    if (!com.ok() || winsock.error() || !network || !worker || !signaling) return false;
    ssl = webrtc::InitializeSSL();
    if (!ssl) return false;
    networkStarted = network->Start(); workerStarted = worker->Start(); signalingStarted = signaling->Start();
    if (!networkStarted || !workerStarted || !signalingStarted) return false;
    return worker->BlockingCall([this] {
      workerCom = std::make_unique<Apartment>();
      if (!workerCom->ok()) return false;
      audio = webrtc::CreateAudioDeviceModule(environment, diagnostic ? webrtc::AudioDeviceModule::kDummyAudio : webrtc::AudioDeviceModule::kWindowsCoreAudio);
      return audio && audio->Init() == 0;
    });
  }
  bool Start(const CallOptions& input) {
    options = input;
    if (!Init()) return false;
    const bool devicesOk = worker->BlockingCall([this] {
      if (diagnostic) return true;
      int a = options.microphone < 0 ? audio->SetRecordingDevice(webrtc::AudioDeviceModule::kDefaultDevice)
                                     : audio->SetRecordingDevice(uint16_t(options.microphone));
      int b = options.speaker < 0 ? audio->SetPlayoutDevice(webrtc::AudioDeviceModule::kDefaultDevice)
                                 : audio->SetPlayoutDevice(uint16_t(options.speaker));
      return a == 0 && b == 0;
    });
    if (!devicesOk) return false;
    factory = webrtc::CreatePeerConnectionFactory(network.get(), worker.get(), signaling.get(), audio,
      webrtc::CreateBuiltinAudioEncoderFactory(), webrtc::CreateBuiltinAudioDecoderFactory(),
      webrtc::CreateBuiltinVideoEncoderFactory(), webrtc::CreateBuiltinVideoDecoderFactory(), nullptr, nullptr);
    if (!factory) return false;
    webrtc::PeerConnectionInterface::RTCConfiguration config;
    for (const auto& value : options.iceServers) {
      const auto item = value.toObject();
      webrtc::PeerConnectionInterface::IceServer server;
      for (const auto& url : item.value("urls").toArray()) server.urls.push_back(url.toString().toStdString());
      server.username = item.value("username").toString().toStdString();
      server.password = item.value("credential").toString().toStdString();
      if (!server.urls.empty()) config.servers.push_back(server);
    }
    webrtc::PeerConnectionDependencies dependencies(this);
    auto result = factory->CreatePeerConnectionOrError(config, std::move(dependencies));
    if (!result.ok()) return false;
    pc = result.MoveValue();
    auto source = factory->CreateAudioSource(webrtc::AudioOptions());
    audioTrack = factory->CreateAudioTrack("microphone", source.get());
    if (!audioTrack || !pc->AddTrack(audioTrack, {"call"}).ok()) return false;
    if (options.video) {
      camera = webrtc::make_ref_counted<CameraSource>();
      videoTrack = factory->CreateVideoTrack(camera, "camera");
      if (!videoTrack || !pc->AddTrack(videoTrack, {"call"}).ok()) return false;
      videoTrack->AddOrUpdateSink(&localSink, webrtc::VideoSinkWants());
      if (!diagnostic && (options.camera < 0 || !worker->BlockingCall([this] { return camera->Start(options.camera); }))) {
        videoTrack->set_enabled(false);
        emit gate->owner->notice(QStringLiteral("摄像头未开启，可继续使用音频和远端画面"));
      }
    }
    return true;
  }
  void MakeDescription(bool offer) {
    const auto g = gate;
    auto observer = webrtc::make_ref_counted<CreateObserver>([g, offer](QString sdp) {
      Post(g, [sdp, offer](Impl* p) {
        if (sdp.isEmpty()) { emit p->gate->owner->failed(QStringLiteral("创建媒体描述失败")); return; }
        const auto g = p->gate;
        auto set = webrtc::make_ref_counted<SetObserver>([g, sdp, offer](bool ok) {
          Post(g, [ok, sdp, offer](Impl* p) {
            if (!ok) { emit p->gate->owner->failed(QStringLiteral("设置本地媒体描述失败")); return; }
            emit p->gate->owner->outgoing(QJsonObject{{"action", offer ? "offer" : "answer"}, {"sdp", sdp}});
            p->localReady = true;
            const auto candidates = p->localIce; p->localIce.clear();
            for (const auto& item : candidates) emit p->gate->owner->outgoing(item);
            if (!offer && p->pc->peer_connection_state() == webrtc::PeerConnectionInterface::PeerConnectionState::kConnected)
              emit p->gate->owner->connectionState("connected");
          });
        });
        auto description = webrtc::CreateSessionDescription(offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer, sdp.toStdString());
        if (!description) { emit p->gate->owner->failed(QStringLiteral("本地媒体描述无效")); return; }
        p->pc->SetLocalDescription(set.get(), description.release());
      });
    });
    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions options;
    if (offer) pc->CreateOffer(observer.get(), options); else pc->CreateAnswer(observer.get(), options);
  }
  void Ice(const QJsonObject& event) {
    const auto candidate = webrtc::IceCandidate::Create(event.value("mid").toString().toStdString(),
      event.value("mline").toInt(), event.value("candidate").toString().toStdString());
    if (!candidate || !pc->AddIceCandidate(candidate.get())) emit gate->owner->failed(QStringLiteral("ICE 候选地址无效"));
  }
  void Receive(const QJsonObject& event) {
    if (!pc) return;
    const QString action = event.value("action").toString();
    if (action == "ice") {
      if (remoteReady) Ice(event);
      else if (pendingIce.size() < 256) pendingIce.append(event);
      else emit gate->owner->failed(QStringLiteral("ICE 缓冲已满"));
      return;
    }
    if (action != "offer" && action != "answer") return;
    const bool offer = action == "offer";
    remoteReady = false;
    if (offer) localReady = false;
    auto description = webrtc::CreateSessionDescription(offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer,
      event.value("sdp").toString().toStdString());
    if (!description) { emit gate->owner->failed(QStringLiteral("远端媒体描述无效")); return; }
    const auto g = gate;
    auto observer = webrtc::make_ref_counted<SetObserver>([g, offer](bool ok) {
      Post(g, [ok, offer](Impl* p) {
        if (!ok) { emit p->gate->owner->failed(QStringLiteral("设置远端媒体描述失败")); return; }
        p->remoteReady = true;
        const auto pending = p->pendingIce; p->pendingIce.clear();
        for (const auto& candidate : pending) p->Ice(candidate);
        if (offer) p->MakeDescription(false);
        else if (p->pc->peer_connection_state() == webrtc::PeerConnectionInterface::PeerConnectionState::kConnected)
          emit p->gate->owner->connectionState("connected");
      });
    });
    pc->SetRemoteDescription(observer.get(), description.release());
  }
  void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState) override {}
  void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface>) override {}
  void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState) override {}
  void OnIceCandidate(const webrtc::IceCandidate* candidate) override {
    const QJsonObject event{{"action", "ice"}, {"candidate", QString::fromStdString(candidate->ToString())},
      {"mid", QString::fromStdString(candidate->sdp_mid())}, {"mline", candidate->sdp_mline_index()}};
    Post(gate, [event](Impl* p) {
      if (p->localReady) emit p->gate->owner->outgoing(event);
      else if (p->localIce.size() < 256) p->localIce.append(event);
    });
  }
  void OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState state) override {
    using State = webrtc::PeerConnectionInterface::PeerConnectionState;
    QString value = state == State::kConnected ? "connected" : state == State::kDisconnected ? "disconnected"
      : state == State::kFailed ? "failed" : "connecting";
    Post(gate, [value](Impl* p) { emit p->gate->owner->connectionState(value); });
  }
  void OnTrack(webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> transceiver) override {
    const auto track = transceiver->receiver()->track();
    if (track && track->kind() == webrtc::MediaStreamTrackInterface::kVideoKind) {
      if (remoteTrack) remoteTrack->RemoveSink(&remoteSink);
      remoteTrack = static_cast<webrtc::VideoTrackInterface*>(track.get());
      remoteTrack->AddOrUpdateSink(&remoteSink, webrtc::VideoSinkWants());
    }
  }
};
CallEngine::CallEngine(QObject* parent) : QObject(parent) {}
CallEngine::~CallEngine() = default;
bool CallEngine::Available() { return true; }
CallDevices CallEngine::Devices() {
  CallEngine owner;
  Impl session(&owner);
  CallDevices result;
  if (!session.Init()) return result;
  session.worker->BlockingCall([&] {
    char name[webrtc::kAdmMaxDeviceNameSize] = {}, guid[webrtc::kAdmMaxGuidSize] = {};
    for (int i = 0; i < session.audio->RecordingDevices(); ++i)
      if (session.audio->RecordingDeviceName(uint16_t(i), name, guid) == 0) result.microphones << QString::fromUtf8(name);
    for (int i = 0; i < session.audio->PlayoutDevices(); ++i)
      if (session.audio->PlayoutDeviceName(uint16_t(i), name, guid) == 0) result.speakers << QString::fromUtf8(name);
  });
  std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> info(webrtc::VideoCaptureFactory::CreateDeviceInfo());
  if (info) for (uint32_t i = 0; i < info->NumberOfDevices(); ++i) {
    char name[256] = {}, id[256] = {};
    if (info->GetDeviceName(i, name, sizeof(name), id, sizeof(id)) == 0) result.cameras << QString::fromUtf8(name);
  }
  return result;
}
bool CallEngine::Start(const CallOptions& options) {
  impl_.reset(new Impl(this));
  if (impl_->Start(options)) return true;
  impl_.reset(); return false;
}
void CallEngine::Offer() { if (impl_ && impl_->pc) impl_->MakeDescription(true); }
void CallEngine::RestartIce() {
  if (!impl_ || !impl_->pc) return;
  impl_->pc->RestartIce(); impl_->localReady = false; impl_->remoteReady = false; impl_->MakeDescription(true);
}
void CallEngine::Receive(const QJsonObject& event) { if (impl_) impl_->Receive(event); }
void CallEngine::Mute(bool muted) { if (impl_ && impl_->audioTrack) impl_->audioTrack->set_enabled(!muted); }
bool CallEngine::Camera(int device) {
  if (!impl_ || !impl_->camera || !impl_->videoTrack) return false;
  if (device == impl_->options.camera && impl_->videoTrack->enabled()) return true;
  const bool ok = impl_->worker->BlockingCall([this, device] {
    impl_->camera->Stop();
    return device < 0 || impl_->camera->Start(device);
  });
  impl_->options.camera = ok ? device : -1;
  impl_->videoTrack->set_enabled(ok && device >= 0);
  return ok;
}
void CallEngine::SetPortrait(bool portrait) { if (impl_ && impl_->camera) impl_->camera->SetPortrait(portrait); }
int CallEngine::AudioVolume(bool microphone) const {
  if (!impl_ || !impl_->audio) return -1;
  return impl_->worker->BlockingCall([this, microphone] {
    auto& audio = *impl_->audio;
    uint32_t value = 0, maximum = 0;
    const int status = microphone ? audio.MicrophoneVolume(&value) : audio.SpeakerVolume(&value);
    const int limit = microphone ? audio.MaxMicrophoneVolume(&maximum) : audio.MaxSpeakerVolume(&maximum);
    return status == 0 && limit == 0 && maximum ? int((100 * value + maximum / 2) / maximum) : -1;
  });
}
bool CallEngine::SetAudioVolume(bool microphone, int percent) {
  if (!impl_ || !impl_->audio) return false;
  return impl_->worker->BlockingCall([this, microphone, percent] {
    auto& audio = *impl_->audio;
    uint32_t maximum = 0;
    const int limit = microphone ? audio.MaxMicrophoneVolume(&maximum) : audio.MaxSpeakerVolume(&maximum);
    if (limit != 0 || !maximum) return false;
    const auto value = (maximum * qBound(0, percent, 100) + 50) / 100;
    return (microphone ? audio.SetMicrophoneVolume(value) : audio.SetSpeakerVolume(value)) == 0;
  });
}
bool CallEngine::SetSpeakerMuted(bool muted) {
  return impl_ && impl_->audio &&
      impl_->worker->BlockingCall([this, muted] { return impl_->audio->SetSpeakerMute(muted) == 0; });
}
QImage CallEngine::LocalFrame() { return impl_ ? impl_->localSink.Read() : QImage(); }
QImage CallEngine::RemoteFrame() { return impl_ ? impl_->remoteSink.Read() : QImage(); }
int CallEngine::CheckMedia() {
  Apartment guiApartment(COINIT_APARTMENTTHREADED);
  if (!guiApartment.ok()) return 1;
  for (int cycle = 1; cycle <= 2; ++cycle) {
    CallEngine a, b;
    a.impl_.reset(new Impl(&a)); b.impl_.reset(new Impl(&b));
    a.impl_->diagnostic = true; b.impl_->diagnostic = true;
    CallOptions options; options.video = true; options.camera = -1;
    if (!a.impl_->Start(options) || !b.impl_->Start(options)) {
      QTextStream(stderr) << "FAIL synthetic engine initialization\n"; return 1;
    }
    a.Mute(true); b.Mute(true);
    QEventLoop loop;
    bool aConnected = false, bConnected = false, passed = false;
    int aSignals = 0, bSignals = 0, offers = 0, answers = 0;
    bool restarted = false;
    QObject::connect(&a, &CallEngine::outgoing, &b, [&](const QJsonObject& event) {
      ++aSignals; if (event.value("action") == "offer") ++offers; b.Receive(event);
    }, Qt::QueuedConnection);
    QObject::connect(&b, &CallEngine::outgoing, &a, [&](const QJsonObject& event) {
      ++bSignals; if (event.value("action") == "answer") ++answers; a.Receive(event);
    }, Qt::QueuedConnection);
    QObject::connect(&a, &CallEngine::connectionState, &loop, [&](QString state) { if (state == "connected") aConnected = true; });
    QObject::connect(&b, &CallEngine::connectionState, &loop, [&](QString state) { if (state == "connected") bConnected = true; });
    QObject::connect(&a, &CallEngine::failed, &loop, [&](QString reason) { QTextStream(stderr) << reason << '\n'; loop.quit(); }, Qt::QueuedConnection);
    QObject::connect(&b, &CallEngine::failed, &loop, [&](QString reason) { QTextStream(stderr) << reason << '\n'; loop.quit(); }, Qt::QueuedConnection);
    QTimer frames, timeout;
    QObject::connect(&frames, &QTimer::timeout, &loop, [&] {
      auto buffer = webrtc::I420Buffer::Create(320, 240);
      memset(buffer->MutableDataY(), 90, size_t(buffer->StrideY() * 240));
      memset(buffer->MutableDataU(), restarted ? 200 : 80, size_t(buffer->StrideU() * 120));
      memset(buffer->MutableDataV(), restarted ? 80 : 200, size_t(buffer->StrideV() * 120));
      const auto frame = webrtc::VideoFrame::Builder().set_video_frame_buffer(buffer).set_timestamp_us(webrtc::TimeMicros()).build();
      a.impl_->camera->OnFrame(frame); b.impl_->camera->OnFrame(frame);
      const auto aFrame = a.RemoteFrame(), bFrame = b.RemoteFrame();
      if (aConnected && bConnected && !aFrame.isNull() && !bFrame.isNull()) {
        if (!restarted) { restarted = true; a.RestartIce(); }
        else if (offers >= 2 && answers >= 2 && aFrame.pixelColor(0, 0).blue() > aFrame.pixelColor(0, 0).red()
          && bFrame.pixelColor(0, 0).blue() > bFrame.pixelColor(0, 0).red()) { passed = true; loop.quit(); }
      }
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    frames.start(100); timeout.setSingleShot(true); timeout.start(20000);
    a.Offer(); loop.exec();
    if (!passed) {
      QTextStream(stderr) << "FAIL media timeout: connected=" << aConnected << "," << bConnected
        << " received=" << !a.RemoteFrame().isNull() << "," << !b.RemoteFrame().isNull()
        << " signals=" << aSignals << "," << bSignals << '\n';
      return 1;
    }
    QTextStream(stdout) << "{\"ok\":true,\"cycle\":" << cycle << ",\"syntheticVideoBothDirections\":true,\"iceRenegotiated\":true,\"physicalCapture\":false}\n";
  }
  return 0;
}
#else
struct CallEngine::Impl {};
CallEngine::CallEngine(QObject* parent) : QObject(parent) {}
CallEngine::~CallEngine() = default;
bool CallEngine::Available() { return false; }
CallDevices CallEngine::Devices() { return {}; }
int CallEngine::CheckMedia() { return 2; }
bool CallEngine::Start(const CallOptions&) { return false; }
void CallEngine::Offer() {}
void CallEngine::RestartIce() {}
void CallEngine::Receive(const QJsonObject&) {}
void CallEngine::Mute(bool) {}
bool CallEngine::Camera(int) { return false; }
void CallEngine::SetPortrait(bool) {}
int CallEngine::AudioVolume(bool) const { return -1; }
bool CallEngine::SetAudioVolume(bool, int) { return false; }
bool CallEngine::SetSpeakerMuted(bool) { return false; }
QImage CallEngine::LocalFrame() { return {}; }
QImage CallEngine::RemoteFrame() { return {}; }
#endif
