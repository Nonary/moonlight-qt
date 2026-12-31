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
    HDR_ARCH = $$QT_ARCH
    contains(QT_ARCH, x86_64): HDR_ARCH = x64
    INCLUDEPATH += $$PWD/../../libs/windows/include/$$HDR_ARCH $$PWD/../../libs/windows/include/$$HDR_ARCH/SDL2
    LIBS += -L$$PWD/../../libs/windows/lib/$$HDR_ARCH -lSDL2 dxgi.lib user32.lib
    DEFINES += SDL_MAIN_HANDLED
} else:linux {
    CONFIG += link_pkgconfig
    PKGCONFIG += sdl2
}
