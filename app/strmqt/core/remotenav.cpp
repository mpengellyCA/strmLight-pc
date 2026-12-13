// StrmQt fork: see remotenav.h.
#include "remotenav.h"

#include <QHash>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <cstdlib>

namespace StrmQt {

namespace {

// SDL_GetKeyName's names, mapped as StrmQt binds the keys (InputMap.cpp).
const QHash<QString, QString>& keyActions()
{
    static const QHash<QString, QString> actions{
        {QStringLiteral("Up"), QStringLiteral("nav.up")},
        {QStringLiteral("Down"), QStringLiteral("nav.down")},
        {QStringLiteral("Left"), QStringLiteral("nav.left")},
        {QStringLiteral("Right"), QStringLiteral("nav.right")},
        {QStringLiteral("Return"), QStringLiteral("nav.select")},
        {QStringLiteral("Keypad Enter"), QStringLiteral("nav.select")},
        // Space is Select in StrmQt; in the player, with nothing focused,
        // Select is play/pause (PlayerPage.qml).
        {QStringLiteral("Space"), QStringLiteral("nav.select")},
        {QStringLiteral("Escape"), QStringLiteral("nav.back")},
        {QStringLiteral("Backspace"), QStringLiteral("nav.back")},
        {QStringLiteral("AC Back"), QStringLiteral("nav.back")},
        {QStringLiteral("PageUp"), QStringLiteral("nav.pageUp")},
        {QStringLiteral("PageDown"), QStringLiteral("nav.pageDown")},
        {QStringLiteral("M"), QStringLiteral("app.toggleMenu")},
        {QStringLiteral("Menu"), QStringLiteral("nav.contextMenu")},
        {QStringLiteral("Application"), QStringLiteral("nav.contextMenu")},
        // The browser's Home key; keyboard Home is StrmQt's "first item",
        // which has no action, so it sends nothing.
        {QStringLiteral("AC Home"), QStringLiteral("app.home")},
        {QStringLiteral("K"), QStringLiteral("player.togglePause")},
        {QStringLiteral("AudioPlay"), QStringLiteral("player.togglePause")},
        {QStringLiteral("J"), QStringLiteral("player.seekBackward")},
        {QStringLiteral("L"), QStringLiteral("player.seekForward")},
        {QStringLiteral("AudioRewind"), QStringLiteral("player.seekBackward")},
        {QStringLiteral("AudioFastForward"), QStringLiteral("player.seekForward")},
        {QStringLiteral("AudioNext"), QStringLiteral("player.next")},
        {QStringLiteral("AudioPrev"), QStringLiteral("player.previous")},
        {QStringLiteral("AudioStop"), QStringLiteral("player.stop")},
    };
    return actions;
}

std::mutex s_ActiveLock;
std::shared_ptr<RemoteNav> s_Active;

} // namespace

std::shared_ptr<RemoteNav> RemoteNav::active()
{
    std::lock_guard<std::mutex> lock(s_ActiveLock);
    return s_Active;
}

void RemoteNav::setActive(std::shared_ptr<RemoteNav> nav)
{
    std::lock_guard<std::mutex> lock(s_ActiveLock);
    s_Active = std::move(nav);
}

RemoteNav::RemoteNav(Send send) : m_Send(std::move(send)) {}

void RemoteNav::setMode(Mode mode)
{
    if (mode != m_Mode) {
        releaseAll();
    }
    m_Mode = mode;
}

void RemoteNav::toggleMode() { setMode(m_Mode == Mode::Nav ? Mode::Passthrough : Mode::Nav); }

QString RemoteNav::actionForKey(const QString& name, bool withModifiers)
{
    if (withModifiers) {
        return {};
    }
    return keyActions().value(name);
}

bool RemoteNav::repeats(const QString& action)
{
    return action == QLatin1String("nav.up") || action == QLatin1String("nav.down")
           || action == QLatin1String("nav.left") || action == QLatin1String("nav.right")
           || action == QLatin1String("nav.pageUp") || action == QLatin1String("nav.pageDown")
           || action == QLatin1String("player.seekBackward") || action == QLatin1String("player.seekForward");
}

bool RemoteNav::paced(const QString& action)
{
    return action == QLatin1String("nav.left") || action == QLatin1String("nav.right")
           || action == QLatin1String("player.seekBackward") || action == QLatin1String("player.seekForward");
}

bool RemoteNav::keyDown(int key, const QString& name, bool withModifiers, qint64 nowMs)
{
    if (m_Mode != Mode::Nav) {
        // Sunshine sees this press, so its release is Sunshine's too, even
        // if an older press of the key was taken and its release was lost.
        m_TakenKeys.remove(key);
        return false;
    }
    m_TakenKeys.insert(key);
    const QString action = actionForKey(name, withModifiers);
    if (action.isEmpty()) {
        return true;
    }
    m_Send(action, false);
    if (repeats(action)) {
        m_HeldKey = key;
        m_HeldAction = action;
        m_Emitted = 1;
        m_NextDueMs = nowMs + kRepeatDelayMs;
    }
    return true;
}

bool RemoteNav::keyUp(int key, qint64)
{
    if (!m_HeldAction.isEmpty() && key == m_HeldKey) {
        m_HeldAction.clear();
    }
    // A release in passthrough is Sunshine's, unless its press was taken
    // here: then Sunshine never saw the press, so nor does it the release.
    const bool taken = m_TakenKeys.remove(key);
    return m_Mode == Mode::Nav || taken;
}

bool RemoteNav::mouseMotion(int dx, int dy, qint64 nowMs)
{
    if (m_Mode != Mode::Nav) {
        return false;
    }
    if (nowMs - m_LastMotionMs > kMouseIdleMs) {
        m_MouseX = 0;
        m_MouseY = 0;
        m_MouseSteps = 0;
    }
    m_LastMotionMs = nowMs;
    m_MouseX += dx;
    m_MouseY += dy;
    for (;;) {
        const double ax = std::abs(m_MouseX);
        const double ay = std::abs(m_MouseY);
        QString action;
        if (ax >= kMouseStepPx && ax >= ay * kDominance) {
            action = m_MouseX > 0 ? QStringLiteral("nav.right") : QStringLiteral("nav.left");
            m_MouseX -= m_MouseX > 0 ? kMouseStepPx : -kMouseStepPx;
            m_MouseY = 0;
        }
        else if (ay >= kMouseStepPx && ay >= ax * kDominance) {
            action = m_MouseY > 0 ? QStringLiteral("nav.down") : QStringLiteral("nav.up");
            m_MouseY -= m_MouseY > 0 ? kMouseStepPx : -kMouseStepPx;
            m_MouseX = 0;
        }
        else {
            break;
        }
        // A turn within a gesture is a press: as a repeat it would be
        // dropped while the last step is still on its way.
        m_Send(action, m_MouseSteps > 0 && action == m_LastMouseAction);
        m_LastMouseAction = action;
        ++m_MouseSteps;
    }
    return true;
}

bool RemoteNav::mouseButton(MouseButton button, bool down, qint64)
{
    const int id = int(button);
    if (!down) {
        if (m_PassedButtons.remove(id)) {
            return false;
        }
        return m_TakenButtons.remove(id) || m_Mode == Mode::Nav;
    }
    if (m_Mode != Mode::Nav) {
        m_PassedButtons.insert(id);
        return false;
    }
    m_TakenButtons.insert(id);
    switch (button) {
    case MouseButton::Left: // the pad's A
        m_Send(QStringLiteral("nav.select"), false);
        break;
    case MouseButton::Right: // the pad's B
    case MouseButton::Back:
        m_Send(QStringLiteral("nav.back"), false);
        break;
    case MouseButton::Middle: // the pad's Menu (Start)
        m_Send(QStringLiteral("app.toggleMenu"), false);
        break;
    case MouseButton::Forward:
        break;
    }
    return true;
}

bool RemoteNav::mouseWheel(int x, int y, qint64 nowMs)
{
    if (m_Mode != Mode::Nav) {
        return false;
    }
    bool repeat = nowMs - m_LastWheelMs <= kWheelBurstMs;
    m_LastWheelMs = nowMs;
    const auto notches = [&](int count, const QString& positive, const QString& negative) {
        for (int i = 0; i < std::abs(count); ++i) {
            m_Send(count > 0 ? positive : negative, repeat);
            repeat = true;
        }
    };
    notches(y, QStringLiteral("nav.up"), QStringLiteral("nav.down"));
    notches(x, QStringLiteral("nav.right"), QStringLiteral("nav.left"));
    return true;
}

void RemoteNav::tick(qint64 nowMs)
{
    if (m_HeldAction.isEmpty() || nowMs < m_NextDueMs) {
        return;
    }
    m_Send(m_HeldAction, true);
    ++m_Emitted;
    // StrmQt's ladder: the first `emitted` after the press is 2.
    int interval = m_Emitted > kStepsBeforeAccel + 1 ? kRepeatFastestMs : kRepeatFastMs;
    if (paced(m_HeldAction)) {
        interval = std::max(interval, kSeekFloorMs);
    }
    m_NextDueMs = nowMs + interval;
}

int RemoteNav::msUntilDue(qint64 nowMs) const
{
    if (m_HeldAction.isEmpty()) {
        return -1;
    }
    return int(std::max<qint64>(0, m_NextDueMs - nowMs));
}

void RemoteNav::releaseAll()
{
    m_HeldAction.clear();
    m_MouseX = 0;
    m_MouseY = 0;
    m_MouseSteps = 0;
}

} // namespace StrmQt
