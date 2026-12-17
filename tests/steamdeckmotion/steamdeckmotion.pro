QT -= gui core
TEMPLATE = app
TARGET = tst_steamdeckmotion
CONFIG += console c++17
CONFIG -= app_bundle
INCLUDEPATH += ../../app
unix:!macx: LIBS += -pthread
SOURCES += tst_steamdeckmotion.cpp \
    ../../app/streaming/input/steamdeck/steamdeckmotion.cpp
HEADERS += ../../app/streaming/input/steamdeck/steamdeckmotion.h
