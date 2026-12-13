#pragma once

#include <QJsonObject>

namespace StrmQt {

// The Play together numbers a player is told by the host (the player's subset
// of StrmQt's SyncTunables). Anything missing, unreadable or out of range is
// its default, so a bad reply cannot break playback.
struct SyncTunables
{
    static constexpr double kMaxGlideRatePct = 3.0;
    static constexpr int kMaxDelayMs = 1500;
    // The longest report window a player keeps: 400 samples a second are
    // held and sorted once a second, so the host's 3600 s would be ~11.5 MB
    // and a sort of over a million.
    static constexpr int kMaxReportWindowS = 120;

    double glideRatePct = kMaxGlideRatePct;
    int aheadMs = 60;
    int jumpMs = 20;
    // Under jumpMs, the most frames one packet skips or repeats (1..16): a
    // frame per 2.5 ms of error. 1 is a frame a packet, ~4 ms a second.
    int nudgeMaxFrames = 4;
    int joinTimeoutS = 30;
    int reportWindowS = 30;
    // The most DriftTrim may bend this player's rate, in ppm (0..1000).
    int driftMaxPpm = 300;
    // How long before a block is due the host audio stops asking for it
    // again, in ms (5..200).
    int nackMarginMs = 20;
    // How long before the audio writer needs a block a missing one is
    // concealed, in ms (0..50). The player's own: no host sends it yet.
    int concealGuardMs = 10;
    // While the audio writer settles onto D (as soon as it can while it
    // joins, or easing onto the line), the receiver conceals a block no
    // sooner than this long after it would have come, as late as the blocks
    // come, in ms (0..200): the delay it is told then is about the sound's
    // own arrival, and a deadline by it falls before the block could be in.
    // The player's own: no host sends it yet.
    int joinConcealMarginMs = 30;
    // Which clock reports a passed-through track's drift: 0 auto, 1
    // timestamps, 2 acceptance.
    int ptClock = 0;
    // How a passed-through track is opened: 0 auto, 1 direct, 2 IEC 61937.
    int ptWrap = 0;
    // The passthrough clocks' fit window, in s (30..600).
    int ptWindowS = 120;
    // A manual output latency the acceptance clock adds, in ms (-500..500).
    int ptLatencyMs = 0;
    // The film's own track: how much the passthrough writer keeps queued, in
    // ms (40..1000).
    int ptQueueMs = 150;
    // The player warns from this rate, in kbps (1000..50000), with
    // ptWarnLossPct of its blocks NACKed or lost, in % (0..50).
    int ptWarnKbps = 12000;
    int ptWarnLossPct = 2;
    // A gap is filled with IEC 61937 pause bursts (0) or zeros (1).
    int ptConceal = 0;

    static SyncTunables defaults() { return SyncTunables(); }
    static SyncTunables fromJson(const QJsonObject& json);
};

}
