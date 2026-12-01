#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <QTcpServer>
#include <QRegularExpression>
#include "backend.h"
#include "coach.h"
#include "curves.h"
#include "gamepads.h"
#include "lightbar.h"
#include "session.h"
#include "history.h"
#include "overlay.h"
#include <QTcpSocket>
#include "remapper.h"
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <cstring>
#include <QProcess>
#include <QStandardPaths>
#include "theme.h"
#include "windowlock.h"
#include <unistd.h>
#include "translator.h"

// Plain literals: moc misreads braces inside raw strings and drops test cases.
static const char *sampleVdf =
    "\"UserLocalConfigStore\"\n"
    "{\n"
    "\t\"Software\" { \"Valve\" { \"Steam\" { \"apps\" {\n"
    "\t\t\"252950\"\n"
    "\t\t{\n"
    "\t\t\t\"LastPlayed\"\t\t\"1795498573\"\n"
    "\t\t\t\"cloud\"\n"
    "\t\t\t{\n"
    "\t\t\t\t\"LaunchOptions\"\t\t\"nested, not this\"\n"
    "\t\t\t}\n"
    "\t\t\t\"LaunchOptions\"\t\t\"DXVK_FRAME_RATE=237 gamemoderun mangohud %command% -say \\\"hi\\\"\"\n"
    "\t\t}\n"
    "\t\t\"2529500\" { \"LaunchOptions\" \"wrong game\" }\n"
    "\t} } } }\n"
    "}";

static const char *sampleVdfNoOptions =
    "\"apps\"\n"
    "{\n"
    "\t\"252950\"\n"
    "\t{\n"
    "\t\t\"LastPlayed\"\t\t\"1795498573\"\n"
    "\t}\n"
    "}\n";

// A pretend controller made through uinput, standing in for hardware the
// tests cannot assume: it shows up as a real input device that deadzone
// reads, and deadzone's virtual pad is read back to see what games get.
struct FakePad {
    int fd = -1;
    QString path;

    FakePad(const char *name, int vendor, int product, int stickMin, int stickMax, int triggerMax, const QList<int> &keys)
    {
        fd = ::open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            return;
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        ioctl(fd, UI_SET_EVBIT, EV_ABS);
        for (int key : keys)
            ioctl(fd, UI_SET_KEYBIT, key);
        // Sticks rest centred; triggers rest released, at their minimum.
        auto axis = [&](int code, int min, int max, bool centred = true) {
            uinput_abs_setup setup{};
            setup.code = code;
            setup.absinfo.minimum = min;
            setup.absinfo.maximum = max;
            setup.absinfo.value = centred ? (min + max) / 2 : min;
            ioctl(fd, UI_SET_ABSBIT, code);
            ioctl(fd, UI_ABS_SETUP, &setup);
        };
        for (int code : {ABS_X, ABS_Y, ABS_RX, ABS_RY})
            axis(code, stickMin, stickMax);
        axis(ABS_Z, 0, triggerMax, false);
        axis(ABS_RZ, 0, triggerMax, false);
        axis(ABS_HAT0X, -1, 1);
        axis(ABS_HAT0Y, -1, 1);
        uinput_setup setup{};
        setup.id = {BUS_USB, quint16(vendor), quint16(product), 1};
        std::strncpy(setup.name, name, UINPUT_MAX_NAME_SIZE - 1);
        ioctl(fd, UI_DEV_SETUP, &setup);
        ioctl(fd, UI_DEV_CREATE);
        path = findDevice(name);
    }
    ~FakePad()
    {
        if (fd >= 0) {
            ioctl(fd, UI_DEV_DESTROY);
            ::close(fd);
        }
    }
    void send(int type, int code, int value)
    {
        input_event ev[2] = {};
        ev[0].type = type; ev[0].code = code; ev[0].value = value;
        ev[1].type = EV_SYN; ev[1].code = SYN_REPORT;
        [[maybe_unused]] auto written = ::write(fd, ev, sizeof(ev));
    }
    // Every node with this name right now, so a test can tell its own
    // virtual pad from one a running deadzone already made.
    static QStringList devicesNamed(const QString &name)
    {
        QStringList found;
        for (const QString &entry : QDir("/sys/class/input").entryList({"event*"}, QDir::System | QDir::Dirs)) {
            QFile file("/sys/class/input/" + entry + "/device/name");
            if (file.open(QIODevice::ReadOnly) && file.readAll().trimmed() == name.toUtf8())
                found.append("/dev/input/" + entry);
        }
        return found;
    }
    static QString findDevice(const QString &name, const QStringList &skip = {})
    {
        for (int tries = 0; tries < 100; ++tries) {
            for (const QString &entry : QDir("/sys/class/input").entryList({"event*"}, QDir::System | QDir::Dirs)) {
                QFile file("/sys/class/input/" + entry + "/device/name");
                if (file.open(QIODevice::ReadOnly) && file.readAll().trimmed() == name.toUtf8()
                    && !skip.contains("/dev/input/" + entry)
                    && ::access(QFile::encodeName("/dev/input/" + entry).constData(), R_OK) == 0)
                    return "/dev/input/" + entry;
            }
            QThread::msleep(20);
        }
        return {};
    }
};

// What deadzone's virtual pad has sent, read straight from its device.
struct PadReader {
    int fd = -1;
    QHash<int, int> keys, axes;
    explicit PadReader(const QString &path) { fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC); }
    ~PadReader() { if (fd >= 0) ::close(fd); }
    void read()
    {
        input_event ev[64];
        ssize_t n;
        while ((n = ::read(fd, ev, sizeof(ev))) > 0)
            for (int i = 0; i < int(n / sizeof(input_event)); ++i) {
                if (ev[i].type == EV_KEY) keys[ev[i].code] = ev[i].value;
                if (ev[i].type == EV_ABS) axes[ev[i].code] = ev[i].value;
            }
    }
};

class DeadzoneTests : public QObject {
    Q_OBJECT

private slots:
    void insideTheDeadzoneIsCentered()
    {
        StickSettings s;
        s.inner = 0.1;
        QCOMPARE(Curves::stick({0.05, 0.05}, s), QPointF(0, 0));
        QVERIFY(Curves::stick({0.2, 0}, s).x() > 0);
    }

    void outputStartsFromZeroAtTheDeadzoneEdge()
    {
        // Without rescaling, crossing the deadzone would jump straight to 10%.
        QVERIFY(qAbs(Curves::shape(0.1001, 0.1, 1.0, 0.0, 1.0)) < 0.001);
        QCOMPARE(Curves::shape(0.55, 0.1, 1.0, 0.0, 1.0), 0.5);
    }

    void outerEdgeSaturates()
    {
        QCOMPARE(Curves::shape(0.9, 0.0, 0.9, 0.0, 1.0), 1.0);
        QCOMPARE(Curves::shape(1.0, 0.0, 0.9, 0.0, 1.0), 1.0);
    }

    void antiDeadzoneSetsTheFloor()
    {
        QVERIFY(qAbs(Curves::shape(0.1001, 0.1, 1.0, 0.25, 1.0) - 0.25) < 0.001);
        QCOMPARE(Curves::shape(0.05, 0.1, 1.0, 0.25, 1.0), 0.0);
    }

    void curveBendsTheMiddle()
    {
        QCOMPARE(Curves::shape(0.5, 0.0, 1.0, 0.0, 2.0), 0.25);
        QCOMPARE(Curves::shape(1.0, 0.0, 1.0, 0.0, 2.0), 1.0);
    }

    void radialKeepsDirection()
    {
        StickSettings s;
        s.inner = 0.0;
        s.outer = 1.0;
        const QPointF out = Curves::stick({0.3, -0.4}, s);
        QVERIFY(qAbs(out.x() / out.y() - 0.3 / -0.4) < 1e-9);
        // Corners past the unit circle are capped at full travel.
        const QPointF corner = Curves::stick({1, 1}, s);
        QVERIFY(qAbs(std::hypot(corner.x(), corner.y()) - 1.0) < 1e-9);
    }

    void axialTreatsAxesAlone()
    {
        StickSettings s;
        s.inner = 0.2;
        s.shape = StickSettings::Cross;
        // Straight up with a little drift sideways: the drift is dropped.
        const QPointF out = Curves::stick({0.1, -0.8}, s);
        QCOMPARE(out.x(), 0.0);
        QVERIFY(out.y() < 0);
    }

    void triggerRange()
    {
        TriggerSettings t;
        t.inner = 0.1;
        t.outer = 0.9;
        QCOMPARE(Curves::trigger(0.05, t), 0.0);
        QCOMPARE(Curves::trigger(0.5, t), 0.5);
        QCOMPARE(Curves::trigger(0.95, t), 1.0);
    }

    void squareDeadzoneReachesFurtherOnDiagonals()
    {
        StickSettings s;
        s.shape = StickSettings::Square;
        s.inner = 0.1;
        // 0.12 straight right is out; the same length on a diagonal is inside the square.
        QVERIFY(Curves::stick({0.12, 0}, s).x() > 0);
        QCOMPARE(Curves::stick({0.0849, 0.0849}, s), QPointF(0, 0));
        // Leaving the square edge starts from zero rather than jumping.
        const QPointF edge = Curves::stick({0.1001, 0.1001}, s);
        QVERIFY(std::hypot(edge.x(), edge.y()) < 0.01);
    }

