#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#ifdef Q_OS_MACOS
#include "mediakeys.hpp"
#include "studio.hpp"
#endif

#include <iostream>

namespace {

struct Automation {
    QString input, midi, shot, video;
    QString container = QStringLiteral("mp4");
    QString videoCodec = QStringLiteral("h264");
    QString audioCodec = QStringLiteral("aac");
    QString hwAccel = QStringLiteral("auto");
    double seek = -1;
    int scene = 0, select = -1, videoWidth = 1920, videoHeight = 1080, fps = 60, analysis = -1;
    bool smoke = false, playCheck = false, separateVocals = false, vocal = false;
};

Automation parse(const QStringList& args) {
    Automation result;
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--select" && i + 1 < args.size()) result.select = args[++i].toInt();
        else if (args[i] == "--scene" && i + 1 < args.size()) result.scene = args[++i].toInt();
        else if (args[i] == "--midi" && i + 1 < args.size()) result.midi = args[++i];
        else if (args[i] == "--shot" && i + 1 < args.size()) result.shot = args[++i];
        else if (args[i] == "--export-video" && i + 1 < args.size()) result.video = args[++i];
        else if (args[i] == "--container" && i + 1 < args.size()) result.container = args[++i];
        else if (args[i] == "--video-codec" && i + 1 < args.size()) result.videoCodec = args[++i];
        else if (args[i] == "--audio-codec" && i + 1 < args.size()) result.audioCodec = args[++i];
        else if (args[i] == "--hw-accel" && i + 1 < args.size()) result.hwAccel = args[++i];
        else if (args[i] == "--analysis" && i + 1 < args.size()) {
            const auto mode = args[++i].toLower();
            if (mode == "fast") result.analysis = 0;
            else if (mode == "detailed") result.analysis = 1;
            else if (mode == "aer") result.analysis = 2;
            else if (mode == "basic-pitch" || mode == "basicpitch" || mode == "bp") result.analysis = 3;
        } else if (args[i] == "--video-size" && i + 1 < args.size()) {
            const auto parts = args[++i].split('x');
            if (parts.size() == 2) {
                result.videoWidth = parts[0].toInt();
                result.videoHeight = parts[1].toInt();
            }
        } else if (args[i] == "--fps" && i + 1 < args.size()) result.fps = args[++i].toInt();
        else if (args[i] == "--seek" && i + 1 < args.size()) result.seek = args[++i].toDouble();
        else if (args[i] == "--separate-vocals") result.separateVocals = true;
        else if (args[i] == "--vocal") result.vocal = true;
        else if (args[i] == "--smoke") result.smoke = true;
        else if (args[i] == "--play-check") result.playCheck = result.smoke = true;
        else if (!args[i].startsWith("--")) result.input = args[i];
    }
    return result;
}

void automate(QObject* root, QObject* studio, const Automation& job);

void openInput(QObject* root, QObject* studio, const Automation& job) {
    QMetaObject::invokeMethod(studio, "openPath", Q_ARG(QUrl, QUrl::fromLocalFile(job.input)));
    auto* timer = new QTimer(studio);
    timer->setInterval(50);
    QObject::connect(timer, &QTimer::timeout, studio, [=] {
        if (studio->property("busy").toBool()) return;
        timer->deleteLater();
        if (!studio->property("loaded").toBool()) {
            std::cerr << "input did not open: " << studio->property("status").toString().toStdString() << '\n';
            QCoreApplication::exit(1);
            return;
        }
        automate(root, studio, job);
    });
    timer->start();
}

