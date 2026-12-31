TEMPLATE = app
TARGET = tst_serverinfo
QT += network testlib
CONFIG += console testcase c++17
INCLUDEPATH += $$PWD/../../app $$PWD/../../moonlight-common-c/moonlight-common-c/src

# Link the actual host merge and snapshot code without the network client.
QMAKE_CXXFLAGS += -ffunction-sections -fdata-sections
QMAKE_LFLAGS += -Wl,--gc-sections
SOURCES += tst_serverinfo.cpp \
           ../../app/backend/nvcomputer.cpp \
           ../../app/backend/nvaddress.cpp \
           ../../app/backend/nvapp.cpp
