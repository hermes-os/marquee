#include <QProcess>
#include <QFileInfo>
#include <QTest>

class StartupSmokeTest final : public QObject
{
    Q_OBJECT

private slots:
    void startsInTestMode()
    {
        // The build names the file: `marquee`, `Marquee.exe` or the binary
        // inside `Marquee.app`.
        const QString executable = QStringLiteral(MARQUEE_APP_BINARY);
        QVERIFY2(QFileInfo(executable).isFile(),
                 qPrintable(QStringLiteral("missing app executable: %1").arg(executable)));

        QProcess process;
        process.setProgram(executable);
        process.setArguments({QStringLiteral("--test-mode")});
        process.setProcessChannelMode(QProcess::ForwardedChannels);

        process.start();
        QVERIFY(process.waitForStarted());
        QTest::qWait(50);
        QCOMPARE(process.state(), QProcess::Running);

        process.terminate();
        if (!process.waitForFinished(2000)) {
            process.kill();
            QVERIFY(process.waitForFinished(1000));
        }
        QCOMPARE(process.state(), QProcess::NotRunning);
    }
};

QTEST_MAIN(StartupSmokeTest)
#include "tst_startup_smoke.moc"
