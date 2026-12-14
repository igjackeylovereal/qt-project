#include "client.h"
#include "index.h"
#include "uistyle.h"
#include "callengine.h"

#include <QApplication>
#include <cstdio>
#include <cstring>

#ifdef QT_PROJECT_WITH_WEBRTC
#include "webrtcprobe.h"
#endif

int main(int argc, char* argv[]) {
  if (argc == 2 && std::strcmp(argv[1], "--webrtc-call-check") == 0) {
    QCoreApplication app(argc, argv);
    return CallEngine::CheckMedia();
  }
  if (argc == 2 && std::strcmp(argv[1], "--webrtc-check") == 0) {
#ifdef QT_PROJECT_WITH_WEBRTC
    return RunWebRtcDependencyCheck();
#else
    std::fputs("WebRTC diagnostics require CONFIG+=webrtc and the matching Release SDK.\n", stderr);
    return 2;
#endif
  }
  QApplication a(argc, argv);
  UiStyle::Apply(a);
  Client::GetInstance().show();
  return a.exec();
}
