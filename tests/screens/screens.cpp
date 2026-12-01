// Renders every tab, and each stage of Tune by feel, to PNG files with a
// throwaway config and no controller, and fails on any QML warning. Run it
// through bin/screenshots, which keeps it off the desktop.
//
//   screens <output directory> [--check | --perf]
//
// --check renders without saving, for bin/test. --perf feeds the window a
// controller that jitters at rest and then gets bumped, with the window out
// of focus, and fails if that makes it redraw more than a background
// window should.

#include <QDir>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <functional>

#include "backend.h"
#include "clipboard.h"
#include "theme.h"
#include "translator.h"

namespace {

QStringList qmlWarnings;
QtMessageHandler previousHandler = nullptr;

// Anything QML or JavaScript complains about fails the run; Qt's own
// platform chatter does not.
void collect(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    const QString file = QString::fromUtf8(context.file ? context.file : "");
    if (type >= QtWarningMsg && (file.endsWith(".qml") || message.contains("qrc:/") || message.contains(".qml:")))
        qmlWarnings.append(message);
    if (previousHandler)
        previousHandler(type, context, message);
    else
        std::fprintf(stderr, "%s\n", qPrintable(qFormatLogMessage(type, context, message)));
}

}

int main(int argc, char *argv[])
{
    previousHandler = qInstallMessageHandler(collect);
    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle("Material");
    const QString out = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString("screens");
    const QString mode = argc > 2 ? QString(argv[2]) : QString();
    const bool save = mode.isEmpty();
    QDir().mkpath(out);

    QTemporaryDir dir;
    Translator translator;
    app.installTranslator(&translator);
    Theme theme({}, nullptr, {}, dir.filePath("appearance.json"));
    Backend backend(dir.filePath("config.json"), false, nullptr, dir.filePath("history.json"));
    Clipboard clipboard;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("clipboard", &clipboard);
    engine.rootContext()->setContextProperty("displayRate", 60.0);
    engine.load(QUrl("qrc:/Main.qml"));
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    if (!window) {
        std::fprintf(stderr, "screens: Main.qml did not load\n");
        return 1;
    }
    window->setProperty("previewWithoutController", true);
    window->resize(1280, 2400);
    QObject *tabs = window->findChild<QObject *>("tabsForTest");
    auto tab = [tabs](int index) { tabs->setProperty("currentIndex", index); };

    if (mode == "--perf") {
        // Out of focus, as the window usually is while a game runs.
        window->setProperty("previewAwake", false);
        window->setProperty("previewBackground", true);
        if (qEnvironmentVariableIsSet("PERF_NO_PARTICLES")) theme.setParticles(false);
        if (qEnvironmentVariableIsSet("PERF_NO_ANIMATIONS")) theme.setAnimations(false);
        if (qEnvironmentVariableIsSet("PERF_NO_BUDDY")) theme.setBuddy("none");
        if (qEnvironmentVariableIsSet("PERF_NO_AMBIENT")) window->findChild<QObject *>("ambientForTest")->setProperty("visible", false);
        tab(0);
        int frames = 0, updates = 0;
        QObject::connect(window, &QQuickWindow::frameSwapped, &app, [&] { ++frames; });
        QObject::connect(&backend, &Backend::liveChanged, &app, [&] { ++updates; });
        quint32 seed = 1;
        auto random = [&seed] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / double(1 << 24) - 0.5; };
        LiveState state;
        int tick = 0;
        QString phase = "warmup";
        QTimer feed;
        // A DualShock 4 reports 250 times a second.
        QObject::connect(&feed, &QTimer::timeout, &app, [&] {
            ++tick;
            if (phase == "rest") {
                // One step of a 0..255 stick, back and forth.
                state.leftRaw = tick % 2 ? QPointF(-0.020, -0.020) : QPointF(-0.012, -0.012);
                state.leftOut = {};
            } else if (phase != "warmup") {
                // A controller being handled: the stick wanders.
                const QPointF p(std::clamp(state.leftRaw.x() + random() * 0.08, -1.0, 1.0),
                                std::clamp(state.leftRaw.y() + random() * 0.08, -1.0, 1.0));
                state.leftRaw = state.leftOut = p;
            }
            state.rate = 250 + random() * 4;
            backend.previewLive(state);
        });
        feed.start(4);
        QMap<QString, double> perSecond;
        auto measure = [&](const QString &name, int ms, std::function<void()> next) {
            phase = name;
            frames = updates = 0;
            QTimer::singleShot(ms, &app, [&, name, ms, next] {
                perSecond[name] = frames * 1000.0 / ms;
                perSecond[name + "-updates"] = updates * 1000.0 / ms;
                next();
            });
        };
        QTimer::singleShot(1000, &app, [&] {
            measure("rest", 3000, [&] {
                measure("bumped", 3000, [&] {
                    window->setProperty("previewBackground", false);
                    window->setProperty("previewAwake", true);
                    measure("bumped-focused", 3000, [&] { app.quit(); });
                });
            });
        });
        app.exec();
        std::printf("perf: live updates/s: resting %.0f, bumped %.0f, focused %.0f\n", perSecond.value("rest-updates"),
                    perSecond.value("bumped-updates"), perSecond.value("bumped-focused-updates"));
        std::printf("perf: out of focus, resting stick %.0f frames/s, bumped stick %.0f frames/s (focused: %.0f)\n",
                    perSecond.value("rest"), perSecond.value("bumped"), perSecond.value("bumped-focused"));
        bool ok = true;
        if (perSecond.value("rest") > 5) {
            std::fprintf(stderr, "FAIL: a resting stick should not redraw the window (%.0f frames/s)\n", perSecond.value("rest"));
            ok = false;
        }
        if (perSecond.value("bumped") > 45) {
            std::fprintf(stderr, "FAIL: out of focus, a moving stick should redraw at most about 30 times a second (%.0f frames/s)\n",
                         perSecond.value("bumped"));
            ok = false;
        }
        for (const QString &warning : std::as_const(qmlWarnings))
            std::fprintf(stderr, "QML warning: %s\n", qPrintable(warning));
        return ok && qmlWarnings.isEmpty() ? 0 : 1;
    }

    // Each scene sets the window up; the next tick saves what it shows.
    const QList<QPair<QString, std::function<void()>>> scenes{
        {"tune", [&] { tab(0); }},
        {"rocket-league", [&] { tab(1); }},
        {"practice", [&] { tab(2); }},
        {"controller", [&] { tab(3); }},
        {"coach-questions", [&] {
             tab(1);
             backend.coachStart();
             backend.coachDescribe("Turning feels twitchy halfway through the push, and I keep flipping by accident");
         }},
        {"coach-ready", [&] { backend.coachAnswer("areas", QStringList{"steering", "flips", "boost"}); backend.coachSubmit(); }},
        {"coach-playing", [&] { backend.coachBeginRound(10); }},
        {"coach-followup", [&] {
             backend.coachStopRound();
             backend.coachAnswer("overall", "better");
             backend.coachAnswer("steering", "slow");
         }},
        {"coach-round-two", [&] {
             backend.coachAnswer("flips", "good");
             backend.coachAnswer("boost", "good");
             backend.coachAnswer("more", QStringList{"none"});
             backend.coachSubmit();
         }},
        {"coach-done", [&] {
             backend.coachBeginRound(5);
             backend.coachStopRound();
             backend.coachAnswer("overall", "better");
             backend.coachAnswer("steering", "good");
             backend.coachAnswer("more", QStringList{"none"});
             backend.coachSubmit();
         }},
        {"coach-history", [&] { backend.coachFinish("keep"); }},
        {"measure-ready", [&] { backend.coachMeasure(); }},
        {"measure-followup", [&] { backend.coachBeginRound(5); backend.coachStopRound(); }},
    };

    int scene = -1;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        if (scene >= 0 && save) {
            const QString path = QString("%1/%2-%3.png").arg(out).arg(scene + 1, 2, 10, QChar('0')).arg(scenes.at(scene).first);
            if (!window->grabWindow().save(path))
                qmlWarnings.append("could not save " + path);
        }
        if (++scene >= scenes.size()) {
            app.quit();
            return;
        }
        scenes.at(scene).second();
    });
    timer.start(700);
    app.exec();

    if (!qmlWarnings.isEmpty()) {
        std::fprintf(stderr, "FAIL: %d QML warning(s) while rendering:\n", int(qmlWarnings.size()));
        for (const QString &warning : std::as_const(qmlWarnings))
            std::fprintf(stderr, "  %s\n", qPrintable(warning));
        return 1;
    }
    std::printf(save ? "screens: %d scenes saved in %s\n" : "screens: %d scenes rendered, no QML warnings\n",
                int(scenes.size()), qPrintable(out));
    return 0;
}
