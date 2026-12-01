QT += core gui qml quick quickcontrols2 network
CONFIG += c++20
TARGET = screens
TEMPLATE = app

INCLUDEPATH += ../../src

HEADERS += ../../src/backend.h ../../src/curves.h ../../src/gamepads.h ../../src/lightbar.h ../../src/session.h \
           ../../src/coach.h ../../src/history.h ../../src/overlay.h ../../src/remapper.h ../../src/theme.h \
           ../../src/translator.h ../../src/windowlock.h ../../src/clipboard.h
SOURCES += screens.cpp ../../src/backend.cpp ../../src/curves.cpp ../../src/gamepads.cpp ../../src/lightbar.cpp \
           ../../src/session.cpp ../../src/coach.cpp ../../src/history.cpp ../../src/overlay.cpp ../../src/remapper.cpp \
           ../../src/remapper_linux.cpp ../../src/backend_linux.cpp ../../src/theme.cpp ../../src/translator.cpp \
           ../../src/windowlock.cpp
RESOURCES += ../../src/resources.qrc
