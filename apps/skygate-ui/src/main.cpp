#include "app/SkyContextController.hpp"
#include "catalog/CatalogFactory.hpp"
#include "diagnostics/SkyLogging.hpp"
#include "diagnostics/SkyLoggingConfiguration.hpp"
#include "engine/EphemerisDataManifest.hpp"
#include "ephemeris/SkyEphemerisManifestLoader.hpp"
#include "ephemeris/SkyEphemerisSettingsPolicy.hpp"
#include "factory/EphemerisEngineFactory.hpp"
#include "platform/MacDockIcon.hpp"
#include "platform/MacFullScreenMenuPolicy.hpp"
#include "render/SkyViewportItem.hpp"
#include "scene/SkySceneModel.hpp"
#include "settings/SkySettingsStore.hpp"

#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QLoggingCategory>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QSize>
#include <QSysInfo>
#include <QVariantMap>
#include <QWindow>
#include <qqml.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef SKYGATE_APP_VERSION
#define SKYGATE_APP_VERSION "0.0.0"
#endif

#ifndef SKYGATE_GIT_HASH
#define SKYGATE_GIT_HASH "unknown"
#endif

#ifndef SKYGATE_BUILD_DATE_TIME
#define SKYGATE_BUILD_DATE_TIME __DATE__ " " __TIME__
#endif

namespace {

Q_LOGGING_CATEGORY(skygateAppLog, "skygate.app")

bool hasArgument(const int argc, char* argv[], const char* expectedArgument) noexcept
{
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], expectedArgument) == 0) {
            return true;
        }
    }

    return false;
}

void writeVersionOutput(const char* appVersion, const char* gitHash, const char* qtVersion)
{
#if defined(_WIN32)
    const std::string output = std::string("SkyGate ") + appVersion + " (git " + gitHash + ", Qt " + qtVersion + ")\n";
    const auto writeToStdout = [&output]() noexcept {
        const HANDLE stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (stdoutHandle == nullptr || stdoutHandle == INVALID_HANDLE_VALUE) {
            return false;
        }

        DWORD bytesWritten = 0;
        return WriteFile(stdoutHandle, output.data(), static_cast<DWORD>(output.size()), &bytesWritten, nullptr) != 0;
    };

    if (writeToStdout()) {
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        writeToStdout();
        FreeConsole();
    }
#else
    std::printf("SkyGate %s (git %s, Qt %s)\n", appVersion, gitHash, qtVersion);
#endif
}

struct StartupLoggingConfiguration final {
    skygate::ui::SkyLoggingConfiguration configuration;
    bool overrideApplied = false;
    QStringList ignoredLogLevelTexts;
};

struct StartupEphemerisDataConfiguration final {
    std::optional<skygate::ephemeris::EphemerisDataManifest> manifest;
    QString resourceRoot;
    QString manifestPath;
    QString errorText;
};

bool applyOutputText(skygate::ui::SkyLoggingConfiguration& configuration, const QString& outputText)
{
    const std::optional<skygate::ui::SkyLogging::Output> output = skygate::ui::SkyLogging::outputFromText(outputText);
    if (!output.has_value()) {
        return false;
    }

    skygate::ui::SkyLogging::applyOutput(configuration, *output);
    return true;
}

bool applyLevelText(skygate::ui::SkyLoggingConfiguration& configuration, const QString& levelText)
{
    const auto minimumType = skygate::ui::SkyLogging::messageTypeFromLevelText(levelText);
    if (!minimumType.has_value()) {
        return false;
    }

    configuration.terminalMinimumType = *minimumType;
    configuration.fileMinimumType = *minimumType;
    return true;
}