void automate(QObject* root, QObject* studio, const Automation& job) {
    if (job.vocal) studio->setProperty("vocalMode", true);
    if (job.separateVocals) studio->setProperty("separateVocals", true);
    if (job.analysis >= 0) {
        studio->setProperty("analysisMode", job.analysis);
    }
    if (job.select >= 0) {
        QMetaObject::invokeMethod(studio, "selectEntry", Q_ARG(int, job.scene), Q_ARG(int, job.select));
    }
    if (!job.smoke && job.shot.isEmpty() && job.video.isEmpty()) {
        if (!job.midi.isEmpty()) {
            auto* midiWait = new QTimer(studio);
            midiWait->setInterval(50);
            QObject::connect(midiWait, &QTimer::timeout, studio, [=] {
                if (studio->property("busy").toBool() || !studio->property("ready").toBool()) return;
                midiWait->deleteLater();
                QMetaObject::invokeMethod(studio, "attachMidi", Q_ARG(QUrl, QUrl::fromLocalFile(job.midi)));
            });
            midiWait->start();
        }
        return;
    }

    auto* timer = new QTimer(studio);
    timer->setInterval(100);
    auto remaining = std::make_shared<int>(600);
    auto midiAttached = std::make_shared<bool>(false);
    QObject::connect(timer, &QTimer::timeout, studio, [=] {
        const bool ready = studio->property("ready").toBool();
        if (ready && !job.midi.isEmpty() && !*midiAttached) {
            *midiAttached = true;
            QMetaObject::invokeMethod(studio, "attachMidi", Q_ARG(QUrl, QUrl::fromLocalFile(job.midi)));
        }
        const bool waiting = studio->property("busy").toBool() ||
                             ((!job.shot.isEmpty() || !job.video.isEmpty()) && studio->property("analysing").toBool());
        const bool done = !waiting && (ready || studio->property("statusIsError").toBool());
        if (!done && --*remaining > 0) return;
        timer->stop();
        const bool timedOut = !done;
        if (timedOut) std::cerr << "timed out waiting for the file to finish loading\n";
        const bool failed = timedOut || !ready;
        if (failed) std::cerr << "file did not load: " << studio->property("status").toString().toStdString() << '\n';
        if (!job.video.isEmpty()) {
            if (failed) {
                QCoreApplication::exit(1);
                return;
            }
            QMetaObject::invokeMethod(studio, "exportVideo",
                                      Q_ARG(QUrl, QUrl::fromLocalFile(job.video)),
                                      Q_ARG(int, job.videoWidth),
                                      Q_ARG(int, job.videoHeight),
                                      Q_ARG(int, job.fps),
                                      Q_ARG(QString, job.container),
                                      Q_ARG(QString, job.videoCodec),
                                      Q_ARG(QString, job.audioCodec),
                                      Q_ARG(QString, job.hwAccel));
            auto* wait = new QTimer(studio);
            wait->setInterval(100);
            QObject::connect(wait, &QTimer::timeout, studio, [=] {
                if (studio->property("exportingVideo").toBool()) return;
                wait->stop();
                std::cerr << studio->property("status").toString().toStdString() << '\n';
                QCoreApplication::exit(studio->property("videoWritten").toBool() ? 0 : 1);
            });
            wait->start();
            return;
        }
        if (job.seek >= 0 && !failed) QMetaObject::invokeMethod(studio, "seek", Q_ARG(double, job.seek));
        if (job.playCheck && !failed) QMetaObject::invokeMethod(studio, "play");
        QTimer::singleShot(job.shot.isEmpty() && !job.playCheck ? 0 : 1000, studio, [=] {
            bool shotSaved = true;
            if (!job.shot.isEmpty()) {
                auto* window = qobject_cast<QQuickWindow*>(root);
                shotSaved = window && window->grabWindow().save(job.shot);
                if (!shotSaved) std::cerr << "could not write screenshot to " << job.shot.toStdString() << '\n';
            }
            bool moved = true;
            if (job.playCheck) {
                moved = studio->property("playing").toBool() && studio->property("position").toDouble() > 0.2;
                if (!moved) std::cerr << "playback did not advance\n";
            }
            QCoreApplication::exit(!shotSaved || (timedOut && !job.shot.isEmpty()) || ((failed || !moved) && job.smoke) ? 1 : 0);
        });
    });
    timer->start();
}

}

int main(int argc, char** argv) {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    // The threaded render loop can block the GUI event loop when the display
    // turns off, delaying the PCM feed to QAudioSink. Keep explicit overrides.
    if (!qEnvironmentVariableIsSet("QSG_RENDER_LOOP")) qputenv("QSG_RENDER_LOOP", "basic");
#endif
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("AudioRoll"));
    app.setOrganizationName(QStringLiteral("AudioRoll"));
    app.setWindowIcon(QIcon(QStringLiteral(":/audioroll-icon.png")));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    // Registered, not made the default: the roll views and exported videos keep the system font.
    for (const auto* font : {"Figtree-Regular", "Figtree-Medium", "Figtree-SemiBold", "Figtree-Bold",
                             "BricolageGrotesque-SemiBold", "BricolageGrotesque-Bold"}) {
        if (QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1String(font))) < 0)
            std::cerr << "could not load font " << font << '\n';
    }

    const auto job = parse(app.arguments());
    if (!job.video.isEmpty() && (!job.shot.isEmpty() || job.playCheck)) {
        std::cerr << "--export-video cannot be combined with --shot or --play-check\n";
        return 2;
    }

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.loadFromModule(QStringLiteral("AudioRoll"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) return 1;
    auto* root = engine.rootObjects().first();
    auto* studio = root->findChild<QObject*>(QStringLiteral("studio"));
    if (!studio) return 1;
#ifdef Q_OS_MACOS
    if (auto* core = qobject_cast<audioroll::gui::Studio*>(studio)) audioroll::gui::installMediaKeys(core);
#endif
    if (!job.input.isEmpty()) {
        QTimer::singleShot(0, &app, [=] { openInput(root, studio, job); });
    } else if (job.smoke) {
        QTimer::singleShot(0, &app, [] { QCoreApplication::exit(0); });
    }
    return app.exec();
}
