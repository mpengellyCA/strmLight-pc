#include "brand.h"
#include "controller.h"

#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QUrl>

namespace Brand {

void loadFonts(QGuiApplication& app)
{
    static const char* const kFonts[] = {
        ":/strmqt/res/fonts/Archivo-SemiBold.ttf",
        ":/strmqt/res/fonts/Archivo-Bold.ttf",
        ":/strmqt/res/fonts/PublicSans-Regular.ttf",
        ":/strmqt/res/fonts/PublicSans-Medium.ttf",
        ":/strmqt/res/fonts/PublicSans-SemiBold.ttf",
        ":/strmqt/res/fonts/PublicSans-Bold.ttf",
        ":/strmqt/res/fonts/IBMPlexMono-Regular.ttf",
        ":/strmqt/res/fonts/IBMPlexMono-Medium.ttf",
        ":/strmqt/res/fonts/IBMPlexMono-SemiBold.ttf",
    };
    for (const char* path : kFonts) {
        QFontDatabase::addApplicationFont(QString::fromLatin1(path));
    }

    QFont body(QStringLiteral("Public Sans"));
    body.setPointSize(app.font().pointSize() > 0 ? app.font().pointSize() : 10);
    app.setFont(body);
}

void applyMaterialTheme()
{
    // The fork's look is not a default the user is meant to override, as
    // upstream's accent was: StrmLight is meant to look like StrmQt.
    qputenv("QT_QUICK_CONTROLS_MATERIAL_THEME", "Dark");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_ACCENT", "#F0A02A");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_PRIMARY", "#141210");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_BACKGROUND", "#0C0B0A");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_FOREGROUND", "#F5F1EA");
    if (!qEnvironmentVariableIsSet("QT_QUICK_CONTROLS_MATERIAL_VARIANT")) {
        qputenv("QT_QUICK_CONTROLS_MATERIAL_VARIANT", "Dense");
    }
}

void registerQml()
{
    qmlRegisterSingletonType(QUrl(QStringLiteral("qrc:/strmqt/qml/Brand.qml")),
                             "StrmQt", 1, 0, "Brand");
    qmlRegisterSingletonType<StrmLightController>("StrmQt", 1, 0, "StrmLight",
                                                  [](QQmlEngine*, QJSEngine*) -> QObject* {
                                                      return new StrmLightController();
                                                  });
}

}
