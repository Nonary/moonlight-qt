# Match the prebuilt library directories used by app/app.pro.
WINDOWS_TEST_ARCH = $$QT_ARCH
equals(QT_ARCH, x86_64): WINDOWS_TEST_ARCH = x64
WINDOWS_TEST_INCLUDE = $$PWD/../libs/windows/include/$$WINDOWS_TEST_ARCH
INCLUDEPATH += $$WINDOWS_TEST_INCLUDE
LIBS += -L$$PWD/../libs/windows/lib/$$WINDOWS_TEST_ARCH