StartupLoggingConfiguration startupLoggingConfiguration(const QStringList& arguments)
{
    StartupLoggingConfiguration startupConfiguration{.configuration = skygate::ui::SkyLogging::defaultConfiguration()};

    const SkySettingsStore startupSettings{};
    const skygate::ui::internal::SkyLoggingSettingsSnapshot persistedLogging = startupSettings.loadLoggingSettings();
    startupConfiguration.configuration.logToTerminal = persistedLogging.logToTerminal;
    startupConfiguration.configuration.logToFile = persistedLogging.logToFile;
    startupConfiguration.configuration.logFilePath = persistedLogging.logFilePath;

    startupConfiguration.overrideApplied =
        applyOutputText(startupConfiguration.configuration, qEnvironmentVariable("SKYGATE_LOG_OUTPUT"));
    const QString envLogFilePath = qEnvironmentVariable("SKYGATE_LOG_FILE");
    if (!envLogFilePath.trimmed().isEmpty()) {
        startupConfiguration.configuration.logFilePath = envLogFilePath.trimmed();
        startupConfiguration.configuration.logToFile = true;
        startupConfiguration.overrideApplied = true;
    }

    const QString envLogLevel = qEnvironmentVariable("SKYGATE_LOG_LEVEL");
    if (!envLogLevel.trimmed().isEmpty()) {
        if (applyLevelText(startupConfiguration.configuration, envLogLevel)) {
            startupConfiguration.overrideApplied = true;
        } else {
            startupConfiguration.ignoredLogLevelTexts.push_back(envLogLevel.trimmed());
        }
    }

    for (int index = 1; index < arguments.size(); ++index) {
        const QString argument = arguments.at(index);
        if (argument == QStringLiteral("--log-to-terminal")) {
            startupConfiguration.configuration.logToTerminal = true;
            startupConfiguration.overrideApplied = true;
        } else if (argument == QStringLiteral("--no-log-to-terminal")) {
            startupConfiguration.configuration.logToTerminal = false;
            startupConfiguration.overrideApplied = true;
        } else if (argument == QStringLiteral("--log-to-file")) {
            startupConfiguration.configuration.logToFile = true;
            startupConfiguration.overrideApplied = true;
        } else if (argument == QStringLiteral("--log-file") && index + 1 < arguments.size()) {
            startupConfiguration.configuration.logFilePath = arguments.at(++index).trimmed();
            startupConfiguration.configuration.logToFile = true;
            startupConfiguration.overrideApplied = true;
        } else if (argument == QStringLiteral("--log-level") && index + 1 < arguments.size()) {
            const QString levelText = arguments.at(++index).trimmed();
            if (applyLevelText(startupConfiguration.configuration, levelText)) {
                startupConfiguration.overrideApplied = true;
            } else {
                startupConfiguration.ignoredLogLevelTexts.push_back(levelText);
            }
        } else if (argument.startsWith(QStringLiteral("--log-level="))) {
            const QString levelText = argument.mid(QStringLiteral("--log-level=").size()).trimmed();
            if (applyLevelText(startupConfiguration.configuration, levelText)) {
                startupConfiguration.overrideApplied = true;
            } else {
                startupConfiguration.ignoredLogLevelTexts.push_back(levelText);
            }
        }
    }

    return startupConfiguration;
}

QStringList ephemerisDataRootCandidates()
{
    QStringList candidates;
    const QString overrideRoot = qEnvironmentVariable("SKYGATE_EPHEMERIS_DATA_ROOT").trimmed();
    if (!overrideRoot.isEmpty()) {
        candidates.push_back(overrideRoot);
    }

    const QString appDir = QCoreApplication::applicationDirPath();
#if defined(Q_OS_MACOS)
    candidates.push_back(QDir::cleanPath(appDir + QStringLiteral("/../Resources/ephemeris")));
#endif
    candidates.push_back(QDir::cleanPath(appDir + QStringLiteral("/ephemeris")));
    candidates.push_back(QStringLiteral(":/ephemeris"));
    return candidates;
}

StartupEphemerisDataConfiguration startupEphemerisDataConfiguration()
{
    StartupEphemerisDataConfiguration configuration;
    for (const QString& root : ephemerisDataRootCandidates()) {
        const QString manifestPath = root + QStringLiteral("/manifest.json");
        skygate::ui::internal::SkyEphemerisManifestLoader::Result loadResult =
            skygate::ui::internal::SkyEphemerisManifestLoader::load(manifestPath, std::nullopt);
        if (loadResult.status == skygate::ui::internal::SkyEphemerisManifestLoader::Status::Missing) {
            continue;
        }
        if (loadResult.status == skygate::ui::internal::SkyEphemerisManifestLoader::Status::OpenFailed) {
            configuration.errorText = QStringLiteral("Unable to open ephemeris manifest: %1").arg(manifestPath);
            continue;
        }
        if (!loadResult.isSuccess()) {
            const QString diagnostic = loadResult.diagnostics.empty()
                                           ? QStringLiteral("unknown parse error")
                                           : QString::fromStdString(loadResult.diagnostics.front());
            configuration.errorText =
                QStringLiteral("Unable to parse ephemeris manifest %1: %2").arg(manifestPath, diagnostic);
            continue;
        }

        configuration.manifest = std::move(loadResult.manifest);
        configuration.resourceRoot = root;
        configuration.manifestPath = manifestPath;
        configuration.errorText.clear();
        return configuration;
    }

    if (configuration.errorText.isEmpty()) {
        configuration.errorText = QStringLiteral("No ephemeris data manifest was found.");
    }
    return configuration;
}

}  // namespace

