TEMPLATE = app
TARGET = deckbench
QT -= gui
CONFIG += console c++17 link_pkgconfig
isEmpty(MOONLIGHT_ROOT): error(Set MOONLIGHT_ROOT to the Moonlight source directory)
isEmpty(MOONLIGHT_BUILD): error(Set MOONLIGHT_BUILD to the matching compiled Moonlight build directory)
P = $$MOONLIGHT_ROOT/app/streaming/video/pyrowave
R = $$MOONLIGHT_ROOT/app/streaming/video/ffmpeg-renderers
INCLUDEPATH += $$P $$R $$MOONLIGHT_ROOT/pyrowave/pyrowave $$MOONLIGHT_ROOT/moonlight-common-c/moonlight-common-c/src
PKGCONFIG += sdl2 libavcodec libavutil libplacebo
include($$MOONLIGHT_ROOT/pyrowave/compression/compression.pri)
SOURCES += $$PWD/bench.cpp $$P/pyrowavedecoder.cpp $$P/pyrowaveplacebo.cpp $$P/pyrowaveframing.cpp $$R/plvk_c.c $$R/vulkantiming.cpp
SOURCES += $$R/fsr/vulkanrepair.cpp
RESOURCES += $$R/fsr/vulkan.qrc
codec = $$MOONLIGHT_BUILD/pyrowave/libpyrowave.a
common = $$MOONLIGHT_BUILD/moonlight-common-c/libmoonlight-common-c.a
PRE_TARGETDEPS += $$codec $$common
LIBS += $$codec $$common -lcrypto -lssl
