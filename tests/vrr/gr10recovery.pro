QT += core testlib
QT -= gui
CONFIG += console c++17 testcase
TEMPLATE = app
TARGET = tst_gr10recovery
SOURCES += tst_gr10recovery.cpp ../../app/streaming/gr10recovery.cpp
HEADERS += ../../app/streaming/gr10recovery.h
