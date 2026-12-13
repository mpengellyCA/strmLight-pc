// StrmQt fork: the keyboard and mouse as a remote for StrmQt (remotenav.h).
#include "remotenav.h"

#include <QTest>

#include <utility>
#include <vector>

using StrmQt::RemoteNav;

class RemoteNavTest : public QObject
{
    Q_OBJECT

    std::vector<std::pair<QString, bool>> m_Sent;

    RemoteNav nav()
    {
        m_Sent.clear();
        return RemoteNav([this](const QString& action, bool repeat) { m_Sent.emplace_back(action, repeat); });
    }

    QStringList actions() const
    {
        QStringList out;
        for (const auto& sent : m_Sent) {
            out << sent.first;
        }
        return out;
    }

    // A stand-in scancode for a key.
    static int key(const QString& name) { return int(qHash(name) & 0xffff); }

    // Runs the repeat clock from `from` to `to` a millisecond at a time.
    static void runClock(RemoteNav& n, qint64 from, qint64 to)
    {
        for (qint64 t = from; t <= to; ++t) {
            n.tick(t);
        }
    }

private slots:
    void keysMapAsStrmQtBindsThem()
    {
        QCOMPARE(RemoteNav::actionForKey("Up", false), QString("nav.up"));
        QCOMPARE(RemoteNav::actionForKey("Down", false), QString("nav.down"));
        QCOMPARE(RemoteNav::actionForKey("Left", false), QString("nav.left"));
        QCOMPARE(RemoteNav::actionForKey("Right", false), QString("nav.right"));
        QCOMPARE(RemoteNav::actionForKey("Return", false), QString("nav.select"));
        QCOMPARE(RemoteNav::actionForKey("Keypad Enter", false), QString("nav.select"));
        QCOMPARE(RemoteNav::actionForKey("Space", false), QString("nav.select"));
        QCOMPARE(RemoteNav::actionForKey("Escape", false), QString("nav.back"));
        QCOMPARE(RemoteNav::actionForKey("Backspace", false), QString("nav.back"));
        QCOMPARE(RemoteNav::actionForKey("AC Back", false), QString("nav.back"));
        QCOMPARE(RemoteNav::actionForKey("PageUp", false), QString("nav.pageUp"));
        QCOMPARE(RemoteNav::actionForKey("PageDown", false), QString("nav.pageDown"));
        QCOMPARE(RemoteNav::actionForKey("M", false), QString("app.toggleMenu"));
        QCOMPARE(RemoteNav::actionForKey("Menu", false), QString("nav.contextMenu"));
        QCOMPARE(RemoteNav::actionForKey("Application", false), QString("nav.contextMenu"));
        QCOMPARE(RemoteNav::actionForKey("AC Home", false), QString("app.home"));
        QCOMPARE(RemoteNav::actionForKey("K", false), QString("player.togglePause"));
        QCOMPARE(RemoteNav::actionForKey("AudioPlay", false), QString("player.togglePause"));
        QCOMPARE(RemoteNav::actionForKey("J", false), QString("player.seekBackward"));
        QCOMPARE(RemoteNav::actionForKey("L", false), QString("player.seekForward"));
        QCOMPARE(RemoteNav::actionForKey("AudioRewind", false), QString("player.seekBackward"));
        QCOMPARE(RemoteNav::actionForKey("AudioFastForward", false), QString("player.seekForward"));
        QCOMPARE(RemoteNav::actionForKey("AudioNext", false), QString("player.next"));
        QCOMPARE(RemoteNav::actionForKey("AudioPrev", false), QString("player.previous"));
        QCOMPARE(RemoteNav::actionForKey("AudioStop", false), QString("player.stop"));
        // Keyboard Home is StrmQt's "first item", not its home screen.
        QVERIFY(RemoteNav::actionForKey("Home", false).isEmpty());
        QVERIFY(RemoteNav::actionForKey("Q", false).isEmpty());
        // Ctrl+K is StrmQt's command palette, not play/pause: with a modifier, nothing.
        QVERIFY(RemoteNav::actionForKey("K", true).isEmpty());
        QVERIFY(RemoteNav::actionForKey("Up", true).isEmpty());
    }

