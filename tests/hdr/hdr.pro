TEMPLATE = app
TARGET = tst_clienthdrpeak
QT += testlib gui
CONFIG += console testcase c++17
CONFIG -= app_bundle

SOURCES += \
    $$PWD/tst_clienthdrpeak.cpp \
    $$PWD/../../app/backend/clienthdrpeak.cpp

INCLUDEPATH += $$PWD/../../app
win32: LIBS += dxgi.lib gdi32.lib user32.lib advapi32.lib