    void squareOutputFillsTheDiagonal()
    {
        StickSettings s;
        s.inner = 0;
        s.outer = 1;
        s.square = 1;
        const double d = std::sqrt(0.5);
        const QPointF out = Curves::stick({d, -d}, s);
        QVERIFY(qAbs(out.x() - 1.0) < 1e-6 && qAbs(out.y() + 1.0) < 1e-6);
        // Straight pushes are untouched.
        QVERIFY(qAbs(Curves::stick({0.5, 0}, s).x() - 0.5) < 1e-9);
        s.square = 0;
        QVERIFY(qAbs(Curves::stick({d, -d}, s).x() - d) < 1e-9);
    }

    void customCurveFollowsThePoints()
    {
        StickSettings s;
        s.custom = true;
        s.points = {{0, 0}, {0.5, 0.2}, {1, 1}};
        QVERIFY(qAbs(Curves::response(0.25, s) - 0.1) < 1e-9);
        QVERIFY(qAbs(Curves::response(0.75, s) - 0.6) < 1e-9);
        QCOMPARE(Curves::response(1.0, s), 1.0);
    }

    void triggerAntiDeadzone()
    {
        TriggerSettings t{0.02, 0.85, 0.10};
        QCOMPARE(Curves::trigger(0.01, t), 0.0);
        QVERIFY(Curves::trigger(0.03, t) >= 0.10);
        QCOMPARE(Curves::trigger(0.9, t), 1.0);
    }

    void oldConfigBecomesTwoProfiles()
    {
        QTemporaryDir dir;
        write(dir.filePath("config.json"), R"({"profile": {"left": {"mode": "axial", "inner": 0.2}}, "active": false})");
        Backend backend(dir.filePath("config.json"), false);
        QCOMPARE(backend.profileNames(), QStringList({"Default", "Rocket League"}));
        QCOMPARE(backend.profile().left.shape, StickSettings::Cross);
        QCOMPARE(backend.profile().left.inner, 0.2);
        QCOMPARE(backend.active(), false);
    }

