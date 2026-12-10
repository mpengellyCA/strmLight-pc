# StrmQt fork: StrmLight's own code. The protocol and scheduling logic is
# QtCore/QtNetwork only, so tests/ builds it without the GUI.
include(core/core.pri)
include(sync/sync.pri)
include(platform/platform.pri)

SOURCES += \
    $$PWD/brand.cpp \
    $$PWD/computerstore.cpp \
    $$PWD/controller.cpp \
    $$PWD/moonlightpairer.cpp

HEADERS += \
    $$PWD/brand.h \
    $$PWD/computerstore.h \
    $$PWD/controller.h \
    $$PWD/moonlightpairer.h

RESOURCES += $$PWD/strmqt.qrc
