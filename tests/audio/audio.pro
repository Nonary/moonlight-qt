QT -= gui
TEMPLATE = app
TARGET = tst_sdlaud
CONFIG += console c++17
CONFIG -= app_bundle
INCLUDEPATH += support ../../app/streaming/audio/renderers
SOURCES += tst_sdlaud.cpp ../../app/streaming/audio/renderers/sdlaud.cpp
