TEMPLATE = app
TARGET = tst_captureclock
CONFIG += console c11
CONFIG -= app_bundle
QT -= gui core

INCLUDEPATH += $$PWD/../../moonlight-common-c/moonlight-common-c/src
SOURCES += $$PWD/tst_captureclock.c
