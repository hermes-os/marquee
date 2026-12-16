#include <csignal>
#include <cstdio>
#include <cstdlib>

#include <QtGlobal>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTextStream>

#include "app/AppPaths.hpp"
#include "server/MediaServer.hpp"
#include "settings/SettingsStore.hpp"

namespace
{
#ifdef Q_OS_UNIX
int gSignalPipe[2]{-1, -1};

void onSignal(int)
{
    const char byte = 1;
    // write() is async-signal-safe; the event loop does the rest.
    [[maybe_unused]] const auto written = ::write(gSignalPipe[1], &byte, 1);
}
#else
// Windows runs a console control handler on a thread of its own, where
// queueing a call into the event loop is safe.
void onSignal(int)
{
    QMetaObject::invokeMethod(QCoreApplication::instance(), &QCoreApplication::quit,
                              Qt::QueuedConnection);
}
#endif

void printLine(const QString &line)
{
    QTextStream out(stdout);
    out << line << Qt::endl;
}
} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("HermesOS"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("hermes.local"));
    QCoreApplication::setApplicationName(QStringLiteral("Marquee"));
    QCoreApplication::setApplicationVersion(QStringLiteral(MARQUEE_VERSION));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "Marquee media server: serves the library over /api/v1 and the Marquee web app."));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption listenOption(QStringLiteral("listen"),
                                          QStringLiteral("Address to listen on (default: all)."),
                                          QStringLiteral("address"), QStringLiteral("0.0.0.0"));
    const QCommandLineOption portOption(QStringLiteral("port"), QStringLiteral("Port (default 8420)."),
                                        QStringLiteral("port"), QStringLiteral("8420"));
    const QCommandLineOption libraryOption(QStringLiteral("library"),
                                           QStringLiteral("Serve this Movies folder (repeatable). "
                                                          "Without any, the desktop app's folders are served."),
                                           QStringLiteral("path"));
    const QCommandLineOption tvOption(QStringLiteral("tv-library"),
                                      QStringLiteral("Serve this TV Shows folder (repeatable)."),
                                      QStringLiteral("path"));
    const QCommandLineOption nameOption(QStringLiteral("name"), QStringLiteral("Server name shown to clients."),
                                        QStringLiteral("name"));
    const QCommandLineOption webOption(QStringLiteral("web-root"),
                                       QStringLiteral("Serve the web app from this folder instead of the built-in copy."),
                                       QStringLiteral("path"));
    const QCommandLineOption dataOption(QStringLiteral("data-root"),
                                        QStringLiteral("Keep the catalog, profiles and devices under this folder."),
                                        QStringLiteral("path"));
    const QCommandLineOption ffmpegOption(QStringLiteral("ffmpeg"),
                                          QStringLiteral("ffmpeg program, or \"none\" to turn HLS off."),
                                          QStringLiteral("path"));
    const QCommandLineOption ffprobeOption(QStringLiteral("ffprobe"), QStringLiteral("ffprobe program, or \"none\"."),
                                           QStringLiteral("path"));
    const QCommandLineOption rescanOption(QStringLiteral("rescan-minutes"),
                                          QStringLiteral("Scan the library again every N minutes (0: never)."),
                                          QStringLiteral("minutes"), QStringLiteral("15"));
    const QCommandLineOption hlsIdleOption(QStringLiteral("hls-idle-seconds"),
                                           QStringLiteral("Stop an HLS encoder this long after its last request."),
                                           QStringLiteral("seconds"), QStringLiteral("45"));
    const QCommandLineOption listOption(QStringLiteral("list-devices"), QStringLiteral("List paired devices and exit."));
    const QCommandLineOption revokeOption(QStringLiteral("revoke"), QStringLiteral("Unpair a device and exit."),
                                          QStringLiteral("device-id"));
    const QCommandLineOption testModeOption(QStringLiteral("test-mode"),
                                            QStringLiteral("Use Qt test paths instead of user data paths."));
    for (const auto &option : {listenOption, portOption, libraryOption, tvOption, nameOption, webOption,
                               dataOption, ffmpegOption, ffprobeOption, rescanOption, hlsIdleOption,
                               listOption, revokeOption, testModeOption}) {
        parser.addOption(option);
    }
    parser.process(app);

    if (parser.isSet(testModeOption)) {
        QStandardPaths::setTestModeEnabled(true);
    }
    if (parser.isSet(dataOption)) {
        AppPaths::setRuntimeRoot(QDir(parser.value(dataOption)).absolutePath());
    }

    // Device management works on the record alone and touches nothing a
    // running server owns (its stream cache, its catalog); a running
    // server reads the change at its next request.
    if (parser.isSet(listOption) || parser.isSet(revokeOption)) {
        server::DeviceAuth auth(server::MediaServer::devicesDirectory());
        if (parser.isSet(revokeOption)) {
            const bool revoked = auth.revoke(parser.value(revokeOption));
            printLine(revoked ? QStringLiteral("Unpaired.") : QStringLiteral("No such device."));
            return revoked ? EXIT_SUCCESS : EXIT_FAILURE;
        }
        for (const server::Device &device : auth.devices()) {
            printLine(QStringLiteral("%1  %2  %3  paired %4")
                          .arg(device.id, server::scopeName(device.scope), device.name,
                               device.createdAt.toString(Qt::ISODate)));
        }
        return EXIT_SUCCESS;
    }

    server::ServerOptions options;
    options.name = parser.value(nameOption);
    options.webRoot = parser.value(webOption);
    options.ffmpeg = parser.value(ffmpegOption);
    options.ffprobe = parser.value(ffprobeOption);
    options.rescanMinutes = parser.value(rescanOption).toInt();
    options.hlsIdleTimeoutMs = std::max(1, parser.value(hlsIdleOption).toInt()) * 1000;
    if (parser.isSet(libraryOption) || parser.isSet(tvOption)) {
        options.roots.movies = parser.values(libraryOption);
        options.roots.tvShows = parser.values(tvOption);
    } else {
        // The desktop app's own folders; constructing the store also applies
        // its online-metadata switch to the scanner.
        SettingsStore settings;
        options.roots.movies = settings.libraryRoots();
        options.roots.tvShows = settings.tvShowsRoots();
    }
    for (QString &path : options.roots.movies) {
        path = QDir(path).absolutePath();
    }
    for (QString &path : options.roots.tvShows) {
        path = QDir(path).absolutePath();
    }

    server::MediaServer mediaServer(options);
    QObject::connect(&mediaServer, &server::MediaServer::pairingCodeIssued,
                     [](const QString &code, const QString &device, const QString &scope) {
                         printLine(QStringLiteral("Pairing code for \"%1\" (%2 access): %3  (valid 5 minutes)")
                                       .arg(device.isEmpty() ? QStringLiteral("a new device") : device, scope,
                                            code));
                     });

    bool portOk = false;
    const int port = parser.value(portOption).toInt(&portOk);
    const QHostAddress address(parser.value(listenOption));
    if (!portOk || port < 0 || port > 65535 || address.isNull()) {
        std::fprintf(stderr, "marquee-server: bad --listen or --port\n");
        return EXIT_FAILURE;
    }
    if (!mediaServer.start(address, static_cast<quint16>(port))) {
        std::fprintf(stderr, "marquee-server: %s\n", qPrintable(mediaServer.errorString()));
        return EXIT_FAILURE;
    }
    printLine(QStringLiteral("Marquee server listening on http://%1:%2/")
                  .arg(address.protocol() == QAbstractSocket::IPv6Protocol
                           ? QStringLiteral("[%1]").arg(address.toString())
                           : address.toString())
                  .arg(mediaServer.port()));

#ifdef Q_OS_UNIX
    if (::pipe(gSignalPipe) == 0) {
        auto *notifier = new QSocketNotifier(gSignalPipe[0], QSocketNotifier::Read, &app);
        QObject::connect(notifier, &QSocketNotifier::activated, &app, [] { QCoreApplication::quit(); });
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
    }
    std::signal(SIGPIPE, SIG_IGN);
#else
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#endif
    return app.exec();
}
