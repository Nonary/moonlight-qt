TEMPLATE = app
TARGET = tst_clienthdrpeak
QT += testlib gui
CONFIG += console testcase c++17
CONFIG -= app_bundle

SOURCES += \
    $$PWD/tst_clienthdrpeak.cpp \
    $$PWD/../../app/backend/clienthdrpeak.cpp

INCLUDEPATH += $$PWD/../../app
win32 {
    include(../windows-libs.pri)
    INCLUDEPATH += $$WINDOWS_TEST_INCLUDE/SDL2
    LIBS += -lSDL2 dxgi.lib user32.lib
    DEFINES += SDL_MAIN_HANDLED
} else:linux {
    CONFIG += link_pkgconfig
    PKGCONFIG += sdl2
}