    void aKeyIsOnePressAndEveryKeyIsTaken()
    {
        RemoteNav n = nav();
        QVERIFY(n.keyDown(key("Return"), "Return", false, 0));
        QVERIFY(n.keyUp(key("Return"), 10));
        // Not a StrmQt key: still taken, so it never lands on the host's desktop.
        QVERIFY(n.keyDown(key("Q"), "Q", false, 20));
        QVERIFY(n.keyUp(key("Q"), 30));
        runClock(n, 0, 2000);
        QCOMPARE(m_Sent.size(), size_t(1));
        QCOMPARE(m_Sent[0], std::make_pair(QString("nav.select"), false));
    }

    void aHeldArrowRepeatsOnStrmQtsLadder()
    {
        RemoteNav n = nav();
        n.keyDown(key("Down"), "Down", false, 0);
        QCOMPARE(n.msUntilDue(0), RemoteNav::kRepeatDelayMs);
        runClock(n, 0, RemoteNav::kRepeatDelayMs - 1);
        QCOMPARE(m_Sent.size(), size_t(1)); // a flick stays one step
        QCOMPARE(m_Sent[0], std::make_pair(QString("nav.down"), false));
        n.tick(RemoteNav::kRepeatDelayMs);
        QCOMPARE(m_Sent.size(), size_t(2));
        QCOMPARE(m_Sent[1], std::make_pair(QString("nav.down"), true));
        // Then every 90 ms, and every 38 ms after the first six steps.
        qint64 t = RemoteNav::kRepeatDelayMs;
        for (int i = 0; i < RemoteNav::kStepsBeforeAccel; ++i) {
            QCOMPARE(n.msUntilDue(t), RemoteNav::kRepeatFastMs);
            t += RemoteNav::kRepeatFastMs;
            n.tick(t);
        }
        QCOMPARE(n.msUntilDue(t), RemoteNav::kRepeatFastestMs);
        const size_t held = m_Sent.size();
        n.keyUp(key("Down"), t + 1);
        QCOMPARE(n.msUntilDue(t + 1), -1);
        runClock(n, t + 1, t + 2000);
        QCOMPARE(m_Sent.size(), held);
    }

    void selectAndMenuDoNotRepeat()
    {
        RemoteNav n = nav();
        n.keyDown(key("Return"), "Return", false, 0);
        n.keyDown(key("M"), "M", false, 5);
        QCOMPARE(n.msUntilDue(5), -1);
        runClock(n, 0, 3000);
        QCOMPARE(actions(), QStringList({"nav.select", "app.toggleMenu"}));
    }

    void theNewestHeldDirectionWinsAndReleasingTheOldOneDoesNotStopIt()
    {
        RemoteNav n = nav();
        n.keyDown(key("Down"), "Down", false, 0);
        n.keyDown(key("Right"), "Right", false, 100);
        n.keyUp(key("Down"), 150);
        runClock(n, 100, 100 + RemoteNav::kRepeatDelayMs);
        QCOMPARE(actions(), QStringList({"nav.down", "nav.right", "nav.right"}));
    }

    void losingFocusLetsGoOfAHeldKey()
    {
        RemoteNav n = nav();
        n.keyDown(key("Up"), "Up", false, 0);
        n.releaseAll();
        runClock(n, 0, 2000);
        QCOMPARE(actions(), QStringList({"nav.up"}));
    }

    void theMouseIsAStickThatStepsAlongTheDominantAxis()
    {
        RemoteNav n = nav();
        // Under a step's travel: nothing.
        QVERIFY(n.mouseMotion(RemoteNav::kMouseStepPx - 1, 0, 0));
        QVERIFY(m_Sent.empty());
        // Across it: one step right, and each further stretch is another.
        n.mouseMotion(1, 0, 10);
        QCOMPARE(m_Sent.size(), size_t(1));
        QCOMPARE(m_Sent[0], std::make_pair(QString("nav.right"), false));
        n.mouseMotion(RemoteNav::kMouseStepPx, 0, 20);
        QCOMPARE(m_Sent.size(), size_t(2));
        QCOMPARE(m_Sent[1], std::make_pair(QString("nav.right"), true));
        n.mouseMotion(0, -RemoteNav::kMouseStepPx * 3, 300); // a new gesture, upward
        QCOMPARE(actions(), QStringList({"nav.right", "nav.right", "nav.up", "nav.up", "nav.up"}));
        QCOMPARE(m_Sent[2].second, false);
    }

