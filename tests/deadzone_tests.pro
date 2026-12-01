QT += core gui quick quickcontrols2 testlib network
CONFIG += c++20 testcase
TARGET = deadzone_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/backend.h ../src/curves.h ../src/gamepads.h ../src/lightbar.h ../src/session.h ../src/coach.h ../src/history.h ../src/overlay.h ../src/remapper.h ../src/theme.h ../src/translator.h ../src/windowlock.h
SOURCES += deadzone_tests.cpp ../src/backend.cpp ../src/curves.cpp ../src/gamepads.cpp ../src/lightbar.cpp ../src/session.cpp ../src/coach.cpp ../src/history.cpp ../src/overlay.cpp ../src/remapper.cpp ../src/remapper_linux.cpp ../src/backend_linux.cpp \
           ../src/theme.cpp ../src/translator.cpp ../src/windowlock.cpp