    void profilesAreUndoable()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        QCOMPARE(backend.profileNames(), QStringList({"Rocket League"}));
        backend.newProfile("rocketleague");
        QCOMPARE(backend.profileNames().last(), QString("Rocket League 2"));
        backend.renameProfile("Ranked");
        QCOMPARE(backend.profileNames().last(), QString("Ranked"));
        backend.deleteProfile();
        QCOMPARE(backend.profileNames().size(), 1);
        backend.undo();
        QCOMPARE(backend.profileNames().last(), QString("Ranked"));
        backend.undo();
        backend.undo();
        QCOMPARE(backend.profileNames().size(), 1);
    }

    void resetGoesBackToThePreset()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.change("l2.anti", 0.4);
        backend.resetProfile();
        QCOMPARE(backend.setting("l2.anti"), 0.10);
        QCOMPARE(backend.profile().name, QString("Rocket League"));
    }

    void curvePointsStayInOrder()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.beginEdit();
        backend.setCurvePoint("left", 2, 0.9, 0.4);    // Past its right neighbour at 0.75.
        backend.setCurvePoint("left", 0, 0.3, 0.1);    // The first point stays at x 0.
        backend.endEdit();
        const auto &points = backend.profile().left.points;
        QVERIFY(points[2].x() < points[3].x());
        QCOMPARE(points[0], QPointF(0.0, 0.1));
        QCOMPARE(points[2].y(), 0.4);
    }

    void findsRunningGames()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("123");
        QDir(dir.path()).mkpath("self");
        write(dir.filePath("123/cmdline"), QByteArray("S:\\steamapps\\common\\rocketleague\\Binaries\\Win64\\RocketLeague.exe\0-nomovie\0", 70));
        QCOMPARE(Backend::runningMatch({"", "rocketleague.exe"}, dir.path()), 1);
        QCOMPARE(Backend::runningMatch({"Celeste.exe"}, dir.path()), -1);
        QCOMPARE(Backend::runningMatch({""}, dir.path()), -1);
    }

    void udevRuleRoundTrips()
    {
        const QString text = Backend::ruleText({"054c:09cc", "054C:0CE6"});
        QVERIFY(text.contains(R"(KERNELS=="*054C:09CC*", TAG-="uaccess")"));
        QVERIFY(!text.contains("leds"));
        QCOMPARE(Backend::ruleIds(text), QStringList({"054C:09CC", "054C:0CE6"}));
    }

    void udevRuleIsValid()
    {
        const QString text = Backend::ruleText({"054c:09cc"}, "someone");
        QVERIFY(text.contains("chown someone /sys%p/brightness"));
        // Anything that does not look like a user name stays out of the rule.
        QVERIFY(!Backend::ruleText({}, "x\"; rm -rf /").contains("chown"));
        const QString udevadm = QStandardPaths::findExecutable("udevadm");
        if (udevadm.isEmpty())
            QSKIP("udevadm is not installed");
        QTemporaryDir dir;
        write(dir.filePath("72-deadzone.rules"), text.toUtf8());
        QProcess verify;
        verify.start(udevadm, {"verify", "--no-summary", dir.filePath("72-deadzone.rules")});
        QVERIFY(verify.waitForFinished());
        QVERIFY2(verify.exitCode() == 0, verify.readAllStandardError().constData());
    }

    void lightbarColors()
    {
        QCOMPARE(Lightbar::rainbowAt(0, 0.25).hsvHue(), 0);
        QCOMPARE(Lightbar::rainbowAt(2, 0.25).hsvHue(), 180);
        QCOMPARE(Lightbar::batteryColor(0).hsvHue(), 0);
        QVERIFY(qAbs(Lightbar::batteryColor(100).hsvHue() - 119) <= 1);
        QCOMPARE(Lightbar::channel("/sys/class/leds/input57:red", "green"), QString("/sys/class/leds/input57:green/brightness"));
    }

    void lightbarWritesAndRestores()
    {
        // A fake LED directory stands in for the kernel's.
        QTemporaryDir dir;
        for (const char *c : {"red", "green", "blue", "global"}) {
            QDir(dir.path()).mkpath(QString("input9:%1").arg(c));
            write(dir.filePath(QString("input9:%1/brightness").arg(c)), c == QByteArray("blue") ? "64" : "0");
        }
        auto read = [&](const char *c) {
            QFile f(dir.filePath(QString("input9:%1/brightness").arg(c)));
            f.open(QIODevice::ReadOnly);
            return f.readAll().toInt();
        };
        Lightbar lightbar;
        lightbar.setTargets({dir.filePath("input9:red")});
        QVERIFY(lightbar.writable());
        lightbar.setColor(QColor(255, 0, 128));
        lightbar.setMode(Lightbar::Solid);
        QCOMPARE(read("red"), 255);
        QCOMPARE(read("blue"), 128);
        QCOMPARE(read("global"), 1);
        lightbar.setMode(Lightbar::Off);
        QCOMPARE(read("red"), 0);
        QCOMPARE(read("blue"), 64);
    }

    void lightbarSettingsRoundTrip()
    {
        Lightbar a;
        a.setColor(QColor("#123456"));
        a.setSpeed(0.5);
        Lightbar b;
        QJsonObject o = a.toJson();
        o["mode"] = "rainbow";
        b.load(o);
        QCOMPARE(b.mode(), int(Lightbar::Rainbow));
        QCOMPARE(b.color(), QColor("#123456"));
        QCOMPARE(b.speed(), 0.5);
    }

    void splitDeadzoneIsAnOval()
    {
        StickSettings s;
        s.inner = 0.1;
        s.innerY = 0.3;
        s.split = true;
        QVERIFY(qAbs(Curves::boundary(1, 0, s) - 0.1) < 1e-9);
        QVERIFY(qAbs(Curves::boundary(0, 1, s) - 0.3) < 1e-9);
        // Straight up at 0.2 is still inside; straight right at 0.2 is out.
        QCOMPARE(Curves::stick({0, 0.2}, s), QPointF(0, 0));
        QVERIFY(Curves::stick({0.2, 0}, s).x() > 0);
        s.shape = StickSettings::Cross;
        QCOMPARE(Curves::stick({0.05, 0.25}, s), QPointF(0, 0));
    }

    void customShapeFollowsItsHandles()
    {
        StickSettings s;
        s.shape = StickSettings::Custom;
        s.radii = {0.4, 0.1, 0.1, 0.1, 0.4, 0.1, 0.1, 0.1};
        QVERIFY(qAbs(Curves::boundary(1, 0, s) - 0.4) < 1e-9);
        QVERIFY(qAbs(Curves::boundary(0, 1, s) - 0.1) < 1e-9);
        // Halfway between right (0.4) and down-right (0.1).
        const double a = M_PI / 8;
        QVERIFY(qAbs(Curves::boundary(std::cos(a), std::sin(a), s) - 0.25) < 1e-9);
    }

    void customShapeStartsAsThePreviousShape()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.change("left.shape", StickSettings::Square);
        backend.change("left.inner", 0.2);
        backend.change("left.shape", StickSettings::Custom);
        QVERIFY(qAbs(backend.profile().left.radii[0] - 0.2) < 1e-9);
        QVERIFY(qAbs(backend.profile().left.radii[1] - 0.2 * std::sqrt(2.0)) < 1e-9);
    }

    void deadzoneStopsAtHalfTravel()
    {
        Profile p;
        QVERIFY(p.setValue("left.inner", 1.0));
        QCOMPARE(p.left.inner, Curves::maxDeadzone);
        QCOMPARE(Curves::stick({0.45, 0}, p.left), QPointF(0, 0));
        QVERIFY(Curves::stick({0.9, 0}, p.left).x() > 0);
        QVERIFY(p.setValue("left.innerY", 0.8));
        QCOMPARE(p.left.innerY, Curves::maxDeadzone);
        QVERIFY(p.setValue("r2.inner", 0.9));
        QCOMPARE(p.r2.inner, Curves::maxDeadzone);

        // A square deadzone turned custom keeps its corners inside the cap.
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.change("left.shape", StickSettings::Square);
        backend.change("left.inner", 0.5);
        backend.change("left.shape", StickSettings::Custom);
        for (double radius : backend.profile().left.radii)
            QVERIFY(radius <= Curves::maxDeadzone + 1e-9);
        backend.setRadius("left", 0, 0.9);
        QCOMPARE(backend.profile().left.radii[0], Curves::maxDeadzone);
    }

    void curvePresets()
    {
        StickSettings s;
        Curves::applyCurvePreset(s, "precise");
        QVERIFY(!s.custom && s.curve > 2);
        Curves::applyCurvePreset(s, "scurve");
        QVERIFY(s.custom);
        QVERIFY(Curves::response(0.25, s) < 0.25 && Curves::response(0.75, s) > 0.75);
        Curves::applyCurvePreset(s, "linear");
        QVERIFY(!s.custom && s.curve == 1.0);
    }

    void readsRocketLeagueTriggerDeadzone()
    {
        const QString ini = "GamepadDeadzone=0.3\n"
                            "GamepadDeadzones=( Type=IPT_360, Key=XboxTypeS_RightTriggerAxis, DeadZone=0.1 )\n"
                            "GamepadDeadzones=( Type=IPT_PS4, Key=XboxTypeS_RightTriggerAxis, DeadZone=0.4 )\n";
        QCOMPARE(Backend::readTriggerDeadzone(ini), 0.1);
        QCOMPARE(Backend::readTriggerDeadzone("nothing"), -1.0);
    }

    void travelForInvertsTheResponse()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        // Standard preset: deadzone 5%, outer edge 90%, linear.
        QVERIFY(qAbs(backend.travelFor("left", 0.5) - (0.05 + 0.5 * 0.85)) < 1e-6);
        QVERIFY(qAbs(backend.travelFor("left", 1.0) - 0.90) < 1e-6);
        backend.change("left.outer", 1.0);
        backend.change("left.curve", 2.0);
        QCOMPARE(backend.travelFor("left", 2.0), -1.0);
    }

    void findsProgramsHoldingANode()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("41/fd");
        QDir(dir.path()).mkpath("42/fd");
        write(dir.filePath("41/comm"), "steam\n");
        write(dir.filePath("42/comm"), "bash\n");
        write(dir.filePath("node"), "");
        QFile::link(dir.filePath("node"), dir.filePath("41/fd/7"));
        QCOMPARE(Backend::holders({dir.filePath("node")}, dir.path()), QStringList({"steam"}));
        QVERIFY(Backend::holders({}, dir.path()).isEmpty());
    }

    void separateCurvesBendEachAxis()
    {
        StickSettings s;
        s.inner = 0;
        s.outer = 1;
        s.splitCurve = true;
        s.curve = 1.0;
        s.curveY = 2.0;
        QVERIFY(qAbs(Curves::stick({0.5, 0}, s).x() - 0.5) < 1e-9);
        QVERIFY(qAbs(Curves::stick({0, 0.5}, s).y() - 0.25) < 1e-9);
        // A full diagonal with full reach still sends 100% on both axes.
        s.square = 1;
        const double d = std::sqrt(0.5);
        const QPointF out = Curves::stick({d, d}, s);
        QVERIFY(qAbs(out.x() - 1) < 1e-6 && qAbs(out.y() - 1) < 1e-6);
    }

    void sessionSuggestsFromRealUse()
    {
        Session session;
        // Two minutes: rests that drift to 9%, hard diagonals on the left
        // stick that only reach 85% toward the left, and a right trigger
        // never pressed past 80%.
        for (int i = 0; i < 7200; ++i) {
            const int phase = (i / 300) % 4;
            QPointF left, right(0.01, 0);
            if (phase == 0) {
                left = {0.09 * std::cos(0.3), 0.09 * std::sin(0.3)};
            } else {
                const double angle = (i % 360) * M_PI / 180;
                const double reach = std::cos(angle) < -0.5 ? 0.85 : 1.0;
                // Pull toward the diagonals.
                const double snapped = std::round((angle - M_PI / 4) / (M_PI / 2)) * (M_PI / 2) + M_PI / 4;
                const double a = phase == 1 ? snapped : angle;
                left = {std::cos(a) * reach, std::sin(a) * reach};
            }
            session.add(left, right, 0.0, phase == 2 ? 0.8 : 0.0);
        }
        Profile p = Presets::make("rocketleague");
        p.left.square = 0;
        QStringList keys;
        for (const QVariant &item : session.suggestions(p))
            keys += item.toMap().value("settings").toMap().keys();
        QVERIFY2(keys.contains("left.inner"), qPrintable(keys.join(",")));
        QVERIFY2(keys.contains("left.outer"), qPrintable(keys.join(",")));
        QVERIFY2(keys.contains("left.square"), qPrintable(keys.join(",")));
        QVERIFY2(keys.contains("r2.outer"), qPrintable(keys.join(",")));
        QVERIFY(!keys.contains("l2.outer"));
    }

    void sessionNeedsEnoughPlay()
    {
        Session session;
        for (int i = 0; i < 600; ++i)
            session.add({0.2, 0}, {}, 0, 0);
        QVERIFY(session.suggestions(Profile()).isEmpty());
        QCOMPARE(session.heatmap(true).size(), Session::Grid * Session::Grid);
    }

    void applyingASuggestionIsOneUndo()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.startSession(1);
        for (int i = 0; i < 4000; ++i)
            backend.addSessionSample({0.12, 0.0}, {}, 0, 0);
        backend.stopSession();
        const QVariantList list = backend.sessionSuggestions();
        QVERIFY(!list.isEmpty());
        backend.applySuggestion(0);
        QVERIFY(backend.setting("left.inner") > 0.12);
        backend.undo();
        QCOMPARE(backend.setting("left.inner"), 0.05);
    }

    void profileCodesRoundTrip()
    {
        Profile p = Presets::make("freestyle");
        p.left.shape = StickSettings::Custom;
        p.left.radii[3] = 0.4;
        p.color = "#a855f7";
        const QString code = Codes::encode(p);
        QVERIFY(code.startsWith("DZ1-"));
        Profile back;
        QVERIFY(Codes::decode(code, back));
        QCOMPARE(back.left, p.left);
        QCOMPARE(back.color, p.color);
        QCOMPARE(back.name, p.name);
        // Junk, truncation, and other text are refused.
        QVERIFY(!Codes::decode("hello", back));
        QVERIFY(!Codes::decode("DZ1-!!!!", back));
        QVERIFY(!Codes::decode(code.left(code.size() / 2), back));
    }

    void importAddsAProfile()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const QString code = backend.exportProfile();
        QVERIFY(backend.importProfile("nonsense").length() > 0);
        QCOMPARE(backend.importProfile(code), QString());
        QCOMPARE(backend.profileNames(), QStringList({"Rocket League", "Rocket League 2"}));
        backend.undo();
        QCOMPARE(backend.profileNames().size(), 1);
    }

    void historyTracksDriftAndBests()
    {
        QTemporaryDir dir;
        {
            History history(dir.filePath("history.json"));
            history.addHealth("pad", 0.04, -1, -1, -1, 1700000000);
            history.addHealth("pad", 0.07, 0.03, 0.95, -1, 1702000000);
            QVERIFY(history.addTrainer("pad", "flick", 400, 2));
            QVERIFY(!history.addTrainer("pad", "flick", 450, 0));
            QVERIFY(history.addTrainer("pad", "flick", 350, 1));
        }
        History again(dir.filePath("history.json"));
        QCOMPARE(again.health("pad").size(), 2);
        QCOMPARE(again.trainer("pad", "flick").size(), 3);
        QVERIFY(again.health("other").isEmpty());
        const QString trend = History::trend(again.health("pad"), "Left", "Right");
        QVERIFY2(trend.contains("Left drift rose from 4% to 7%"), qPrintable(trend));
        QVERIFY(!trend.contains("Right"));
    }

    void sessionMeasures()
    {
        Session session;
        for (int i = 0; i < 400; ++i)
            session.add({0.05, 0}, {}, 0, 0);
        const QVariantMap m = session.measurements();
        QVERIFY(qAbs(m.value("leftDrift").toDouble() - 0.05) < 1e-9);
        QCOMPARE(m.value("leftReach").toDouble(), -1.0);
    }

    void overlayServesPageAndEvents()
    {
        OverlayServer server;
        QVERIFY(server.start(0) || server.start(47392));
        const quint16 port = server.port();
        server.publish(R"({"lx":0.5})");

        QTcpSocket page;
        page.connectToHost(QHostAddress::LocalHost, port);
        QVERIFY(page.waitForConnected());
        page.write("GET /nope HTTP/1.1\r\n\r\n");
        QTRY_VERIFY(page.bytesAvailable() > 0 || page.waitForReadyRead(50));
        QVERIFY(page.readAll().startsWith("HTTP/1.1 404"));

        QTcpSocket events;
        events.connectToHost(QHostAddress::LocalHost, port);
        QVERIFY(events.waitForConnected());
        events.write("GET /events HTTP/1.1\r\n\r\n");
        QByteArray got;
        QTRY_VERIFY((got += events.readAll()).contains(R"(data: {"lx":0.5})"));
        QTRY_COMPARE(server.clients(), 1);
        server.publish(R"({"lx":0.7})");
        QTRY_VERIFY((got += events.readAll()).contains(R"(data: {"lx":0.7})"));
    }

    void lightbarProfileMode()
    {
        QTemporaryDir dir;
        for (const char *c : {"red", "green", "blue", "global"}) {
            QDir(dir.path()).mkpath(QString("input9:%1").arg(c));
            write(dir.filePath(QString("input9:%1/brightness").arg(c)), "0");
        }
        Lightbar lightbar;
        lightbar.setTargets({dir.filePath("input9:red")});
        lightbar.setProfileColor(QColor(0, 255, 0));
        lightbar.setMode(Lightbar::ProfileColor);
        QFile green(dir.filePath("input9:green/brightness"));
        QVERIFY(green.open(QIODevice::ReadOnly));
        QCOMPARE(green.readAll().toInt(), 255);
    }

    void readsLaunchOptions()
    {
        const QString vdf = QString::fromUtf8(sampleVdf);
        QCOMPARE(Backend::readLaunchOptions(vdf), QString(R"(DXVK_FRAME_RATE=237 gamemoderun mangohud %command% -say "hi")"));
        QCOMPARE(Backend::readLaunchOptions("nothing here"), QString());
    }

    void suggestsTheLaunchLine()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        // No controllers in tests, so the DualShock 4 is assumed.
        QCOMPARE(backend.suggestedLaunch(), QString("SDL_GAMECONTROLLER_IGNORE_DEVICES=0x054c/0x09cc %command%"));
    }

    void writesLaunchOptions()
    {
        // Replacing: only the value changes, the rest of the file stays byte for byte.
        const QString vdf = QString::fromUtf8(sampleVdf);
        const QString updated = Backend::withLaunchOptions(vdf, R"(SDL_X=1 say "hi" %command%)");
        QCOMPARE(Backend::readLaunchOptions(updated), QString(R"(SDL_X=1 say "hi" %command%)"));
        QVERIFY(updated.contains("nested, not this"));
        QVERIFY(updated.contains("wrong game"));
        QCOMPARE(updated.size() - vdf.size(), QString(R"(SDL_X=1 say \"hi\" %command%)").size()
                 - QString(R"(DXVK_FRAME_RATE=237 gamemoderun mangohud %command% -say \"hi\")").size());
        // Adding where there were none.
        const QString added = Backend::withLaunchOptions(QString::fromUtf8(sampleVdfNoOptions), "%command%");
        QCOMPARE(Backend::readLaunchOptions(added), QString("%command%"));
        QVERIFY(added.contains("LastPlayed"));
        QVERIFY(Backend::withLaunchOptions("no game here", "x").isEmpty());
    }

    void describesFlips()
    {
        // Up on the stick is forward; up and to the left is forward-left.
        QVariantMap f = Backend::describeFlip(120, -0.7, -0.7, 0.5);
        QCOMPARE(f.value("direction").toString(), QString("forward-left"));
        QVERIFY(f.value("directional").toBool());
        QVERIFY(f.value("diagonal").toBool());
        QVERIFY(f.value("offDiagonal").toDouble() < 0.5);
        f = Backend::describeFlip(80, 0.0, 0.3, 0.5);
        QCOMPARE(f.value("direction").toString(), QString("back"));
        QVERIFY(!f.value("directional").toBool());
        QVERIFY(Backend::describeFlip(80, 0.52, 0, 0.5).value("nearThreshold").toBool());
    }

    void flipStatsAddUp()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.addFlip(100, 0, -1);        // forward
        backend.addFlip(200, -0.7, -0.6);   // forward-left, a bit off
        backend.addFlip(150, 0, -0.1);      // double jump
        const QVariantMap stats = backend.flipStats();
        QCOMPARE(stats.value("count").toInt(), 3);
        QCOMPARE(stats.value("averageGap").toDouble(), 150.0);
        QCOMPARE(stats.value("directional").toInt(), 2);
        QCOMPARE(stats.value("diagonals").toInt(), 1);
        QVERIFY(stats.value("offDiagonal").toDouble() > 3);
        QCOMPARE(backend.flips().first().toMap().value("gap").toDouble(), 150.0);
    }

    // Opt-in: these create real input devices for a moment, which a running
    // game or Steam would see. Run with DEADZONE_DEVICE_TESTS=1.
    void devicesXboxStylePad()
    {
        if (!qEnvironmentVariableIsSet("DEADZONE_DEVICE_TESTS"))
            QSKIP("Set DEADZONE_DEVICE_TESTS=1 to run the device tests");
        FakePad pad("deadzone test xbox pad", 0x045e, 0x02ea, -32768, 32767, 1023,
                    {BTN_A, BTN_B, BTN_X, BTN_Y, BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR});
        QVERIFY2(!pad.path.isEmpty(), "uinput not available");
        const QStringList before = FakePad::devicesNamed("Deadzone Xbox 360 Pad");
        Remapper remapper(pad.path, "xpad", true, Presets::make("rocketleague"));
        remapper.start();
        const QString out = FakePad::findDevice("Deadzone Xbox 360 Pad", before);
        QVERIFY(!out.isEmpty());
        PadReader reader(out);
        pad.send(EV_ABS, ABS_X, 32767);
        pad.send(EV_KEY, BTN_A, 1);
        pad.send(EV_ABS, ABS_RZ, 1023);
        QTRY_VERIFY((reader.read(), reader.keys.value(BTN_A) == 1 && reader.axes.value(ABS_RZ) == 255));
        QCOMPARE(reader.axes.value(ABS_X), 32767);
        // xpad's X is already the left button: no swap.
        pad.send(EV_KEY, BTN_X, 1);
        QTRY_VERIFY((reader.read(), reader.keys.value(BTN_X) == 1));
        remapper.stop();
    }

    void devicesPlayStationStylePad()
    {
        if (!qEnvironmentVariableIsSet("DEADZONE_DEVICE_TESTS"))
            QSKIP("Set DEADZONE_DEVICE_TESTS=1 to run the device tests");
        FakePad pad("deadzone test playstation pad", 0x054c, 0x0ce6, 0, 255, 255,
                    {BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR});
        QVERIFY2(!pad.path.isEmpty(), "uinput not available");
        Profile profile = Presets::make("rocketleague");
        profile.buttons[Cross] = R1;               // Jump moved to R1...
        profile.buttons[L1] = Profile::FullR2;     // ...and boost on L1.
        const QStringList before = FakePad::devicesNamed("Deadzone Xbox 360 Pad");
        Remapper remapper(pad.path, "playstation", true, profile);
        remapper.start();
        PadReader reader(FakePad::findDevice("Deadzone Xbox 360 Pad", before));
        QVERIFY(reader.fd >= 0);
        // Square is the left button, which the Xbox pad calls X.
        pad.send(EV_KEY, BTN_WEST, 1);
        QTRY_VERIFY((reader.read(), reader.keys.value(BTN_X) == 1));
        pad.send(EV_KEY, BTN_SOUTH, 1);
        QTRY_VERIFY((reader.read(), reader.keys.value(BTN_TR) == 1));
        QCOMPARE(reader.keys.value(BTN_A), 0);
        pad.send(EV_KEY, BTN_TL, 1);
        QTRY_VERIFY((reader.read(), reader.axes.value(ABS_RZ) == 255));
        pad.send(EV_KEY, BTN_TL, 0);
        QTRY_VERIFY((reader.read(), reader.axes.value(ABS_RZ) == 0));
        // A full-left stick on a 0-255 pad still reaches the Xbox range's end.
        pad.send(EV_ABS, ABS_X, 0);
        QTRY_VERIFY((reader.read(), reader.axes.value(ABS_X) == -32767));
        remapper.stop();
    }

    void devicesSeeFlipsAndCancels()
    {
        if (!qEnvironmentVariableIsSet("DEADZONE_DEVICE_TESTS"))
            QSKIP("Set DEADZONE_DEVICE_TESTS=1 to run the device tests");
        FakePad pad("deadzone test flip pad", 0x054c, 0x09cc, 0, 255, 255,
                    {BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR});
        QVERIFY(!pad.path.isEmpty());
        Remapper remapper(pad.path, "playstation", true, Presets::make("rocketleague"));
        QSignalSpy flips(&remapper, &Remapper::flip);
        QSignalSpy cancels(&remapper, &Remapper::flipCancel);
        remapper.start();
        // Stick back, jump, jump: a back flip; then forward: a half-flip cancel.
        pad.send(EV_ABS, ABS_Y, 255);
        pad.send(EV_KEY, BTN_SOUTH, 1);
        pad.send(EV_KEY, BTN_SOUTH, 0);
        QThread::msleep(120);
        pad.send(EV_KEY, BTN_SOUTH, 1);
        QTRY_COMPARE(flips.size(), 1);
        QVERIFY(flips.first().at(0).toDouble() >= 100);
        QVERIFY(flips.first().at(2).toDouble() > 0.9);
        QThread::msleep(60);
        pad.send(EV_ABS, ABS_Y, 0);
        QTRY_COMPARE(cancels.size(), 1);
        QVERIFY(cancels.first().at(0).toDouble() >= 50);
        remapper.stop();
    }

    void flipCancelsAreAttached()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.addFlip(120, 0.05, 0.9);           // A back flip...
        backend.addFlipCancel(85, 0.0, -0.8);      // ...cancelled forward: a half-flip.
        const QVariantMap f = backend.flips().first().toMap();
        QCOMPARE(f.value("cancelKind").toString(), QString("half"));
        QCOMPARE(f.value("cancel").toDouble(), 85.0);
        QVERIFY(f.value("cancelOff").toDouble() < 1);
        QCOMPARE(backend.progress("halfCancel").size(), 1);
        QCOMPARE(backend.progress("flipGap").first().toMap().value("value").toDouble(), 120.0);
    }

    void buttonMapRoundTripsAndUndoes()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.setButtonTarget(Cross, R1);
        backend.setButtonTarget(L1, Profile::FullR2);
        QCOMPARE(backend.buttonMap().at(Cross).toInt(), int(R1));
        Profile back;
        QVERIFY(Codes::decode(Codes::encode(backend.profile()), back));
        QCOMPARE(back.buttons, backend.profile().buttons);
        backend.undo();
        QCOMPARE(backend.buttonMap().at(L1).toInt(), int(L1));
        backend.resetButtons();
        QCOMPARE(backend.profile().buttons, Profile::defaultButtons());
    }

    void dailyProgressAverages()
    {
        QTemporaryDir dir;
        History history(dir.filePath("history.json"));
        history.addDaily("pad", "flipGap", 100, 1764000000);
        history.addDaily("pad", "flipGap", 140, 1764000100);
        history.addDaily("pad", "flipGap", 90, 1764100000);
        history.addTrainer("pad", "flick", 400, 0, 1764000000);
        history.addTrainer("pad", "flick", 350, 0, 1764000200);
        const QVariantList days = history.daily("pad", "flipGap");
        QCOMPARE(days.size(), 2);
        QCOMPARE(days.first().toMap().value("value").toDouble(), 120.0);
        QCOMPARE(history.daily("pad", "trainer:flick").first().toMap().value("value").toDouble(), 350.0);
    }

    void profileRoundTripsAndClamps()
    {
        Profile p;
        p.left.inner = 0.12;
        p.right.shape = StickSettings::Square;
        p.left.custom = true;
        p.left.points[2] = {0.5, 0.3};
        p.name = "Rocket League";
        p.match = "RocketLeague.exe";
        p.r2.outer = 0.8;
        QCOMPARE(Profile::fromJson(p.toJson()), p);

        QJsonObject wild{{"left", QJsonObject{{"inner", 5.0}, {"curve", -1.0}}}};
        const Profile clamped = Profile::fromJson(wild);
        QCOMPARE(clamped.left.inner, Curves::maxDeadzone);
        QCOMPARE(clamped.left.curve, 0.2);
    }

    void settingKeys()
    {
        Profile p;
        QVERIFY(p.setValue("right.curve", 2.0));
        QCOMPARE(p.value("right.curve"), 2.0);
        QVERIFY(p.setValue("left.shape", 2));
        QCOMPARE(p.left.shape, StickSettings::Cross);
        QVERIFY(p.setValue("left.shape", 9));
        QCOMPARE(p.left.shape, StickSettings::Custom);
        QVERIFY(!p.setValue("left.bogus", 1));
        QVERIFY(!p.setValue("nothing", 1));
    }

    void dragIsOneUndoStep()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.beginEdit();
        backend.setSetting("left.inner", 0.2);
        backend.setSetting("left.inner", 0.3);
        backend.endEdit();
        QCOMPARE(backend.setting("left.inner"), 0.3);
        QVERIFY(backend.canUndo());
        backend.undo();
        QCOMPARE(backend.setting("left.inner"), Presets::make("rocketleague").left.inner);
        QVERIFY(!backend.canUndo());
        backend.redo();
        QCOMPARE(backend.setting("left.inner"), 0.3);
    }

    void pressWithoutChangeLeavesNoUndo()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.beginEdit();
        backend.endEdit();
        QVERIFY(!backend.canUndo());
    }

    void settingsPersist()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("nested/config.json");
        {
            Backend backend(path, false);
            backend.change("right.outer", 0.8);
            backend.setActive(false);
        }
        Backend again(path, false);
        QCOMPARE(again.setting("right.outer"), 0.8);
        QCOMPARE(again.active(), false);
    }

    void resetIsUndoable()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.change("l2.inner", 0.3);
        backend.resetProfile();
        QCOMPARE(backend.profile(), Presets::make("rocketleague"));
        backend.undo();
        QCOMPARE(backend.setting("l2.inner"), 0.3);
    }

    void scanSkipsVirtualAndNonGamepads()
    {
        QTemporaryDir dir;
        QDir root(dir.path());
        root.mkpath("input");
        root.mkpath("devices/virtual/input/input9");
        root.mkpath("devices/pci/input/input3");
        root.mkpath("class");
        write(dir.filePath("devices/virtual/input/input9/name"), "Deadzone Xbox 360 Pad\n");
        write(dir.filePath("devices/pci/input/input3/name"), "Fancy Wireless Controller\n");
        // A DualShock 4's gamepad node, its motion sensors under the same
        // name, and a virtual pad with gamepad capabilities.
        const QByteArray gamepadKeys = "7fdb000000000000 0 0 0 0\n", gamepadAbs = "3003f\n";
        root.mkpath("devices/pci/input/input3/capabilities");
        write(dir.filePath("devices/pci/input/input3/capabilities/key"), gamepadKeys);
        write(dir.filePath("devices/pci/input/input3/capabilities/abs"), gamepadAbs);
        root.mkpath("devices/pci/input/input4/capabilities");
        write(dir.filePath("devices/pci/input/input4/name"), "Fancy Wireless Controller Motion Sensors\n");
        write(dir.filePath("devices/pci/input/input4/capabilities/key"), "0\n");
        write(dir.filePath("devices/pci/input/input4/capabilities/abs"), "3f\n");
        root.mkpath("devices/virtual/input/input9/capabilities");
        write(dir.filePath("devices/virtual/input/input9/capabilities/key"), gamepadKeys);
        write(dir.filePath("devices/virtual/input/input9/capabilities/abs"), gamepadAbs);
        for (const char *n : {"3", "4", "9"})
            root.mkpath(QString("class/event%1").arg(n));
        QFile::link(dir.filePath("devices/virtual/input/input9"), dir.filePath("class/event9/device"));
        QFile::link(dir.filePath("devices/pci/input/input3"), dir.filePath("class/event3/device"));
        QFile::link(dir.filePath("devices/pci/input/input4"), dir.filePath("class/event4/device"));
        write(dir.filePath("input/event9"), "");
        write(dir.filePath("input/event3"), "");
        write(dir.filePath("input/event4"), "");
        // Unreadable nodes are still listed, marked so the window can say why.
        QFile::setPermissions(dir.filePath("input/event3"), {});

        const auto pads = Gamepads::scan(dir.filePath("input"), dir.filePath("class"));
        QCOMPARE(pads.size(), 1);
        QCOMPARE(pads.first().name, QString("Fancy Wireless Controller"));
        // Root reads files whatever their permissions (CI runs as root).
        if (::geteuid() != 0)
            QVERIFY(!pads.first().readable);
    }

    void faceButtonRule()
    {
        QVERIFY(Gamepads::positionalFaceButtons("playstation"));
        QVERIFY(!Gamepads::positionalFaceButtons("xpad"));
    }

    void themeFallsBack()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }

    void themeReadsAccent()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        QFile colors(dir.path() + "/theme/colors.toml");
        QVERIFY(colors.open(QIODevice::WriteOnly));
        colors.write("accent = \"#112233\"\n");
        colors.close();

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
    }

    // ---- Tune by feel ----

    static QStringList questionIds(const Coach &coach)
    {
        QStringList ids;
        for (const QVariant &q : coach.questions())
            ids.append(q.toMap().value("id").toString());
        return ids;
    }

    void coachAsksOnlyWhatApplies()
    {
        Coach coach;
        coach.start();
        QCOMPARE(questionIds(coach), QStringList({"areas"}));
        QVERIFY(!coach.complete());
        coach.answer("areas", QStringList{"steering", "flips"});
        QCOMPARE(questionIds(coach), QStringList({"areas", "steering", "where", "flips"}));
        coach.answer("areas", QStringList{"creep"});
        QCOMPARE(questionIds(coach), QStringList({"areas"}));
        QVERIFY(coach.complete());
    }

    void coachNudgesAndHalvesOnReversal()
    {
        Profile profile;
        profile.left.curve = 1.0;
        const QHash<QString, double> game{{"steering", 1.3}, {"aerial", 1.3}, {"deadzone", 0.0}, {"dodge", 0.6}};
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"steering"});
        coach.answer("steering", "twitchy");
        coach.answer("where", "middle");
        coach.submit(profile, game, {});
        QCOMPARE(coach.stage(), Coach::Ready);
        QCOMPARE(coach.changes().size(), 1);
        QCOMPARE(coach.changes().first().key, QString("left.curve"));
        QCOMPARE(coach.changes().first().to, 1.3);   // Calmer: a full step up.
        QCOMPARE(coach.tips().size(), 1);
        QCOMPARE(coach.tips().first().key, QString("steering"));
        QCOMPARE(coach.tips().first().to, 1.1);

        profile.left.curve = 1.3;
        coach.beginRound(10, 0);
        coach.endRound();
        QCOMPARE(coach.stage(), Coach::FollowUp);
        QVERIFY(!coach.complete());
        coach.answer("overall", "better");
        coach.answer("steering", "slow");   // Overshot: the step halves.
        coach.answer("more", QStringList{"none"});
        coach.submit(profile, game, {});
        QCOMPARE(coach.scale("steering"), 0.5);
        QCOMPARE(coach.changes().first().to, 1.15);

        coach.beginRound(10, 0);
        coach.endRound();
        coach.answer("overall", "better");
        coach.answer("steering", "good");
        coach.answer("more", QStringList{"none"});
        coach.submit(profile, game, {});
        QCOMPARE(coach.stage(), Coach::Done);
        QVERIFY(coach.changes().isEmpty());
    }

    void coachUsesMeasuredDriftAndRevertsWorse()
    {
        Profile profile;
        profile.left.inner = 0.05;
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"creep"});
        Coach::Measured measured;
        measured.leftDrift = 0.07;
        coach.submit(profile, {}, measured);
        QCOMPARE(coach.changes().first().key, QString("left.inner"));
        QCOMPARE(coach.changes().first().to, 0.09);   // Just past the measured drift.

        coach.setBefore(profile.toJson());
        coach.beginRound(5, 100);
        QCOMPARE(coach.roundEnds(), qint64(400));
        coach.endRound();
        coach.answer("overall", "worse");
        coach.answer("creep", "still");
        coach.answer("more", QStringList{"boost"});
        QVERIFY(questionIds(coach).contains("boost"));
        coach.answer("boost", "still");
        coach.submit(profile, {}, {});
        QVERIFY(coach.revert());
        QCOMPARE(coach.scale("creep"), 0.5);
        QCOMPARE(coach.active(), QStringList({"creep", "boost"}));
    }

    void coachRoundTrips()
    {
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"aerial"});
        coach.answer("aerial", "slow");
        coach.submit(Profile(), {{"aerial", 1.2}}, {});
        coach.setProfiles("Default", "Trial: Default");
        const Coach back = Coach::fromJson(coach.toJson());
        QCOMPARE(back.stage(), Coach::Ready);
        QCOMPARE(back.trialName(), QString("Trial: Default"));
        QCOMPARE(back.tips().size(), 1);
        QCOMPARE(back.tips().first().to, 1.4);
        QCOMPARE(back.toJson(), coach.toJson());
    }

    void coachUnderstandsPlainWords()
    {
        Coach coach;
        coach.start();
        QVariantMap a = coach.understand("Turning feels twitchy halfway through the push, and I keep flipping by accident.");
        QCOMPARE(a.value("areas").toStringList(), QStringList({"steering", "flips"}));
        QCOMPARE(a.value("steering").toString(), QString("twitchy"));
        QCOMPARE(a.value("where").toString(), QString("middle"));
        QCOMPARE(a.value("flips").toString(), QString("accidental"));
        QVERIFY(!a.value("understood").toStringList().isEmpty());

        // Air on its own takes the feel; a negation does not count.
        a = coach.understand("air rolls are too slow but steering is not twitchy");
        QCOMPARE(a.value("aerial").toString(), QString("slow"));
        QVERIFY(!a.value("areas").toStringList().contains("steering"));

        a = coach.understand("the car drifts on its own and boost never reaches full");
        QCOMPARE(a.value("areas").toStringList(), QStringList({"creep", "boost"}));
        QVERIFY(coach.understand("i like pizza").value("understood").toStringList().isEmpty());
        // A denied problem is not a problem, apostrophe or not.
        QVERIFY(!coach.understand("i dont accidentally flip or anything").value("areas").toStringList().contains("flips"));
        QVERIFY(!coach.understand("I don't accidentally flip").value("areas").toStringList().contains("flips"));
        // "deadzone" is not "dead", and "repair" is not "air".
        a = coach.understand("the deadzone is too small, the car drifts");
        QCOMPARE(a.value("areas").toStringList(), QStringList({"creep"}));
        QVERIFY(!coach.understand("small fixes after a repair").value("areas").toStringList().contains("aerial"));

        // Applying fills in the choices, unlocking follow-on questions.
        coach.applyAnswers(coach.understand("steering is sluggish near the edge"));
        QCOMPARE(coach.answers().value("steering").toString(), QString("slow"));
        QCOMPARE(coach.answers().value("where").toString(), QString("edge"));
        QVERIFY(coach.complete());
    }

    void coachUnderstandsFollowUps()
    {
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"steering"});
        coach.answer("steering", "twitchy");
        coach.answer("where", "middle");
        coach.submit(Profile(), {}, {});
        coach.beginRound(5, 0);
        coach.endRound();
        const QVariantMap a = coach.understand("Better overall, steering is good now, but my small corrections get ignored");
        QCOMPARE(a.value("overall").toString(), QString("better"));
        QCOMPARE(a.value("steering").toString(), QString("good"));
        QCOMPARE(a.value("more").toStringList(), QStringList({"small"}));
        // Nonsense from anywhere never becomes an answer.
        QVERIFY(coach.validAnswers({{"overall", "amazing"}, {"bogus", "x"}}).isEmpty());
    }

    void coachReadsThePlayersOwnWords()
    {
        // Real descriptions from a play test, round 1 on air control.
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"aerial"});
        coach.answer("aerial", "slow");
        coach.submit(Profile(), {{"aerial", 1.3}}, {});
        coach.beginRound(10, 0);
        coach.endRound();

        QVariantMap a = coach.understand(
            "i dont accidentally flip or anything. but i feel liek its slow. i want it fast but i dont want to overshoot. "
            "i do kinda like the slowness though but i just which it was a little more responsive. i wish i can also air "
            "roll a little bit faster with this type of slowness. and i feel like it only gest faster when im "
            "non-airrolling controlling my car in the air at the end of the turn, like when i do a 360 or something like that");
        QCOMPARE(a.value("aerial").toString(), QString("slow"));
        QCOMPARE(a.value("steering").toString(), QString("slow"));
        QCOMPARE(a.value("more").toStringList(), QStringList({"steering"}));
        QVERIFY(!a.value("more").toStringList().contains("flips"));

        a = coach.understand("now after i flip the car, it feels like its over air rolling");
        QCOMPARE(a.value("aerial").toString(), QString("twitchy"));
    }

    void coachAsksOllamaOnlyWhenAllowed()
    {
        // A stand-in for Ollama that answers with one good and one bogus answer.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray request;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                request += socket->readAll();
                const qsizetype end = request.indexOf("\r\n\r\n");
                const QRegularExpressionMatch length = QRegularExpression("Content-Length: (\\d+)", QRegularExpression::CaseInsensitiveOption).match(request);
                if (end < 0 || !length.hasMatch() || request.size() - end - 4 < length.captured(1).toInt())
                    return;
                const QByteArray body = QJsonDocument(QJsonObject{{"response", R"({"areas":["aerial"],"aerial":"twitchy","bogus":"x"})"}}).toJson();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.setOllamaUrl(QString("http://127.0.0.1:%1").arg(server.serverPort()));
        backend.coachStart();
        // Off by default: the built-in reader, and no request at all.
        backend.coachDescribe("steering is sluggish");
        QCOMPARE(backend.coach().value("answers").toMap().value("steering").toString(), QString("slow"));
        QVERIFY(request.isEmpty());

        backend.setCoachOllama(true);
        backend.coachStart();
        backend.coachDescribe("it feels floaty in the air");
        QTRY_COMPARE(backend.coach().value("answers").toMap().value("aerial").toString(), QString("twitchy"));
        QVERIFY(!backend.coach().value("answers").toMap().contains("bogus"));
        QVERIFY(request.contains("\"keep_alive\":0"));
        QVERIFY(request.contains("floaty in the air"));

        // Ollama gone: the built-in reader answers, and says so.
        server.close();
        backend.coachStart();
        backend.coachDescribe("the car drifts on its own");
        QTRY_VERIFY(!backend.coach().value("thinking").toBool());
        QVERIFY(backend.coach().value("note").toString().contains("built-in"));
        QCOMPARE(backend.coach().value("answers").toMap().value("areas").toStringList(), QStringList({"creep"}));
    }

    void smallLiveChangesStillShow()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        QSignalSpy drawn(&backend, &Backend::liveChanged);
        LiveState state;
        state.leftRaw = {0.2, 0};
        backend.previewLive(state);
        QTRY_VERIFY(drawn.count() >= 1);
        drawn.clear();
        // Creeping by less than a pixel is not drawn at once, but within a second.
        state.leftRaw = {0.205, 0};
        backend.previewLive(state);
        QCOMPARE(drawn.count(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(drawn.count() == 1, 2000);
        QCOMPARE(backend.leftRaw().x(), 0.205);
    }

    void coachFollowsRenamesAndKeepsWork()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const int count = backend.profileNames().size();
        backend.coachStart();
        backend.coachAnswer("areas", QStringList{"boost"});
        backend.coachSubmit();
        const double tuned = backend.profile().r2.outer;
        // Renaming the trial keeps its work.
        backend.renameProfile("My trial");
        QCOMPARE(backend.coach().value("trial").toString(), QString("My trial"));
        // The normal profile gone: keeping saves the trial instead of losing it.
        const QString base = backend.coach().value("base").toString();
        backend.selectProfile(backend.profileNames().indexOf(base));
        backend.deleteProfile();
        backend.coachFinish("keep");
        QCOMPARE(backend.profileNames().size(), count);
        QVERIFY(std::any_of(backend.profiles().cbegin(), backend.profiles().cend(),
                            [&](const Profile &p) { return qFuzzyCompare(p.r2.outer, tuned); }));
    }

    void coachNeverStallsWithNothingToNudge()
    {
        Profile profile;
        profile.left.curve = 1.0;
        profile.left.outer = 1.0;
        profile.left.anti = 0.0;
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"steering"});
        coach.answer("steering", "uneven");
        coach.answer("where", "middle");
        coach.submit(profile, {}, {});
        // Straight curve, full outer edge, no anti-deadzone: nothing left to try.
        QCOMPARE(coach.stage(), Coach::Done);

        profile.left.outer = 0.9;
        coach.start();
        coach.answer("areas", QStringList{"steering"});
        coach.answer("steering", "uneven");
        coach.answer("where", "middle");
        coach.submit(profile, {}, {});
        QCOMPARE(coach.changes().first().key, QString("left.outer"));   // The fallback lever.
    }

    void coachRoundWaitsForASessionCheck()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.coachStart();
        backend.coachAnswer("areas", QStringList{"boost"});
        backend.coachSubmit();
        backend.startSession(10);
        backend.coachBeginRound(5);
        QCOMPARE(backend.coach().value("stage").toString(), QString("ready"));
        QCOMPARE(backend.sessionDuration(), 600);   // The check's own length, untouched.
    }

    void coachIgnoresALateOllamaReply()
    {
        // A stand-in that takes a moment to answer, like a model loading.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            QTimer::singleShot(300, socket, [socket] {
                const QByteArray body = QJsonDocument(QJsonObject{{"response", R"({"areas":["creep"]})"}}).toJson();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.setOllamaUrl(QString("http://127.0.0.1:%1").arg(server.serverPort()));
        backend.setCoachOllama(true);
        backend.coachStart();
        backend.coachDescribe("the car drifts");
        QVERIFY(backend.coach().value("thinking").toBool());
        backend.coachStart();   // Started over while it was thinking.
        QTest::qWait(900);
        QVERIFY(backend.coach().value("answers").toMap().isEmpty());
        QVERIFY(!backend.coach().value("thinking").toBool());
    }

    void tuneHistoryKeepsEveryEnding()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const QString base = backend.profile().name;
        const double normalBoost = backend.profile().r2.outer;
        auto tune = [&] {
            backend.coachStart();
            backend.coachAnswer("areas", QStringList{"boost"});
            backend.coachSubmit();
            backend.coachBeginRound(5);
            backend.coachStopRound();
        };

        // Discarded by accident: still in the history, and the result comes back.
        tune();
        const double tuned = backend.profile().r2.outer;
        backend.coachFinish("discard");
        QCOMPARE(backend.tuneHistory().size(), 1);
        QVariantMap entry = backend.tuneHistory().first().toMap();
        QCOMPARE(entry.value("how").toString(), QString("discard"));
        QCOMPARE(entry.value("rounds").toInt(), 1);
        QCOMPARE(entry.value("changes").toList().size(), 1);
        QCOMPARE(backend.profile().r2.outer, normalBoost);
        backend.restoreTune(0, "after");
        QVERIFY(backend.profile().name.contains("tune"));
        QCOMPARE(backend.profile().r2.outer, tuned);

        // Kept, then regretted: the settings from before come back too.
        backend.selectProfile(backend.profileNames().indexOf(base));
        tune();
        backend.coachFinish("keep");
        QCOMPARE(backend.tuneHistory().size(), 2);
        QCOMPARE(backend.tuneHistory().first().toMap().value("how").toString(), QString("keep"));
        backend.restoreTune(0, "before");
        QVERIFY(backend.profile().name.contains("before tune"));
        QCOMPARE(backend.profile().r2.outer, normalBoost);

        // The history survives a restart, and entries can be removed.
        Backend again(dir.filePath("config.json"), false);
        QCOMPARE(again.tuneHistory().size(), 2);
        again.deleteTune(0);
        QCOMPARE(again.tuneHistory().size(), 1);
    }

    void coachJustMeasures()
    {
        Profile profile;
        profile.left.inner = 0.05;
        Coach coach;
        coach.startMeasure();
        QCOMPARE(coach.stage(), Coach::Ready);
        QCOMPARE(coach.mode(), QString("measure"));
        coach.beginRound(5, 0);
        coach.setMeasured({QVariantMap{{"text", "Left stick: raise the deadzone to 9%"}, {"why", "It rests at 7%."},
                                       {"settings", QVariantMap{{"left.inner", 0.09}}}}});
        coach.endRound();
        // The trial is still the normal profile: nothing to compare yet.
        QVERIFY(!questionIds(coach).contains("overall"));
        QVERIFY(questionIds(coach).contains("more"));
        coach.answer("more", QStringList{"none"});
        coach.pickMeasured(0, true);
        coach.submit(profile, {}, {});
        QCOMPARE(coach.stage(), Coach::Ready);
        QCOMPARE(coach.changes().size(), 1);
        QCOMPARE(coach.changes().first().to, 0.09);
        QVERIFY(coach.measured().isEmpty());

        // Now it differs, so the next follow-up compares.
        profile.left.inner = 0.09;
        coach.beginRound(5, 0);
        coach.setMeasured({QVariantMap{{"text", "x"}, {"why", "y"}, {"settings", QVariantMap{{"left.inner", 0.1}}}}});
        coach.endRound();
        QVERIFY(questionIds(coach).contains("overall"));
        coach.answer("overall", "better");
        coach.answer("more", QStringList{"none"});
        coach.submit(profile, {}, {});   // Nothing ticked, nothing new: done.
        QCOMPARE(coach.stage(), Coach::Done);
    }

    void coachMeasuredBeatsAFeelNudge()
    {
        Profile profile;
        profile.left.inner = 0.08;
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"small"});
        coach.answer("where", "start");
        coach.submit(profile, {}, {});
        coach.beginRound(5, 0);
        coach.setMeasured({QVariantMap{{"text", "Left stick: raise the deadzone to 10%"}, {"why", "It rests at 8%."},
                                       {"settings", QVariantMap{{"left.inner", 0.10}}}}});
        coach.endRound();
        coach.answer("overall", "same");
        coach.answer("small", "ignored");   // Feel says smaller...
        coach.answer("more", QStringList{"none"});
        coach.pickMeasured(0, true);        // ...the stick says it drifts.
        coach.submit(profile, {}, {});
        bool found = false;
        for (const Coach::Change &c : coach.changes())
            if (c.key == "left.inner") {
                QCOMPARE(c.to, 0.10);
                found = true;
            }
        QVERIFY(found);
    }

    void justMeasureIsRememberedToo()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const int count = backend.profileNames().size();
        backend.coachMeasure();
        QCOMPARE(backend.profileNames().size(), count + 1);
        QVERIFY(backend.profile().name.startsWith("Trial: "));
        backend.coachBeginRound(5);
        backend.coachStopRound();
        QCOMPARE(backend.coach().value("stage").toString(), QString("followup"));
        backend.coachAnswer("more", QStringList{"none"});
        backend.coachSubmit();
        QCOMPARE(backend.coach().value("stage").toString(), QString("done"));
        backend.coachFinish("discard");
        QCOMPARE(backend.profileNames().size(), count);
        QCOMPARE(backend.tuneHistory().first().toMap().value("mode").toString(), QString("measure"));
    }

    void coachTrialLeavesTheNormalProfileAlone()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const Profile normal = backend.profile();
        const int count = backend.profileNames().size();
        backend.coachStart();
        backend.coachAnswer("areas", QStringList{"boost"});
        backend.coachSubmit();
        QCOMPARE(backend.profileNames().size(), count + 1);
        QVERIFY(backend.profile().name.startsWith("Trial: "));
        QVERIFY(backend.profile().r2.outer < normal.r2.outer);
        QCOMPARE(backend.profiles().first(), normal);

        backend.coachBeginRound(5);
        QVERIFY(backend.recording());
        backend.coachStopRound();
        QCOMPARE(backend.coach().value("stage").toString(), QString("followup"));

        // Kept: the normal profile takes the trial's settings, the trial goes.
        const double tuned = backend.profile().r2.outer;
        backend.coachFinish("keep");
        QCOMPARE(backend.profileNames().size(), count);
        QCOMPARE(backend.profile().name, normal.name);
        QCOMPARE(backend.profile().r2.outer, tuned);
        QCOMPARE(backend.coach().value("stage").toString(), QString("idle"));
    }

    void coachDiscardPutsEverythingBack()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        const QList<Profile> before = backend.profiles();
        backend.coachStart();
        backend.coachAnswer("areas", QStringList{"steering"});
        backend.coachAnswer("steering", "slow");
        backend.coachAnswer("where", "edge");
        backend.coachSubmit();
        QVERIFY(backend.profiles() != before);
        backend.coachFinish("discard");
        QCOMPARE(backend.profiles(), before);
    }

    // ---- Exact boundaries ----

    void percentsRoundUpWithoutFloatError()
    {
        QCOMPARE(Curves::ceilPercent(0.07 + 0.02), 0.09);   // Was 0.10 before the fix.
        QCOMPARE(Curves::ceilPercent(0.0901), 0.10);
        QCOMPARE(Curves::ceilPercent(0.0), 0.0);
        QCOMPARE(Curves::ceilPercent(0.5), 0.5);
        QCOMPARE(Curves::ceilPercent(0.123), 0.13);
    }

    void stickEdgesAreExact()
    {
        StickSettings s;
        s.inner = 0.1;
        s.outer = 0.9;
        s.anti = 0.2;
        QCOMPARE(Curves::stick({0.1, 0}, s), QPointF(0, 0));          // On the deadzone's edge: nothing.
        QVERIFY(Curves::stick({0.1001, 0}, s).x() >= 0.2 - 1e-9);    // Just past it: the anti-deadzone at once.
        QVERIFY(std::abs(Curves::stick({0.9, 0}, s).x() - 1.0) < 1e-9);   // The outer edge is full.
        QVERIFY(std::abs(Curves::stick({1.0, 0}, s).x() - 1.0) < 1e-9);   // Past it stays full.
        QCOMPARE(Curves::stick({0, 0}, s), QPointF(0, 0));
    }

    void triggerEdgesAreExact()
    {
        TriggerSettings t;
        t.inner = 0.1;
        t.outer = 0.8;
        QCOMPARE(Curves::trigger(0.1, t), 0.0);
        QVERIFY(Curves::trigger(0.1001, t) > 0);
        QCOMPARE(Curves::trigger(0.8, t), 1.0);
        QCOMPARE(Curves::trigger(1.0, t), 1.0);
        QCOMPARE(Curves::trigger(0.0, t), 0.0);
    }

    void capsHoldAtTheirLimits()
    {
        Profile p;
        QVERIFY(p.setValue("left.inner", 0.5));
        QCOMPARE(p.left.inner, 0.5);                 // Exactly the cap is allowed.
        QVERIFY(p.setValue("left.inner", 0.5000001));
        QCOMPARE(p.left.inner, Curves::maxDeadzone);
        QVERIFY(p.setValue("left.inner", -0.1));
        QCOMPARE(p.left.inner, 0.0);
    }

    void redrawThresholdIsInclusive()
    {
        LiveState a, b;
        b.leftRaw = {0.012, 0};
        QVERIFY(Backend::visiblyDifferent(a, b));
        b.leftRaw = {0.0119, 0};
        QVERIFY(!Backend::visiblyDifferent(a, b));
    }

    void coachStepsStopShrinking()
    {
        // Answering back and forth forever still nudges by a quarter step.
        Profile profile;
        Coach coach;
        coach.start();
        coach.answer("areas", QStringList{"steering"});
        coach.answer("steering", "twitchy");
        coach.answer("where", "middle");
        coach.submit(profile, {}, {});
        for (int i = 0; i < 8; ++i) {
            coach.beginRound(5, 0);
            coach.endRound();
            coach.answer("overall", "same");
            coach.answer("steering", i % 2 ? "twitchy" : "slow");
            coach.answer("more", QStringList{"none"});
            coach.submit(profile, {}, {});
        }
        QCOMPARE(coach.scale("steering"), 0.25);
        QCOMPARE(coach.stage(), Coach::Ready);
    }

    void restingJitterDoesNotRedraw()
    {
        LiveState rest;
        rest.leftRaw = {-0.020, -0.020};
        LiveState flicker = rest;
        flicker.leftRaw = {-0.012, -0.012};   // One step of a 0..255 stick.
        QVERIFY(!Backend::visiblyDifferent(rest, flicker));
        LiveState moved = rest;
        moved.leftRaw = {0.05, -0.020};
        QVERIFY(Backend::visiblyDifferent(rest, moved));
        LiveState pressed = rest;
        pressed.buttons = 1;
        QVERIFY(Backend::visiblyDifferent(rest, pressed));
        // A rate that wobbles around 250 a second stays put.
        LiveState steady = rest, wobble = rest, faster = rest;
        steady.rate = 250;
        wobble.rate = 247.6;
        faster.rate = 1000;
        QVERIFY(!Backend::visiblyDifferent(steady, wobble));
        QVERIFY(Backend::visiblyDifferent(steady, faster));
        // The last tiny step onto a full trigger still shows.
        LiveState almost = rest, full = rest;
        almost.r2Out = 0.995;
        full.r2Out = 1.0;
        QVERIFY(Backend::visiblyDifferent(almost, full));
    }

    void windowLockKeepsOneWindow()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("window.lock");
        QVERIFY(!WindowLock::held(path));
        const int first = WindowLock::acquire(path, 0);
        QVERIFY(first >= 0);
        QVERIFY(WindowLock::held(path));
        // A second window gives up after its wait.
        QCOMPARE(WindowLock::acquire(path, 100), -1);
        // Once the first window is gone, the lock is free again.
        ::close(first);
        QVERIFY(!WindowLock::held(path));
        const int second = WindowLock::acquire(path, 0);
        QVERIFY(second >= 0);
        ::close(second);
    }

    void serviceYieldsWithoutChangingSettings()
    {
        QTemporaryDir dir;
        Backend backend(dir.filePath("config.json"), false);
        backend.setActive(true);
        backend.setOnlyWhileGame(false);
        QVERIFY(backend.remapping());
        backend.setYielding(true);
        QVERIFY(!backend.remapping());
        QVERIFY(backend.active());
        backend.setYielding(false);
        QVERIFY(backend.remapping());
    }

    void themeOmarchyFollowsTheDesktopPalette()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        QFile colors(dir.path() + "/theme/colors.toml");
        QVERIFY(colors.open(QIODevice::WriteOnly));
        colors.write("accent = \"#b26ac6\"\nbackground = \"#0d0a11\"\nforeground = \"#e3dcda\"\n");
        colors.close();

        Theme theme(dir.path(), nullptr, {}, dir.filePath("appearance.json"));
        QCOMPARE(theme.name(), QString("omarchy"));
        QCOMPARE(theme.background(), QString("#0d0a11"));
        QCOMPARE(theme.text(), QString("#e3dcda"));
        QVERIFY(!theme.light());
        // Cards sit just above the background, and text shades step down.
        QVERIFY(QColor(theme.surface()).lightness() > QColor(theme.background()).lightness());
        QVERIFY(QColor(theme.muted()).lightness() < QColor(theme.textSecondary()).lightness());
    }

    void themePresetsSwitchAndPersist()
    {
        QTemporaryDir dir;
        const QString settings = dir.filePath("appearance.json");
        {
            Theme theme(dir.path(), nullptr, {}, settings);
            QSignalSpy changed(&theme, &Theme::changed);
            theme.setName("paper");
            QCOMPARE(changed.count(), 1);
            QVERIFY(theme.light());
            QCOMPARE(theme.accent(), QString("#2563eb"));
            theme.setParticles(false);
            // Without particles, cards are solid.
            QCOMPARE(QColor(theme.card()).alpha(), 255);
            theme.setAnimations(false);
            theme.setName("not-a-theme");
            QCOMPARE(theme.name(), QString("omarchy"));
            theme.setName("ember");
            QCOMPARE(theme.buddy(), QString("car"));
            theme.setBuddy("cat");
            theme.setBuddy("dragon");
            QCOMPARE(theme.buddy(), QString("none"));
            theme.setBuddy("dog");
        }
        Theme again(dir.path(), nullptr, {}, settings);
        QCOMPARE(again.name(), QString("ember"));
        QVERIFY(!again.animations());
        QVERIFY(!again.particles());
        QCOMPARE(again.themes().size(), 12);
        QCOMPARE(again.buddy(), QString("dog"));
    }

    void themeFollowsHyprlandRounding()
    {
        QTemporaryDir dir;
        const QString response = dir.filePath("response.json"), command = dir.filePath("hyprctl");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(write(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n"));
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(write(response, "{\"int\":0}"));

        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        QVERIFY(write(response, "{\"int\":6}"));
        QTRY_COMPARE(theme.radius(), 6);
    }

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "pt-BR\n");
        write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})");
        write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})");

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorPicksPluralForms()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "ru\n");
        write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"}})");
        write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})");

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        QCOMPARE(Translator::pluralCategory("ar", 11), QString("many"));
        QCOMPARE(Translator::pluralCategory("ja", 1), QString("other"));
    }

private:
    static void write(const QString &path, const QByteArray &contents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }
};

QTEST_MAIN(DeadzoneTests)
#include "deadzone_tests.moc"
