!win32-msvc*: error("WebRTC currently requires the Windows MSVC Kit.")
!equals(QT_MAJOR_VERSION, 6): error("WebRTC currently requires Qt 6.")
!equals(QT_ARCH, x86_64): error("WebRTC currently requires x64.")
# qmake otherwise evaluates an additional Debug pass even for Release builds.
CONFIG -= debug_and_release debug_and_release_target
CONFIG(debug, debug|release): error("Use Release with the /MD WebRTC package.")

isEmpty(WEBRTC_PACKAGE): WEBRTC_PACKAGE = $$(WEBRTC_PACKAGE)
isEmpty(WEBRTC_PACKAGE): WEBRTC_PACKAGE = D:/webrtc-m144/package
!exists($$WEBRTC_PACKAGE/webrtc-release.pri): error("WebRTC SDK not found at $$WEBRTC_PACKAGE. Prepare the SDK, set WEBRTC_PACKAGE, or use CONFIG+=no_webrtc.")
!exists($$WEBRTC_PACKAGE/qt_project_webrtc_build_config.h): error("The matching WebRTC build header is missing.")

include($$WEBRTC_PACKAGE/webrtc-release.pri)
LIBS += ws2_32.lib
INCLUDEPATH += $$WEBRTC_PACKAGE
CONFIG -= c++11 c++14 c++17
CONFIG += c++20
DEFINES += QT_PROJECT_WITH_WEBRTC
SOURCES += $$PWD/webrtcprobe.cpp
HEADERS += $$PWD/webrtcprobe.h