int main(int argc, char* argv[])
{
    if (hasArgument(argc, argv, "--version")) {
        writeVersionOutput(SKYGATE_APP_VERSION, SKYGATE_GIT_HASH, qVersion());
        return EXIT_SUCCESS;
    }

#if defined(Q_OS_MACOS)
    // AppKit would append its own full screen item to the View menu
    // after launch; suppress it so the QML item stays the only one.
    skygate::ui::MacFullScreenMenuPolicy::suppressAppKitItem();
#endif

    // Prevent stale cached QML artifacts from surfacing outdated warnings at launch.
#if !defined(NDEBUG)
    qputenv("QML_DISABLE_DISK_CACHE", "1");
#endif
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
#if defined(Q_OS_WIN)
    // DirectWrite only offers subpixel ClearType in Qt, and its fringes read
    // as blur on a dark UI. FreeType rasterizes grayscale antialiasing with
    // full hinting, which keeps glyph edges clean. Respect an explicit
    // platform override from the environment.
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "windows:fontengine=freetype");
    }
#endif

    QGuiApplication app(argc, argv);
#if defined(Q_OS_WIN)
    // Avenir Next and Menlo ship only with macOS. Map every hardcoded QML
    // family to the Windows UI faces so no text falls back to a substitute.
    QFont::insertSubstitution(QStringLiteral("Sans Serif"), QStringLiteral("Segoe UI"));
    QFont::insertSubstitution(QStringLiteral("Avenir Next"), QStringLiteral("Segoe UI"));
    QFont::insertSubstitution(QStringLiteral("Monospace"), QStringLiteral("Consolas"));
    QFont::insertSubstitution(QStringLiteral("Menlo"), QStringLiteral("Consolas"));
    app.setFont(QFont(QStringLiteral("Segoe UI")));
    // Native text rendering rasterizes at the exact draw size with the
    // FreeType engine selected above.
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
#else
    QFont::insertSubstitution(QStringLiteral("Sans Serif"), QStringLiteral("Avenir Next"));
    QFont::insertSubstitution(QStringLiteral("Monospace"), QStringLiteral("Menlo"));
    app.setFont(QFont(QStringLiteral("Avenir Next")));
#endif
    QCoreApplication::setOrganizationName("Skygate");
    QCoreApplication::setOrganizationDomain("skygate.app");
    QCoreApplication::setApplicationName("SkyGate");
    QCoreApplication::setApplicationVersion(QStringLiteral(SKYGATE_APP_VERSION));
    const StartupLoggingConfiguration startupLogging = startupLoggingConfiguration(app.arguments());
    const skygate::ui::SkyLoggingConfiguration loggingConfiguration = startupLogging.configuration;
    skygate::ui::SkyLogging::install(loggingConfiguration);

    QIcon appIcon;
    appIcon.addFile(QStringLiteral(":/icons/app-icon-16.png"), QSize(16, 16));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-32.png"), QSize(32, 32));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-64.png"), QSize(64, 64));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-128.png"), QSize(128, 128));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-256.png"), QSize(256, 256));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-512.png"), QSize(512, 512));
    appIcon.addFile(QStringLiteral(":/icons/app-icon-1024.png"), QSize(1024, 1024));
#if defined(Q_OS_MACOS)
    const QString bundleIconPath =
        QCoreApplication::applicationDirPath() + QStringLiteral("/../Resources/Skygate.icns");
    if (QFileInfo::exists(bundleIconPath)) {
        appIcon.addFile(bundleIconPath);
    }
#endif
    QGuiApplication::setWindowIcon(appIcon);
#if defined(Q_OS_MACOS)
    if (QFileInfo::exists(bundleIconPath)) {
        skygate::ui::MacDockIcon::setIcon(bundleIconPath);
    }
