QT += core concurrent
QT -= gui
CONFIG += console c++11
CONFIG -= app_bundle
TEMPLATE = app
TARGET = fastupload_test
SOURCES += fastupload_test.cpp ../Server/fastupload.cpp
HEADERS += ../Server/fastupload.h
INCLUDEPATH += ../Server

SOURCES += ../Server/uploadcheckpoint.cpp
