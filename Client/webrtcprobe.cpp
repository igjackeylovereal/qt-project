// Keep SDK/STL settings local to this translation unit, before any STL headers.
#include "qt_project_webrtc_build_config.h"
#include "webrtcprobe.h"

#include "api/audio/create_audio_device_module.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_peerconnection_factory.h"
#include "api/environment/environment_factory.h"
#include "api/video_codecs/builtin_video_decoder_factory.h"
#include "api/video_codecs/builtin_video_encoder_factory.h"
#include "modules/video_capture/video_capture_factory.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"

#include <objbase.h>
#include <iostream>
#include <memory>
#include <string_view>

static_assert(std::string_view(QT_PROJECT_WEBRTC_COMMIT) ==
              "2ee3d0ca17c93bc2e8519efb6cb27625cf3efefd",
              "The native SDK must match the pinned WebRTC revision.");
static_assert(_ITERATOR_DEBUG_LEVEL == 0, "Release STL settings are required.");

namespace {
class ComApartment {
 public:
  ComApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
  ~ComApartment() { if (SUCCEEDED(result_)) CoUninitialize(); }
  bool ok() const { return SUCCEEDED(result_); }
 private:
  HRESULT result_;
};

class ProbeObserver final : public webrtc::PeerConnectionObserver {
 public:
  void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState) override {}
  void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface>) override {}
  void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState) override {}
  void OnIceCandidate(const webrtc::IceCandidate*) override {}
};

struct ProbeSession {
  webrtc::Environment environment = webrtc::CreateEnvironment();
  std::unique_ptr<webrtc::Thread> network = webrtc::Thread::CreateWithSocketServer();
  std::unique_ptr<webrtc::Thread> worker = webrtc::Thread::Create();
  std::unique_ptr<webrtc::Thread> signaling = webrtc::Thread::Create();
  std::unique_ptr<ComApartment> worker_com;
  webrtc::scoped_refptr<webrtc::AudioDeviceModule> audio;
  ProbeObserver observer;
  webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory;
  webrtc::scoped_refptr<webrtc::PeerConnectionInterface> connection;
  bool network_started = false;
  bool worker_started = false;
  bool signaling_started = false;

  ~ProbeSession() { Close(); }

  bool Start() {
    if (!network || !worker || !signaling) return false;
    network_started = network->Start();
    worker_started = worker->Start();
    signaling_started = signaling->Start();
    return network_started && worker_started && signaling_started;
  }

  bool Close() {
    if (connection) { connection->Close(); connection = nullptr; }
    factory = nullptr;
    bool terminated = true;
    if (worker_started) {
      terminated = worker->BlockingCall([this] {
        bool ok = !audio || audio->Terminate() == 0;
        audio = nullptr;
        worker_com.reset();
        return ok;
      });
    }
    if (signaling_started) { signaling->Stop(); signaling_started = false; }
    if (worker_started) { worker->Stop(); worker_started = false; }
    if (network_started) { network->Stop(); network_started = false; }
    return terminated;
  }
};

bool Fail(const char* stage) {
  std::cerr << "{\"ok\":false,\"stage\":\"" << stage << "\"}\n";
  return false;
}

bool CheckCycle(int cycle) {
  ProbeSession session;
  if (!session.Start()) return Fail("threads");
  const bool audio_ready = session.worker->BlockingCall([&] {
    session.worker_com = std::make_unique<ComApartment>();
    if (!session.worker_com->ok()) return false;
    session.audio = webrtc::CreateAudioDeviceModule(
        session.environment, webrtc::AudioDeviceModule::kWindowsCoreAudio);
    return session.audio && session.audio->Init() == 0;
  });
  if (!audio_ready) return Fail("audio_initialization");

  int microphones = 0, speakers = 0;
  const bool audio_enumerated = session.worker->BlockingCall([&] {
    microphones = session.audio->RecordingDevices();
    speakers = session.audio->PlayoutDevices();
    if (microphones < 0 || speakers < 0 || microphones > 256 || speakers > 256) return false;
    char name[webrtc::kAdmMaxDeviceNameSize] = {};
    char guid[webrtc::kAdmMaxGuidSize] = {};
    for (int i = 0; i < microphones; ++i) {
      if (session.audio->RecordingDeviceName(static_cast<uint16_t>(i), name, guid) != 0) return false;
    }
    for (int i = 0; i < speakers; ++i) {
      if (session.audio->PlayoutDeviceName(static_cast<uint16_t>(i), name, guid) != 0) return false;
    }
    return true;
  });
  if (!audio_enumerated) return Fail("audio_enumeration");

  int cameras = -1;
  {
    std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> info(
        webrtc::VideoCaptureFactory::CreateDeviceInfo());
    const uint32_t count = info ? info->NumberOfDevices() : 257;
    if (info && count <= 256) {
      cameras = static_cast<int>(count);
      for (int i = 0; i < cameras; ++i) {
        char name[512] = {}, id[1024] = {};
        if (info->GetDeviceName(static_cast<uint32_t>(i), name, sizeof(name), id, sizeof(id)) != 0) {
          cameras = -1;
          break;
        }
      }
    }
  }

  session.factory = webrtc::CreatePeerConnectionFactory(
      session.network.get(), session.worker.get(), session.signaling.get(), session.audio,
      webrtc::CreateBuiltinAudioEncoderFactory(), webrtc::CreateBuiltinAudioDecoderFactory(),
      webrtc::CreateBuiltinVideoEncoderFactory(), webrtc::CreateBuiltinVideoDecoderFactory(),
      nullptr, nullptr);
  if (!session.factory) return Fail("factory");
  webrtc::PeerConnectionInterface::RTCConfiguration configuration;
  webrtc::PeerConnectionDependencies dependencies(&session.observer);
  auto result = session.factory->CreatePeerConnectionOrError(configuration, std::move(dependencies));
  if (!result.ok()) return Fail("peer_connection");
  session.connection = result.MoveValue();
  if (!session.Close()) return Fail("cleanup");
  // Report counts only; never capture media or log personal device names/IDs.
  std::cout << "{\"ok\":true,\"cycle\":" << cycle
            << ",\"microphones\":" << microphones << ",\"speakers\":" << speakers
            << ",\"cameras\":" << cameras << "}" << std::endl;
  return true;
}
}  // namespace

int RunWebRtcDependencyCheck() {
  webrtc::AutoThread current_thread;
  ComApartment com;
  if (!com.ok()) { Fail("com_initialization"); return 1; }
  if (!webrtc::InitializeSSL()) { Fail("ssl_initialization"); return 1; }
  bool ok = true;
  for (int cycle = 1; cycle <= 3 && ok; ++cycle) ok = CheckCycle(cycle);
  webrtc::CleanupSSL();
  return ok ? 0 : 1;
}