    void aDiagonalIsOneDirectionNotTwo()
    {
        RemoteNav n = nav();
        // Equal travel both ways is inside the wedge: no step at all.
        n.mouseMotion(RemoteNav::kMouseStepPx * 2, RemoteNav::kMouseStepPx * 2, 0);
        QVERIFY(m_Sent.empty());
        // Down leading by more than 1.5×: down only.
        n = nav();
        n.mouseMotion(RemoteNav::kMouseStepPx / 2, RemoteNav::kMouseStepPx, 0);
        QCOMPARE(actions(), QStringList({"nav.down"}));
    }

    void aSlowDriftNeverAddsUpToAStep()
    {
        RemoteNav n = nav();
        for (int i = 0; i < 20; ++i) {
            n.mouseMotion(RemoteNav::kMouseStepPx / 4, 0, qint64(i) * (RemoteNav::kMouseIdleMs + 1));
        }
        QVERIFY(m_Sent.empty());
    }

    void theButtonsAreAAndB()
    {
        RemoteNav n = nav();
        QVERIFY(n.mouseButton(RemoteNav::MouseButton::Left, true, 0));
        QVERIFY(n.mouseButton(RemoteNav::MouseButton::Left, false, 10));
        n.mouseButton(RemoteNav::MouseButton::Right, true, 20);
        n.mouseButton(RemoteNav::MouseButton::Right, false, 30);
        n.mouseButton(RemoteNav::MouseButton::Middle, true, 40);
        n.mouseButton(RemoteNav::MouseButton::Back, true, 50);
        QVERIFY(n.mouseButton(RemoteNav::MouseButton::Forward, true, 60));
        QCOMPARE(actions(), QStringList({"nav.select", "nav.back", "app.toggleMenu", "nav.back"}));
    }

    void theWheelStepsAndASpinIsOnePressThenRepeats()
    {
        RemoteNav n = nav();
        QVERIFY(n.mouseWheel(0, -1, 0));
        n.mouseWheel(0, -2, 50);
        n.mouseWheel(0, 1, 1000);
        n.mouseWheel(1, 0, 2000);
        n.mouseWheel(-1, 0, 3000);
        QCOMPARE(actions(), QStringList({"nav.down", "nav.down", "nav.down", "nav.up", "nav.right", "nav.left"}));
        QCOMPARE(m_Sent[0].second, false);
        QCOMPARE(m_Sent[1].second, true);
        QCOMPARE(m_Sent[3].second, false);
    }

    void passthroughTakesNothing()
    {
        RemoteNav n = nav();
        n.toggleMode();
        QCOMPARE(n.mode(), RemoteNav::Mode::Passthrough);
        QVERIFY(!n.keyDown(key("Up"), "Up", false, 0));
        QVERIFY(!n.keyUp(key("Up"), 10));
        QVERIFY(!n.mouseMotion(500, 0, 20));
        QVERIFY(!n.mouseButton(RemoteNav::MouseButton::Left, true, 30));
        QVERIFY(!n.mouseWheel(0, 1, 40));
        runClock(n, 0, 2000);
        QVERIFY(m_Sent.empty());
        n.toggleMode();
        QCOMPARE(n.mode(), RemoteNav::Mode::Nav);
    }

