// StrmQt fork: the keyboard and mouse as a remote for StrmQt.
//
// StrmQt runs on a headless screen that reads no input devices, so the keys
// and mouse Sunshine injects never reach it (EmbyQt
// docs/moonlight-android-fork-plan.md §2). While streaming from a StrmQt, the
// keyboard and mouse are taken out of Moonlight's input and sent to StrmQt's
// remote as actions (POST /api/action), as StrmLight for Android does with a
// TV remote, and the way StrmQt itself reads a gamepad:
//  - keys as StrmQt binds them (InputMap): arrows move, Enter and Space
//    select, Esc and Backspace go back, and so on;
//  - the mouse as the pad's left stick (one step per stretch of travel along
//    the dominant axis), its left button as A (select) and its right as B
//    (back);
//  - a held direction repeats on StrmQt's own ladder (GamepadDecision.h).
// In passthrough mode (Ctrl+Alt+Shift+M) nothing is taken: the keyboard and
// mouse go to Sunshine as upstream, for a host that does read them.
//
// No SDL and no clock of its own: the stream's input handler gives it key
// names (SDL_GetKeyName) and times, and asks it when a repeat is due.
#pragma once

#include <QSet>
#include <QString>
#include <QtGlobal>

#include <functional>
#include <memory>

namespace StrmQt {

class RemoteNav
{
public:
    // StrmQtClient::send: a repeat is skipped while anything is still queued.
    using Send = std::function<void(const QString& action, bool repeat)>;

    enum class Mode {
        Nav,
        Passthrough,
    };

    enum class MouseButton {
        Left,
        Middle,
        Right,
        Back, // X1
        Forward, // X2
    };

    // StrmQt's gamepad ladder (GamepadDecision.h RepeatTuning): long enough
    // that a single flick stays a single step, then faster.
    static constexpr int kRepeatDelayMs = 380;
    static constexpr int kRepeatFastMs = 90;
    static constexpr int kRepeatFastestMs = 38;
    static constexpr int kStepsBeforeAccel = 6;
    // A held seek, and a held Left/Right, never repeats faster than this:
    // StrmQt's pad floors a held horizontal at 250 ms in its player, where
    // Left/Right scrub (GamepadDecision.h seekFloorMs), and the remote
    // cannot tell the player from a page.
    static constexpr int kSeekFloorMs = 250;

    // The mouse as a stick: one step per this much travel along the dominant
    // axis, which must lead the other by kDominance (StrmQt's stick: 1.5).
    // Travel stops counting after kMouseIdleMs without motion, so a slow
    // drift never adds up to a step.
    static constexpr int kMouseStepPx = 80;
    static constexpr double kDominance = 1.5;
    static constexpr int kMouseIdleMs = 200;
    // Wheel notches closer together than this are one spin: only its first
    // notch is a press, the rest repeats (dropped while StrmQt is busy).
    static constexpr int kWheelBurstMs = 200;

    explicit RemoteNav(Send send);

    // The remote of the stream that is running, or null: none, or StrmQt's
    // remote is not paired (then the stream's input is upstream's). Set by
    // the controller when the stream starts; read by the stream's input
    // handler. Thread-safe.
    static std::shared_ptr<RemoteNav> active();
    static void setActive(std::shared_ptr<RemoteNav> nav);

    Mode mode() const { return m_Mode; }
    void setMode(Mode mode);
    void toggleMode();

    // The action a key sends, or empty. `name` is SDL_GetKeyName's; a key
    // held with Ctrl, Alt or the GUI key sends nothing.
    static QString actionForKey(const QString& name, bool withModifiers);

    // Whether the key was taken (never to reach Sunshine). In Nav mode every
    // key is taken, mapped or not: on a StrmQt host a key that went through
    // would land on whatever desktop the host has, not on StrmQt. `key`
    // tracks the key (its scancode: the name can change with the layout
    // between press and release); `name` maps it.
    bool keyDown(int key, const QString& name, bool withModifiers, qint64 nowMs);
    bool keyUp(int key, qint64 nowMs);

    // Whether the mouse event was taken. A button's release goes where its
    // press went, whatever the mode is by then.
    bool mouseMotion(int dx, int dy, qint64 nowMs);
    bool mouseButton(MouseButton button, bool down, qint64 nowMs);
    // Notches, positive up and right (SDL's sign).
    bool mouseWheel(int x, int y, qint64 nowMs);

    // Sends the repeats that are due.
    void tick(qint64 nowMs);
    // Milliseconds until the next repeat, or -1 when none is held.
    int msUntilDue(qint64 nowMs) const;

    // Lets go of everything held (the window lost focus, the stream ended).
    void releaseAll();

private:
    static bool repeats(const QString& action);
    static bool paced(const QString& action);

    Send m_Send;
    Mode m_Mode = Mode::Nav;

    // The held key that repeats (when m_HeldAction is not empty).
    int m_HeldKey = 0;
    QString m_HeldAction;
    int m_Emitted = 0;
    qint64 m_NextDueMs = 0;
    // Keys pressed in Nav mode and not yet released: their releases are
    // taken too, whatever the mode is by then.
    QSet<int> m_TakenKeys;
    // Buttons pressed in Nav mode (taken) and in Passthrough (Sunshine's),
    // and not yet released.
    QSet<int> m_TakenButtons;
    QSet<int> m_PassedButtons;

    double m_MouseX = 0;
    double m_MouseY = 0;
    qint64 m_LastMotionMs = 0;
    int m_MouseSteps = 0;
    QString m_LastMouseAction;

    qint64 m_LastWheelMs = -1'000'000;
};

} // namespace StrmQt
