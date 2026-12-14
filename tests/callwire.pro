QT += core network concurrent widgets sql
CONFIG += console c++11
CONFIG -= app_bundle
TEMPLATE = app
TARGET = callwire
INCLUDEPATH += ../Server
SOURCES += callwire.cpp ../Server/mytcpsocket.cpp ../Server/fastupload.cpp \
    ../Server/protocol.cpp ../Server/msghandler.cpp ../Server/operatedb.cpp \
    ../Server/mytcpserver.cpp ../Server/server.cpp ../Server/clienttask.cpp \
    ../Server/uploadcheckpoint.cpp ../Server/callrouter.cpp
HEADERS += ../Server/mytcpsocket.h ../Server/operatedb.h \
    ../Server/mytcpserver.h ../Server/server.h ../Server/clienttask.h