    void switchingToPassthroughLetsGoOfAHeldKey()
    {
        RemoteNav n = nav();
        n.keyDown(key("Up"), "Up", false, 0);
        n.setMode(RemoteNav::Mode::Passthrough);
        runClock(n, 0, 2000);
        QCOMPARE(actions(), QStringList({"nav.up"}));
        // Its release, arriving now, is not Sunshine's either: no key-up for a
        // key-down it never saw. Taken.
        QVERIFY(n.keyUp(key("Up"), 2001));
    }
    void aStaleTakenKeyNeverSwallowsAPassthroughRelease()
    {
        RemoteNav n = nav();
        n.keyDown(key("Up"), "Up", false, 0);
        // Its release is lost (focus went elsewhere).
        n.releaseAll();
        n.setMode(RemoteNav::Mode::Passthrough);
        QVERIFY(!n.keyDown(key("Up"), "Up", false, 100));
        QVERIFY(!n.keyUp(key("Up"), 110));
    }

    void aKeyIsTrackedByItsScancodeNotItsName()
    {
        RemoteNav n = nav();
        // Pressed under one layout, released under another (Alt+Shift).
        n.keyDown(30, QString::fromUtf8("Ф"), false, 0);
        n.setMode(RemoteNav::Mode::Passthrough);
        QVERIFY(n.keyUp(30, 10));
    }

    void aKeyWithAModifierIsTakenAndSendsNothing()
    {
        RemoteNav n = nav();
        QVERIFY(n.keyDown(key("K"), "K", true, 0));
        QVERIFY(n.keyDown(key("Up"), "Up", true, 10));
        QCOMPARE(n.msUntilDue(10), -1);
        runClock(n, 0, 2000);
        QVERIFY(m_Sent.empty());
    }

    void heldSeeksAndSidewaysStepsKeepStrmQtsPlayerPace()
    {
        // StrmQt floors a held horizontal at 250 ms in its player, where
        // Left/Right scrub; the remote cannot tell the player from a page.
        for (const QString name : {QString("Right"), QString("Left"), QString("L"), QString("J"), QString("AudioFastForward")}) {
            RemoteNav n = nav();
            n.keyDown(key(name), name, false, 0);
            runClock(n, 0, 5000);
            n.keyUp(key(name), 5001);
            // The press, the first repeat at 380 ms, then one per 250 ms.
            QCOMPARE(int(m_Sent.size()), 2 + (5000 - RemoteNav::kRepeatDelayMs) / RemoteNav::kSeekFloorMs);
        }
        // Vertical keeps the fast ladder.
        RemoteNav n = nav();
        n.keyDown(key("Down"), "Down", false, 0);
        runClock(n, 0, 5000);
        QVERIFY(m_Sent.size() > 100);
    }

    void aTurnInOneMouseGestureIsAPressNotARepeat()
    {
        RemoteNav n = nav();
        n.mouseMotion(RemoteNav::kMouseStepPx, 0, 0);
        n.mouseMotion(RemoteNav::kMouseStepPx, 0, 10);
        n.mouseMotion(0, RemoteNav::kMouseStepPx, 20);
        QCOMPARE(actions(), QStringList({"nav.right", "nav.right", "nav.down"}));
        QCOMPARE(m_Sent[1].second, true);
        QCOMPARE(m_Sent[2].second, false); // a repeat would be dropped while "right" is in flight
    }

    void aButtonPressedInPassthroughIsReleasedThere()
    {
        RemoteNav n = nav();
        n.setMode(RemoteNav::Mode::Passthrough);
        QVERIFY(!n.mouseButton(RemoteNav::MouseButton::Left, true, 0));
        n.setMode(RemoteNav::Mode::Nav);
        // Its release is Sunshine's, not a press of A's.
        QVERIFY(!n.mouseButton(RemoteNav::MouseButton::Left, false, 10));
        QVERIFY(m_Sent.empty());
        // A button pressed in Nav is released in Nav, whatever the mode by then.
        n.mouseButton(RemoteNav::MouseButton::Right, true, 20);
        n.setMode(RemoteNav::Mode::Passthrough);
        QVERIFY(n.mouseButton(RemoteNav::MouseButton::Right, false, 30));
    }
};

int runRemoteNavTests(int argc, char** argv)
{
    RemoteNavTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_remotenav.moc"
