QT += core network concurrent widgets sql
CONFIG += console c++11
CONFIG -= app_bundle
TEMPLATE = app
TARGET = fastupload_wire
INCLUDEPATH += ../Server ../Client
SOURCES += fastupload_wire.cpp ../Client/uploader.cpp ../Server/mytcpsocket.cpp \
    ../Server/fastupload.cpp ../Server/protocol.cpp ../Server/msghandler.cpp \
    ../Server/operatedb.cpp ../Server/mytcpserver.cpp ../Server/server.cpp ../Server/clienttask.cpp
HEADERS += ../Client/uploader.h ../Server/mytcpsocket.h ../Server/operatedb.h \
    ../Server/mytcpserver.h ../Server/server.h ../Server/clienttask.h

SOURCES += ../Server/uploadcheckpoint.cpp

SOURCES += ../Server/callrouter.cpp
