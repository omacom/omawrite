#include <QFont>
#include <QFontDatabase>
#include <QApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QSGRendererInterface>
#include <QUrl>
#include <QWindow>
#include <QFile>

#include <cmath>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#if defined(Q_OS_LINUX)
#include <cstdlib>
#include <unistd.h>
#endif

#include "backend.h"
#include "cli.h"
#include "portalfilepicker.h"
#include "rendererpolicy.h"
#include "systemtheme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    // Answered before the application exists, so it needs no display.
    if (const std::optional<int> exitCode = Cli::handleArguments(argc, argv))
        return *exitCode;

#if defined(__GLIBC__)
    // Keep large temporary document buffers (file load, word count, recovery,
    // search) on direct mmap/munmap rather than letting glibc's dynamic
    // threshold trap freed multi-megabyte buffers inside the main heap arena.
    mallopt(M_MMAP_THRESHOLD, 256 * 1024);
#endif

    const RendererPolicy::Environment renderEnv{
        qgetenv("__GLX_VENDOR_LIBRARY_NAME"),
        qgetenv("WAYLAND_DISPLAY"),
        qgetenv("QT_QPA_PLATFORM"),
        RendererPolicy::platformArgument(argc, argv),
        qgetenv("QT_QUICK_BACKEND"),
        qgetenv("QSG_RHI_BACKEND"),
        qEnvironmentVariableIsSet("OMAWRITE_GLX_CLEANED"),
    };

#if defined(Q_OS_LINUX)
    // On Wayland, Qt uses EGL rather than GLX, but __GLX_VENDOR_LIBRARY_NAME
    // triggers libGLX's ELF constructor to preload ~40 MB of GPU driver
    // libraries before main(). Re-exec once without it.
    if (RendererPolicy::shouldCleanGlxVendor(renderEnv)) {
        unsetenv("__GLX_VENDOR_LIBRARY_NAME");
        setenv("OMAWRITE_GLX_CLEANED", "1", 1);
        execv("/proc/self/exe", argv);
    }
#endif

    QApplication app(argc, argv);

    QList<RendererPolicy::Display> displays;
    const QList<QScreen *> screens = app.screens();
    displays.reserve(screens.size());
    for (const QScreen *screen : screens) {
        if (!screen)
            continue;
        const qreal dpr = screen->devicePixelRatio();
        displays.append({
            screen->refreshRate(),
            qRound(screen->size().width() * dpr),
            qRound(screen->size().height() * dpr),
            dpr,
        });
    }
    if (RendererPolicy::shouldUseSoftwareRenderer(
            renderEnv, RendererPolicy::systemTotalMemoryBytes(), displays)) {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    }
    app.setApplicationName(QStringLiteral("omawrite"));
    app.setDesktopFileName(QStringLiteral("omawrite"));
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral("omawrite")));

    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/IBMPlexMono-Regular.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/IBMPlexMono-Italic.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/IBMPlexMono-Bold.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/IBMPlexMono-BoldItalic.ttf"));
    app.setOrganizationName(QStringLiteral("Omacom"));
    app.setOrganizationDomain(QStringLiteral("omacom.io"));

    QQuickStyle::setStyle(QStringLiteral("Material"));

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Backend backend(&app);
    PortalFilePicker filePicker(&app);
    SystemTheme systemTheme(&app);
    backend.setDarkMode(systemTheme.darkMode());
    QObject::connect(&systemTheme, &SystemTheme::darkModeChanged, &backend,
                     &Backend::setDarkMode);

    // Carry the text scale into the default font, so the chrome that inherits
    // it (dialog titles, buttons) grows along with the writing area.
    const QFont interfaceFont(QStringLiteral("IBM Plex Mono"));
    const qreal basePointSize = interfaceFont.pointSizeF() > 0
        ? interfaceFont.pointSizeF()
        : app.font().pointSizeF();
    const int basePixelSize = interfaceFont.pixelSize() > 0
        ? interfaceFont.pixelSize()
        : app.font().pixelSize();
    const auto applyInterfaceFont = [&app, interfaceFont, basePointSize, basePixelSize](qreal textScale) {
        QFont scaled = interfaceFont;
        if (basePointSize > 0)
            scaled.setPointSizeF(basePointSize * textScale);
        else if (basePixelSize > 0)
            scaled.setPixelSize(qMax(1, qRound(basePixelSize * textScale)));
        else
            scaled.setPointSizeF(10.0 * textScale);
        app.setFont(scaled);
    };

    // The desktop sets the baseline; the backend folds the user's own text
    // size into it and reports the total.
    backend.setDesktopTextScale(systemTheme.textScale());
    applyInterfaceFont(backend.textScale());
    QObject::connect(&systemTheme, &SystemTheme::textScaleChanged, &backend,
                     &Backend::setDesktopTextScale);
    QObject::connect(&backend, &Backend::textScaleChanged, &app,
                     [&backend, applyInterfaceFont]() {
        applyInterfaceFont(backend.textScale());
    });

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                     [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings)
            qWarning().noquote() << warning.toString();
    });
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::retranslate);
    engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
    engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
    engine.rootContext()->setContextProperty(QStringLiteral("filePicker"), &filePicker);

    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        qCritical() << "Could not load the Omawrite interface; resource available:"
                    << QFile::exists(QStringLiteral(":/Main.qml"));
        return -1;
    }

    backend.setParentWindow(qobject_cast<QWindow *>(engine.rootObjects().constFirst()));

    const QStringList args = app.arguments();
    if (args.size() > 1)
        backend.openOrStartFile(QUrl::fromLocalFile(args.at(1)));

    return app.exec();
}
