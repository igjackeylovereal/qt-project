QT += core
QT -= gui
CONFIG += console c++11
CONFIG -= app_bundle
TEMPLATE = app
TARGET = callrouter_test
SOURCES += callrouter_test.cpp ../Server/callrouter.cpp
HEADERS += ../Server/callrouter.h
