TEMPLATE = app
TARGET = tst_fsr
QT -= gui
CONFIG += console c++17
FSR_DIR = $$PWD/../../app/streaming/video/ffmpeg-renderers/fsr
SOURCES += $$PWD/tst_fsr.cpp $$FSR_DIR/d3d11repair.cpp
RESOURCES += $$FSR_DIR/repair.qrc
LIBS += -ld3d11 -ld3dcompiler