#endif

    std::unique_ptr<skygate::ephemeris::IStarCatalog> starCatalog =
        skygate::ephemeris::CatalogFactory::createBundledStarCatalog();
    std::unique_ptr<skygate::ephemeris::IEphemerisEngine> ephemerisEngine =
        std::move(skygate::ephemeris::EphemerisEngineFactory::create(*starCatalog).engine);
    StartupEphemerisDataConfiguration ephemerisDataConfiguration = startupEphemerisDataConfiguration();
    if (ephemerisDataConfiguration.manifest.has_value()) {
        qCInfo(skygateAppLog).noquote() << "Loaded ephemeris data manifest" << ephemerisDataConfiguration.manifestPath;
    } else {
        qCWarning(skygateAppLog).noquote() << ephemerisDataConfiguration.errorText;
    }

    SkyContextController::InitializationOptions controllerOptions;
    if (ephemerisDataConfiguration.manifest.has_value()) {
        controllerOptions.ephemerisFactoryInputs.datasetManifest = &ephemerisDataConfiguration.manifest->dataSetInfo;
        controllerOptions.ephemerisFactoryInputs.dataManifest = &*ephemerisDataConfiguration.manifest;
        controllerOptions.ephemerisFactoryInputs.updateResourceRoot = ephemerisDataConfiguration.resourceRoot;
        controllerOptions.ephemerisFactoryInputs.writableCacheRoot =
            skygate::ui::internal::SkyEphemerisSettingsPolicy::defaultWritableCacheRoot();
    }
    SkyContextController skyContextController(
        std::move(starCatalog), std::move(ephemerisEngine), controllerOptions, nullptr
    );
    skyContextController.setLogToTerminal(loggingConfiguration.logToTerminal);
    skyContextController.setLogToFile(loggingConfiguration.logToFile);
    skyContextController.setLogFilePath(loggingConfiguration.logFilePath);
    qCInfo(skygateAppLog).noquote()
        << QStringLiteral("SkyGate started: version=%1 qt=%2 os=%3 %4 overrides=%5")
               .arg(
                   QCoreApplication::applicationVersion(),
                   QString::fromLatin1(qVersion()),
                   QSysInfo::prettyProductName(),
                   skygate::ui::SkyLogging::configurationSummary(skygate::ui::SkyLogging::configuration()),
                   startupLogging.overrideApplied ? QStringLiteral("yes") : QStringLiteral("no")
               );
    for (const QString& ignoredLogLevelText : startupLogging.ignoredLogLevelTexts) {
        qCWarning(skygateAppLog).noquote() << "Ignoring invalid log level" << ignoredLogLevelText;
    }
    SkySceneModel skySceneModel;
    skySceneModel.setSkyContextController(&skyContextController);
    SkySettingsStore settingsStore;
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&skyContextController] {
        qCInfo(skygateAppLog) << "SkyGate shutting down";
        skyContextController.saveSettings();
    });

    qmlRegisterType<SkyViewportItem>("com.skygate.app", 1, 0, "SkyViewportItem");

    QQmlApplicationEngine engine;
    const QSize initialMainWindowSize = settingsStore.loadMainWindowSize();
    engine.setInitialProperties(
        QVariantMap{
            {QStringLiteral("width"), initialMainWindowSize.width()},
            {QStringLiteral("height"), initialMainWindowSize.height()}
        }
    );
    engine.rootContext()->setContextProperty("skyContext", &skyContextController);
    engine.rootContext()->setContextProperty("skyScene", &skySceneModel);
    engine.rootContext()->setContextProperty("skygateBuildDateTime", QStringLiteral(SKYGATE_BUILD_DATE_TIME));
    engine.rootContext()->setContextProperty("skygateGitHash", QStringLiteral(SKYGATE_GIT_HASH));
    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreationFailed,
        &app,
        [] { QCoreApplication::exit(EXIT_FAILURE); },
        Qt::QueuedConnection
    );

    engine.loadFromModule("com.skygate.app", "Main");
    for (QObject* rootObject : engine.rootObjects()) {
        if (QWindow* rootWindow = qobject_cast<QWindow*>(rootObject)) {
            rootWindow->setIcon(appIcon);
            QObject::connect(&app, &QGuiApplication::lastWindowClosed, rootWindow, [rootWindow, &settingsStore] {
                (void)settingsStore.saveMainWindowSize(rootWindow->size());
            });
        }
    }
    return app.exec();
}
