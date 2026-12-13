#include "audioscheduler.h"

#include "capturehelpers.h"
#include "hostsound.h"
#include "modeplayhead.h"
#include "playtogether.h"
#include "presentedaudiosink.h"

#include <QDebug>
#include <QMutexLocker>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace StrmQt {

namespace {

qint64 jround(double x)
{
    return qint64(std::floor(x + 0.5));
}

// The picture's lip-sync hold moves only by more than this, so it does not
// judder; it is never longer than kMaxHoldNs (a garbage estimate).
constexpr qint64 kHoldDeadbandNs = 10'000'000LL;
constexpr qint64 kMaxHoldNs = 1'000'000'000LL;
// A hold change this large is logged.
constexpr qint64 kHoldLogNs = 50'000'000LL;

// As Android's PassthroughSchedule.videoHoldNs (the offset already in the
// latency): currentNs while the new one is within the deadband of it.
qint64 holdNs(double latencyMs, qint64 currentNs, qint64 noHold)
{
    if (!std::isfinite(latencyMs)) {
        return currentNs;
    }
    const double ns = latencyMs * 1e6;
    const qint64 hold = ns <= 0 ? 0 : ns >= double(kMaxHoldNs) ? kMaxHoldNs : jround(ns);
    if (currentNs != noHold && std::abs(hold - currentNs) <= kHoldDeadbandNs) {
        return currentNs;
    }
    return hold;
}

}

int AudioScheduler::Packet::frames() const
{
    return channels > 0 ? int(pcm.size()) / channels : 0;
}

AudioScheduler::AudioScheduler(PlayTogether* together, HostClockFn hostClock, std::function<qint64()> now,
                               std::function<int(const QString&)> offsetMsFor, int rate, int channels,
                               int samplesPerFrame)
    : m_Together(together),
      m_HostClock(std::move(hostClock)),
      m_Now(std::move(now)),
      m_Rate(rate),
      m_Channels(channels),
      m_SamplesPerFrame(samplesPerFrame),
      m_Silence(static_cast<size_t>(samplesPerFrame * channels), 0.0f),
      m_Schedule(together->tunables().reportWindowS),
      m_Stretch(rate, channels),
      m_RouteOffset(std::move(offsetMsFor)),
      m_Faded(size_t(kFadeMaxFrames) * kFadeMaxChannels),
      m_FadeOut(size_t(kFadeMaxFrames) * kFadeMaxChannels),
      m_Trimmed(size_t(kMaxHostFrames + kMaxHostFrames / 1000 + 3) * size_t(channels))
{
    m_AheadFrames = aheadFrames(together->tunables());
}

void AudioScheduler::setHostSound(HostSound* host)
{
    QMutexLocker lock(&m_SinkLock);
    if (m_Host && m_Host != host) {
        m_Host->setAccepting(false);
    }
    m_Host = host;
    if (m_Host) {
        m_Host->setAccepting(true);
    }
}

AudioScheduler::~AudioScheduler()
{
    stop();
}

void AudioScheduler::setSink(PresentedAudioSink* sink)
{
    QMutexLocker lock(&m_SinkLock);
    if (sink == m_Sink) {
        return;
    }
    m_Sink = sink;
    m_SinkChanged = sink != nullptr;
}

void AudioScheduler::arrived(const float* pcm, int frames, qint64 tsMs, qint64 arrivedNs)
{
    if (arrivedNs != 0) {
        std::optional<ClockEstimate::Result> clock = m_HostClock();
        if (clock) {
            m_Schedule.arrived(tsMs * 1'000'000LL, clock->at(arrivedNs), arrivedNs);
        }
    }
    if (m_OnStrm.load()) {
        // The host's sound plays: Moonlight's only keeps its base, so a
        // fallback goes on at D at once.
        return;
    }
    // The decoder fills one buffer for every packet; this one plays later.
    auto packet = std::make_unique<Packet>();
    packet->pcm.assign(pcm, pcm + frames * m_Channels);
    packet->tsMs = tsMs;
    packet->arrivedNs = arrivedNs;
    packet->channels = m_Channels;
    {
        std::lock_guard<std::mutex> lock(m_QueueLock);
        if (int(m_Queue.size()) >= kQueue) {
            // Said once a second at most: an output that stalls drops 200 a second.
            if (arrivedNs == 0 || arrivedNs - m_QueueFullSaidAt >= 1'000'000'000LL) {
                m_QueueFullSaidAt = arrivedNs;
                qInfo() << "StrmQt audio: queue full, packets dropped";
            }
            return;
        }
        m_Queue.push_back(std::move(packet));
    }
    m_QueueWake.notify_one();
}

qint64 AudioScheduler::aheadFrames(const SyncTunables& tunables) const
{
    return std::max<qint64>(2LL * m_SamplesPerFrame, qint64(m_Rate) * tunables.aheadMs / 1000);
}

std::unique_ptr<AudioScheduler::Packet> AudioScheduler::take()
{
    if (m_OnStrm.load()) {
        return takeHost();
    }
    std::lock_guard<std::mutex> lock(m_QueueLock);
    if (m_Queue.empty()) {
        return nullptr;
    }
    std::unique_ptr<Packet> p = std::move(m_Queue.front());
    m_Queue.pop_front();
    return p;
}

std::unique_ptr<AudioScheduler::Packet> AudioScheduler::takeHost()
{
    for (;;) {
        std::unique_ptr<HostSound::Block> b = m_Host->poll();
        if (!b) {
            return nullptr;
        }
        if (b->rate != m_Rate || b->frames() > kMaxHostFrames) {
            // The PC asks for the sink's 48 kHz only (Can::pc()); asked()
            // refuses any other answer, so this is never heard.
            if (m_HostRateSaidAt != b->rate) {
                m_HostRateSaidAt = b->rate;
                qWarning() << "StrmQt audio: the host's sound at" << b->rate << "Hz on a" << m_Rate
                           << "Hz sink is let go";
            }
            continue;
        }
        // Laid into the sink's channels: stereo into its first two, the rest silent.
        auto p = std::make_unique<Packet>();
        p->host = true;
        p->captureNs = b->captureNs;
        p->rate = b->rate;
        p->channels = m_Channels;
        const int frames = b->frames();
        if (b->channels == m_Channels) {
            p->pcm = std::move(b->pcm);
        }
        else {
            p->pcm.assign(size_t(frames) * size_t(m_Channels), 0.0f);
            const int common = std::min(b->channels, m_Channels);
            for (int f = 0; f < frames; f++) {
                for (int c = 0; c < common; c++) {
                    p->pcm[size_t(f * m_Channels + c)] = b->pcm[size_t(f * b->channels + c)];
                }
            }
        }
        p->tsMs = 0;
        p->arrivedNs = 0;
        return p;
    }
}

void AudioScheduler::switchSource(bool toHost)
{
    qInfo() << "StrmQt audio:" << (toHost ? "the host's own sound plays" : "Moonlight's sound plays");
    fadeOut();
    if (m_OnStrm.load()) {
        m_Host->clear();
    }
    else {
        std::lock_guard<std::mutex> lock(m_QueueLock);
        m_Queue.clear();
    }
    m_OnStrm = toHost;
    m_FromInstant = false;
    if (m_Host) {
        m_Host->forgetPrevious();
    }
    m_AsSoonSamples = 0;
    m_SmoothedErrorNs = 0;
    m_Resync = true;
    m_TrimmedLast = false;
}

void AudioScheduler::cutToInstant(qint64 markNs)
{
    fadeOut();
    const int dropped = m_Host->dropBefore(markNs);
    qInfo() << "StrmQt audio: instant from the host's mark," << dropped << "blocks before it let go";
    m_SmoothedErrorNs = 0;
    m_TrimmedLast = false;
}

void AudioScheduler::fadeOut()
{
    endStretch();
    const int fadeFrames = CaptureSchedule::crossfadeFrames(m_Rate, kCrossfadeMs, kFadeMaxFrames);
    // The old source's next frames, to fade out under the new one.
    int tail = 0;
    const int channels = std::min(m_Channels, kFadeMaxChannels);
    while (tail < fadeFrames) {
        if (!m_Packet) {
            m_Packet = take();
            m_Frame = 0;
            if (!m_Packet) {
                break;
            }
        }
        const int n = std::min(fadeFrames - tail, m_Packet->frames() - m_Frame);
        for (int f = 0; f < n; f++) {
            for (int c = 0; c < channels; c++) {
                m_Faded[size_t((tail + f) * channels + c)] = m_Packet->pcm[size_t((m_Frame + f) * m_Channels + c)];
            }
        }
        tail += n;
        m_Frame += n;
        if (m_Frame >= m_Packet->frames()) {
            m_Packet.reset();
        }
    }
    m_Fade.start(m_Faded.data(), tail, channels, fadeFrames);
    m_Packet.reset();
}

void AudioScheduler::publishDelay(qint64 delayNs)
{
    if (!m_Host) {
        return;
    }
    if (!m_OnStrm.load() || delayNs <= 0) {
        m_Host->setDelayNs(0);
        return;
    }
    // Less what follows the writer's take: the route's offset and the sink's
    // lead past aheadMs. capture + delay - aheadMs is then the latest the
    // writer can still use a block, which the receiver conceals and asks by.
    const qint64 aheadNs = m_AheadFrames * 1'000'000'000LL / m_Rate;
    const qint64 afterTake = m_OffsetNs + (m_LeadCount > 0 ? std::max<qint64>(0, m_LeadNs - aheadNs) : 0);
    m_Host->setDelayNs(delayNs - afterTake);
}

qint64 AudioScheduler::hostNsOf(const Packet& p, int frame, std::optional<qint64> base) const
{
    if (p.host) {
        return CaptureSchedule::hostNs(p.captureNs, frame, p.rate);
    }
    return *base + p.tsMs * 1'000'000LL + qint64(frame) * 1'000'000'000LL / m_Rate;
}

void AudioScheduler::onNewSink(qint64 now)
{
    // At D, it waits there for its first timestamp, muted until its first
    // packet at D; as soon as it can, it plays at once.
    if (m_HadSink) {
        m_RebuiltAtD.rebuilt(m_PlayingAtD, now);
    }
    m_HadSink = true;
    m_SinkMuted.reset();
    applyVolume();
    m_Written = 0;
    m_HaveFrameZero = false;
    m_Underruns = 0;
    m_LeadCount = 0;
    m_LeadMostNs = 0;
    m_LeadSince = 0;
    // The old sink's error is not this one's: its first report says none.
    m_SmoothedErrorNs = 0;
    m_SmoothedErrorMsShown = 0;
    m_Stretching = false;
    m_Stretch.reset();
    m_RouteAsked = false;
    m_AsSoonSamples = 0;
    m_Resync = true;
}

int AudioScheduler::pump()
{
    QMutexLocker sinkLock(&m_SinkLock);
    m_WakeOnPacket = false;
    if (m_Stopped) {
        return -1;
    }
    if (!m_Sink) {
        // Nothing to play on: what comes is let go, as Android does with no track.
        std::lock_guard<std::mutex> lock(m_QueueLock);
        m_Queue.clear();
        m_Packet.reset();
        if (m_Host) {
            m_Host->clear();
        }
        // Nothing is heard: the receiver is not told it settles, nor the host
        // a mode of a sound that is not playing.
        publishSettling(false);
        m_Together->setModesApply(false);
        m_Together->setAudioAv(QString(), std::nan(""), std::nan(""), 0);
        return 5;
    }
    if (m_SinkChanged) {
        m_SinkChanged = false;
        onNewSink(m_Now());
    }

    // Move first: the prev read after it is never older (PlayTogether::prevMove).
    DelayMove move = m_Together->move();
    std::optional<DelayMove> prev = m_Together->prevMove();
    SyncTunables tunables = m_Together->tunables();
    m_AheadFrames = aheadFrames(tunables);
    m_Schedule.setReportWindowS(tunables.reportWindowS);
    noteMove(move);
    // Dropped to solo at D (switched off, or an older host's {0,0,0}): down to
    // its floor at the glide rate, from where it is heard now, as a move of
    // its own, not a jump.
    if (move.fromMs() == 0 && move.toMs() == 0 && m_PlayingAtD && m_PlayedAtD && !m_ReachedAsSoon
        && m_LastDelayNs > 0) {
        if (!m_SoloDown) {
            m_SoloDown = DelayMove(int(m_LastDelayNs / 1'000'000LL), 0, m_LastHostNs, tunables.glideRatePct);
            qInfo() << "StrmQt audio: on its own, down from" << m_SoloDown->fromMs() << "ms";
        }
        prev.reset();
        move = *m_SoloDown;
    }
    else {
        m_SoloDown.reset();
    }
    if (m_Host && m_Host->takeNewSession()) {
        // A new session of the host's (a re-subscribe, a rejoin): counted
        // afresh, as its lost blocks are, not on from the last.
        m_PastDue = 0;
        m_Jumps = 0;
        m_FromInstant = false;
    }
    // The host's own sound while it plays; Moonlight's otherwise.
    bool useHost = m_Host && m_Host->playing();
    if (useHost != m_OnStrm.load()) {
        switchSource(useHost);
    }
    // The host's switches are its own sound's: the picture follows them only
    // while that is what is heard.
    m_Together->setModesApply(m_OnStrm.load());
    if (m_Host) {
        m_Host->setReportWindowS(tunables.reportWindowS);
    }

    // The host's instant/synced switches, the pair read once (none: today's).
    // At D by the newest block, so a cut lands at the mark, not D after it;
    // else by the head. Moonlight's own sound is not the host's to switch.
    const std::optional<ModeSwitch::Pair> modes = m_OnStrm.load() ? m_Together->modes() : std::nullopt;
    ModePlayhead::Action modeAction = ModePlayhead::Action::Stay;
    bool instant = false;
    if (modes) {
        const qint64 ns = ModePlayhead::decisionNs(
                m_PlayingAtD,
                m_Packet ? CaptureSchedule::hostNs(m_Packet->captureNs, m_Frame, m_Packet->rate) : m_Host->peekCaptureNs(),
                m_Host->newestCaptureNs());
        if (ns != ModeSwitch::kNone) {
            instant = ModeSwitch::instantAt(modes, ns);
            modeAction = ModePlayhead::next(true, m_PlayingAtD, instant, ModePlayhead::jumpAt(modes, ns));
        }
        if (modeAction == ModePlayhead::Action::CutToInstant) {
            cutToInstant(ModePlayhead::cutMarkNs(modes, ns));
        }
    }
    // At D while D > 0, and while a move to 0 brings a player playing at D
    // down to its floor; never while the host's sound is instant.
    bool wantScheduled
            = !instant && (move.toMs() > 0 || (move.fromMs() > 0 && m_PlayingAtD && !m_ReachedAsSoon));
    // Never more than aheadMs ahead of what the output has taken, before it
    // begins too (PipeWire takes from the first cycle; a full second of
    // silence written before it would be a second late).
    qint64 head = m_Sink->playbackHead();
    if (wantScheduled && m_Written - head >= m_AheadFrames) {
        return 2;
    }
    if (!m_Packet) {
        // Scheduled, silence goes in when nothing is due; as soon as it can,
        // nothing is written until there is something to play.
        m_Packet = take();
        m_Frame = 0;
        if (m_Packet && m_Packet->host && m_Host->step(m_Packet->captureNs, m_Packet->frames(), m_Packet->rate)) {
            // Not following on from the block before: taken out at once.
            m_Resync = true;
        }
    }
    qint64 now = m_Now();
    bool routeChanged = noteRoute(now);
    std::optional<qint64> playAt = playTimeOfNextWrite(now);
    if (playAt) {
        if (m_HeardSince == 0) {
            m_HeardSince = now;
        }
        noteLead(now);
    }
    std::optional<ClockEstimate::Result> clock = m_HostClock();
    std::optional<qint64> base = m_Schedule.baseNs(now);
    // As soon as it can, the floor is its delay as it plays now; at D, the
    // scheduled estimate.
    m_PlanAsSoonNs = m_PlayingAtD
            ? m_Floor.atD(now, [this](qint64 t) { return scheduledAsSoonNs(t); }, routeChanged)
            : m_Floor.asSoon(wantScheduled, m_AsSoonSamples >= kAsSoonSamples ? jround(m_AsSoonMeasuredNs) : -1);
    // As soon as it can until its floor is measured. The host's sound is
    // timed by its capture: it needs no Moonlight base.
    bool timed = m_OnStrm.load() || base.has_value();
    bool canSchedule = wantScheduled && clock && timed && m_PlanAsSoonNs >= 0;
    bool scheduled = canSchedule && playAt.has_value();
    // A sink rebuilt at D has no time yet: it stays at D, in silence, until it has.
    bool waiting = m_RebuiltAtD.waits(canSchedule, playAt.has_value(), now);
    bool atD = scheduled || waiting;
    // The picture is held by D only while the sound really plays at D.
    publishPlan(prev, move, atD);
    noteStep(atD, wantScheduled, now, tunables);
    if (m_PlayingAtD && !atD) {
        // Back to as soon as it can: that delay is measured afresh, and until
        // it is the picture keeps the delay it had (its floor), not a jump.
        m_LastAtDMode = m_ReachedAsSoon ? QString() : atDMode();
        m_LeftDAtNs = now;
        m_AsSoonSamples = 0;
        m_Ease.reset();
        m_Followed.reset();
        if (m_PlayedAtD) {
            // (Only this stay's figure: none played at D, none to keep.)
            seedLipSync(m_LastDelayNs);
        }
    }
    else if (!m_PlayingAtD && atD) {
        m_EnteringD = true;
        // The only place a switch's jump applies: as this player comes onto D.
        m_EnterByJump = ModePlayhead::jumpEntry(modeAction, m_FromInstant);
        m_PlayedAtD = false;
    }
    m_WaitingAtD = waiting;
    m_PlayingAtD = atD;
    m_FromInstant = ModePlayhead::fromInstant(modes.has_value(), m_FromInstant, instant, wantScheduled, atD);
    m_PlayingAtDShown = atD;
    if (atD) {
        // At D the picture follows D (the plan), not this.
        clearLipSync();
    }
    if (waiting) {
        // Its packet kept and nothing dropped.
        publishSettling(false);
        if (m_Packet && m_Packet->host) {
            publishDelay(m_Plan->delayNs(hostNsOf(*m_Packet, m_Frame, base)));
        }
        writeSilence(m_SamplesPerFrame);
        return 0;
    }
    if (!scheduled) {
        publishDelay(0);
        // Joining (D wanted, not there yet), it is settling; alone, as soon as
        // it can is where it plays.
        publishSettling(wantScheduled);
        m_Resync = false;
        endStretch();
        if (m_Packet && m_Written - head > m_AheadFrames + 2LL * m_SamplesPerFrame) {
            // The output has stalled: as upstream, sound is let go rather
            // than heard ever later.
            m_Packet.reset();
            dropStale(now);
            return 0;
        }
        if (m_Packet) {
            measureAsSoon(*m_Packet, m_Frame, playAt, clock, base);
            publishLipSync();
            write(m_Packet->pcm.data() + m_Frame * m_Channels, m_Packet->frames() - m_Frame);
            m_Packet.reset();
            dropStale(now);
            return 0;
        }
        if (wantScheduled) {
            writeSilence(m_SamplesPerFrame);
            return 0;
        }
        // Nothing to play: the next packet is played the moment it comes.
        m_WakeOnPacket = true;
        return 2;
    }
    if (!m_Packet) {
        // Nothing is in when it is needed: the next packet comes that much
        // late. The host's sound resyncs; Moonlight's nudges take it out.
        writeSilence(m_SamplesPerFrame);
        if (CaptureSchedule::starvedResyncs(m_OnStrm.load())) {
            m_Resync = true;
        }
        return 0;
    }

    qint64 hostNs = hostNsOf(*m_Packet, m_Frame, base);
    qint64 jumpNs = qint64(tunables.jumpMs) * 1'000'000LL;
    // Not decided on Moonlight's sound while the host's own is still starting.
    if (m_Gate.undecided() && CaptureSchedule::mayDecideJoin(m_OnStrm.load(), m_Host && m_Host->starting())) {
        // Decided once, at the first packet at D. Never a joiner: a player
        // coming to D is heard all the way and eases onto the line (below)
        // rather than wait, muted, and jump to it.
        m_Gate.decide(false);
    }
    if (m_EnteringD && m_EnterByJump) {
        // Onto the line at once: the resync writes silence up to this block's due.
        m_EnteringD = false;
        m_Ease.reset();
        m_Resync = true;
        qInfo() << "StrmQt audio: onto D at once (the host's switch to synced)";
        publishPlan(prev, move, true);
    }
    else if (m_EnteringD) {
        // From where it was heard (as soon as it can) onto the line, at the
        // glide rate: its smoothed as-soon delay, else where this packet would
        // be heard written now, as soon as it can.
        m_EnteringD = false;
        // Never from under its floor at D, and with what the stretch holds
        // once it starts: an ease from under it drops blocks past due
        // (GlidePlan::easeStartNs, Android 0.9.5-rc5). Its floor at D for the
        // line too: m_Plan->asSoonNs is still the as-soon one on this packet,
        // and heard under that floor is then simply on the line.
        const qint64 floorAtD = std::max(m_Plan->asSoonNs, scheduledAsSoonNs(now));
        const qint64 heldNow = qint64(m_Stretch.startHoldFrames()) * 1'000'000'000LL / m_Rate;
        const qint64 heard = GlidePlan::easeStartNs(m_AsSoonSamples >= kAsSoonSamples
                                                            ? jround(m_AsSoonMeasuredNs)
                                                            : clock->at(*playAt) + m_OffsetNs - hostNs,
                                                    heldNow, floorAtD);
        m_Ease = heard < 0 ? std::nullopt
                           : GlidePlan::easeOnto(heard, GlidePlan::delayNsFor(prev, move, hostNs, floorAtD),
                                                 hostNs, jumpNs, tunables.glideRatePct);
        if (m_Ease) {
            qInfo() << "StrmQt audio: easing onto D from" << heard / 1'000'000 << "ms (" << m_Ease->fromMs()
                    << "ms off)";
        }
        publishPlan(prev, move, true);
    }
    else {
        // The line under it changed (switched back on, the host's solo or
        // re-sync move, its own glide down replaced, a new group move): eased
        // from where it is heard now onto the new one, never a jump; the old
        // ease is in that, so it is not counted twice.
        const bool lineChanged = m_Followed && !(GlidePlan::sameMove(m_Followed->prev, prev)
                                                 && GlidePlan::sameMove(m_Followed->move, move));
        std::optional<DelayMove> next = GlidePlan::easeAfter(m_Followed.get(), prev, move, m_Plan->asSoonNs, hostNs,
                                                             tunables.glideRatePct);
        if (lineChanged) {
            qInfo().noquote() << QString("StrmQt audio: the line changed under it (move %1->%2 ms), %3")
                                         .arg(move.fromMs())
                                         .arg(move.toMs())
                                         .arg(next ? QString("%1 ms off it, easing").arg(next->fromMs())
                                                   : QString("on it"));
        }
        if (next != m_Ease) {
            m_Ease = next;
            publishPlan(prev, move, true);
        }
        if (m_Ease && m_Plan->easedIn(hostNs)) {
            m_Ease.reset();
            publishPlan(prev, move, true);
        }
    }
    m_Followed = m_Plan;
    m_AtLine = GlidePlan::lineAtFloor(prev, move, hostNs, m_Plan->asSoonNs, jumpNs);
    if (move.toMs() == 0 && !GlidePlan::underPrev(prev, move, hostNs) && m_Plan->atFloor(hostNs)
        && std::abs(m_Plan->easeNs(hostNs)) <= jumpNs) {
        // Down the line to its floor: as soon as it can from here, this packet first.
        m_ReachedAsSoon = true;
        return 0;
    }
    qint64 delayNs = m_Plan->delayNs(hostNs);
    m_LastDelayNs = delayNs;
    m_LastHostNs = hostNs;
    m_PlayedAtD = true;
    publishDelay(delayNs);
    // Easing onto the line, or at its floor under it (or just over it), the
    // delay given is about the sound's own arrival still (GlidePlan::settling).
    publishSettling(m_Plan->settling(hostNs));
    double speed = m_Plan->speed(hostNs);
    qint64 due = clock->localAt(hostNs + delayNs) - m_OffsetNs;
    // What the stretch holds is heard before this packet.
    qint64 heldNs = m_Stretching ? qint64(m_Stretch.heldFrames()) * 1'000'000'000LL / m_Rate : 0;
    qint64 error = *playAt + heldNs - due;
    int frames = m_Packet->frames();
    if (m_Packet->host && CaptureSchedule::pastDue(error, frames - m_Frame, m_Rate)) {
        // Its last frame would be heard late too: dropped whole, so a burst
        // after a stall leaves no backlog.
        m_PastDue++;
        m_LatePackets++;
        m_Packet.reset();
        m_Resync = true;
        m_TrimmedLast = false;
        return 0;
    }
    bool resyncNow = m_Resync;
    m_Resync = false;
    if (resyncNow) {
        m_SmoothedErrorNs = 0;
    }
    // Far off: at once, from this error. Close: a frame at most each packet,
    // from the smoothed error, since the sink's timestamp wobbles by more
    // than a frame.
    int correction = CaptureSchedule::jumpFrames(error, m_Rate, jumpNs, resyncNow);
    if (correction > 1 || correction < -1) {
        m_Jumps++;
        m_LastJumpAt = now;
        m_SmoothedErrorNs = 0;
        if (correction > 0) {
            // Late: skip what would be heard late.
            m_LatePackets++;
            m_Frame += correction;
            if (m_Frame >= frames) {
                m_Packet.reset();
            }
        }
        else {
            // Early: wait, playing silence; waited out to within 2 ms.
            writeSilence(std::min(-correction, m_SamplesPerFrame));
            m_Resync = CaptureSchedule::stillResyncing(correction);
        }
        return 0;
    }
    if (m_RebuiltAtD.muted()) {
        // The new sink's first packet at D: heard from here.
        m_RebuiltAtD.played();
        applyVolume();
    }
    m_SmoothedErrorNs += (double(error) - m_SmoothedErrorNs) * kSmoothing;
    m_SmoothedErrorMsShown = m_SmoothedErrorNs / 1e6;
    m_Together->setErrorNs(jround(m_SmoothedErrorNs));
    if (m_Packet->host && speed == 1.0) {
        // In step, the host's sound is trimmed (resampled by a few ppm) to
        // its due, not nudged: no frame is ever left out or played twice.
        endStretch();
        const bool fresh = !m_TrimmedLast;
        if (!m_Trim) {
            m_Trim = std::make_unique<DriftTrim>(m_Channels, m_Rate, tunables.driftMaxPpm);
        }
        m_Trim->setMaxPpm(tunables.driftMaxPpm);
        if (fresh) {
            m_Trim->reset();
        }
        int out = m_Trim->process(m_Packet->pcm.data() + m_Frame * m_Channels, frames - m_Frame, m_Trimmed.data(),
                                  m_SmoothedErrorNs);
        write(m_Trimmed.data(), out);
        m_TrimmedLast = true;
        m_Packet.reset();
        return 0;
    }
    int nudge = MediaSchedule::correction(jround(m_SmoothedErrorNs), m_Rate, jumpNs, tunables.nudgeMaxFrames);
    qint64 frameNs = 1'000'000'000LL / m_Rate;
    if (nudge != 0) {
        // A little late: a few frames left out (never the packet's last); a
        // little early: a few played again. Spread through the packet, one
        // at a time, not side by side.
        int count = nudge > 0 ? std::min(nudge, frames - m_Frame - 1) : -nudge;
        if (count > 0) {
            int played = frames - m_Frame - (nudge > 0 ? count : 0);
            int piece = std::max(1, played / (count + 1));
            for (int i = 0; i < count && m_Frame < frames - 1; i++) {
                int n = std::min(piece, frames - 1 - m_Frame);
                play(*m_Packet, m_Frame, n, speed);
                m_Frame += n;
                if (nudge > 0) {
                    m_Frame++;
                    m_SmoothedErrorNs -= double(frameNs);
                }
                else {
                    play(*m_Packet, m_Frame - 1, 1, speed);
                    m_SmoothedErrorNs += double(frameNs);
                }
                m_Nudges++;
            }
        }
    }
    play(*m_Packet, m_Frame, frames - m_Frame, speed);
    m_Packet.reset();
    return 0;
}

void AudioScheduler::noteMove(const DelayMove& move)
{
    if (!m_LastMove || !(*m_LastMove == move)) {
        m_LastMove = move;
        m_ReachedAsSoon = false;
    }
}

void AudioScheduler::publishPlan(const std::optional<DelayMove>& prev, const DelayMove& move, bool scheduled)
{
    if (m_Stopped) {
        // stop() clears the plan; a writer outliving it must not put one back.
        return;
    }
    const std::optional<DelayMove> e = scheduled ? m_Ease : std::nullopt;
    const GlidePlan* p = m_Plan.get();
    if (p && p->prev == prev && p->move == move && p->asSoonNs == m_PlanAsSoonNs && p->scheduled == scheduled
        && p->ease == e) {
        return;
    }
    m_Plan = std::make_shared<const GlidePlan>(prev, move, m_PlanAsSoonNs, scheduled, e);
    m_Together->setPlan(m_Plan);
}

void AudioScheduler::publishSettling(bool settling)
{
    if (m_Host) {
        m_Host->setSettling(m_OnStrm.load() && settling);
    }
}

void AudioScheduler::publishLipSync()
{
    if (m_AsSoonSamples < kAsSoonSamples) {
        return;
    }
    const qint64 hold = holdNs(m_AsSoonMeasuredNs / 1e6, m_LipSyncNs, kNoHold);
    if (hold == m_LipSyncNs) {
        return;
    }
    if (m_LipSyncNs == kNoHold || std::abs(hold - m_LipSyncNs) > kHoldLogNs) {
        qInfo() << "StrmQt audio: the picture waits" << hold / 1'000'000 << "ms for its sound";
    }
    m_LipSyncNs = hold;
    m_Together->setLipSyncNs(hold);
}

void AudioScheduler::seedLipSync(qint64 ns)
{
    if (ns <= 0) {
        return;
    }
    m_LipSyncNs = ns;
    m_Together->setLipSyncNs(ns);
}

void AudioScheduler::clearLipSync()
{
    if (m_LipSyncNs == kNoHold) {
        return;
    }
    m_LipSyncNs = kNoHold;
    m_Together->setLipSyncNs(0);
}

QString AudioScheduler::atDMode() const
{
    const bool down = m_SoloDown || (m_LastMove && m_LastMove->toMs() == 0 && m_LastMove->fromMs() > 0);
    return PlayTogether::soundMode(true, down, m_Ease.has_value(), QString(), 0);
}

void AudioScheduler::publishAv(qint64 now)
{
    const bool measured = m_AsSoonSamples >= kAsSoonSamples;
    const QString mode = m_PlayingAtD ? atDMode()
                                      : PlayTogether::soundMode(false, false, false, m_LastAtDMode, now - m_LeftDAtNs);
    double soundMs;
    double easeMs = 0;
    if (mode == QLatin1String("asSoon")) {
        soundMs = measured ? m_AsSoonMeasuredNs / 1e6 : std::nan("");
    }
    else if (!m_PlayingAtD) {
        // Just off D, not yet said: where it was last heard at D.
        soundMs = double(m_LastDelayNs) / 1e6;
    }
    else {
        // Not heard at D yet this stay (waiting for a rebuilt sink, or no packet yet): not known.
        const bool heard = m_PlayedAtD && !m_WaitingAtD;
        soundMs = heard ? double(m_LastDelayNs) / 1e6 : std::nan("");
        easeMs = heard && m_Ease && m_Plan ? double(m_Plan->easeNs(m_LastHostNs)) / 1e6 : 0;
    }
    m_Together->setAudioAv(mode, soundMs, easeMs, int(jround(double(m_OffsetNs) / 1e6)));
}

qint64 AudioScheduler::asSoonNs(qint64 now)
{
    if (!m_PlayingAtD) {
        return m_AsSoonSamples >= kAsSoonSamples ? jround(m_AsSoonMeasuredNs) : -1;
    }
    return scheduledAsSoonNs(now);
}

qint64 AudioScheduler::scheduledAsSoonNs(qint64 now)
{
    if (m_OnStrm.load()) {
        // How late the host's blocks come after their capture.
        if (m_LeadCount == 0 || !m_Host->lateKnown()) {
            return -1;
        }
        return m_Host->latePercentilesNs(now, {0.50})[0] + m_LeadNs + m_OffsetNs + kSlackNs;
    }
    if (m_LeadCount == 0 || !m_Schedule.baseNs(now)) {
        return -1;
    }
    return m_Schedule.latePercentileNs(now, 0.50) + m_LeadNs + m_OffsetNs + kSlackNs;
}

void AudioScheduler::measureAsSoon(const Packet& packet, int frame, std::optional<qint64> playAt,
                                   const std::optional<ClockEstimate::Result>& clock, std::optional<qint64> base)
{
    if (!playAt || !clock || (!packet.host && !base)) {
        return;
    }
    qint64 captured = hostNsOf(packet, frame, base);
    qint64 own = clock->at(*playAt) + m_OffsetNs - captured;
    m_AsSoonMeasuredNs = m_AsSoonSamples == 0 ? double(own)
                                              : m_AsSoonMeasuredNs + (double(own) - m_AsSoonMeasuredNs) * kSmoothing;
    m_AsSoonSamples++;
}

bool AudioScheduler::noteRoute(qint64 now)
{
    if (m_RouteAsked && now - m_RouteAt < kRouteEveryNs) {
        return false;
    }
    m_RouteAsked = true;
    m_RouteAt = now;
    QString was = m_Route;
    PresentedAudioSink* sink = m_Sink;
    m_Route = m_RouteOffset.routeAt(now, [sink]() { return sink->route(); });
    qint64 offset = m_RouteOffset.offsetNs(m_Route);
    bool changed = m_Route != was || offset != m_OffsetNs;
    m_OffsetNs = offset;
    return changed;
}

void AudioScheduler::noteStep(bool scheduled, bool wantScheduled, qint64 now, const SyncTunables& tunables)
{
    if (!scheduled) {
        m_ScheduledSince = 0;
    }
    else if (m_ScheduledSince == 0) {
        m_ScheduledSince = now;
    }
    bool inStep = scheduled && now - m_ScheduledSince > kInStepNs && now - m_LastJumpAt > kInStepNs;
    bool heardAlone = m_Together->answered() && m_HeardSince != 0 && now - m_HeardSince > kInStepNs;
    bool hold = m_Gate.step(wantScheduled, inStep, m_AtLine, heardAlone, now,
                            qint64(tunables.joinTimeoutS) * 1'000'000'000LL);
    m_Together->setHeld(hold);
    m_Muted = hold;
    applyVolume();
}

void AudioScheduler::applyVolume()
{
    bool muted = m_Muted || m_RebuiltAtD.muted();
    if (m_Sink && (!m_SinkMuted || *m_SinkMuted != muted)) {
        m_Sink->setMuted(muted);
        m_SinkMuted = muted;
    }
}

void AudioScheduler::play(const Packet& p, int frame, int frames, double speed)
{
    if (speed != 1.0) {
        m_Stretching = true;
    }
    else {
        // The glide is over: what the stretch holds goes out, and it is
        // reset, so playing in step costs nothing.
        endStretch();
    }
    if (!m_Stretching) {
        write(p.pcm.data() + frame * m_Channels, frames);
    }
    else {
        int out = m_Stretch.processInto(p.pcm.data(), frame, frames, speed);
        write(m_Stretch.floatOutput(), out);
    }
}

void AudioScheduler::endStretch()
{
    if (m_Stretching) {
        m_Stretching = false;
        std::vector<float> rest = m_Stretch.flushFloat();
        write(rest.data(), int(rest.size()) / m_Channels);
    }
}

void AudioScheduler::write(const float* pcm, int frames)
{
    m_TrimmedLast = false;
    if (m_Fade.active() && frames > 0 && m_Channels <= kFadeMaxChannels) {
        // The crossfade between sources: over whatever is written, the new
        // source's sound (faded in) or silence (only the old one's tail).
        const int n = std::min(frames, kFadeMaxFrames);
        const int mixed = m_Fade.mix(pcm, n, pcm != m_Silence.data(), m_FadeOut.data());
        writeOut(m_FadeOut.data(), mixed);
        pcm += qint64(mixed) * m_Channels;
        frames -= mixed;
    }
    writeOut(pcm, frames);
}

void AudioScheduler::writeOut(const float* pcm, int frames)
{
    while (frames > 0 && !m_Stopped) {
        int done = m_Sink->write(pcm, frames);
        if (done <= 0) {
            // The sink took nothing (it is going away): what is left is let go.
            return;
        }
        m_Written += done;
        pcm += qint64(done) * m_Channels;
        frames -= done;
    }
}

void AudioScheduler::writeSilence(int frames)
{
    write(m_Silence.data(), std::min(frames, m_SamplesPerFrame));
}

std::optional<qint64> AudioScheduler::playTimeOfNextWrite(qint64 now)
{
    int underrunsNow = m_Sink->underruns();
    bool underran = underrunsNow != m_Underruns;
    if (!m_HaveFrameZero || now - m_StampReadAt > kTimestampEveryNs || underran) {
        m_Underruns = underrunsNow;
        m_StampReadAt = now;
        qint64 position = 0;
        qint64 heardNs = 0;
        if (m_Sink->timestamp(position, heardNs) && heardNs != 0) {
            double reading = double(heardNs) - double(position) * 1e9 / m_Rate;
            if (!m_HaveFrameZero || underran || std::abs(reading - m_FrameZeroNs) > kFrameZeroJumpNs) {
                // A gap in what was heard, or the first reading.
                m_FrameZeroNs = reading;
                m_FollowingStep = false;
                m_StepSide = 0;
                m_HaveFrameZero = true;
            }
            else {
                double off = reading - m_FrameZeroNs;
                int side = std::abs(off) > kFrameZeroStepNs ? (off > 0 ? 1 : -1) : 0;
                // Two readings in a row off the same way are a step; one is jitter.
                if (side != 0 && side == m_StepSide) {
                    m_FollowingStep = true;
                }
                else if (std::abs(off) < kFrameZeroSettledNs) {
                    m_FollowingStep = false;
                }
                m_StepSide = side;
                m_FrameZeroNs += off * (m_FollowingStep ? kFrameZeroStepSmoothing : kFrameZeroSmoothing);
            }
        }
    }
    if (!m_HaveFrameZero) {
        return std::nullopt;
    }
    return jround(m_FrameZeroNs + double(m_Written) * 1e9 / m_Rate);
}

void AudioScheduler::dropStale(qint64 now)
{
    if (m_OnStrm.load()) {
        // The host's goes by capture time.
        m_Host->dropStale();
        return;
    }
    std::lock_guard<std::mutex> lock(m_QueueLock);
    while (!m_Queue.empty() && m_Queue.front()->arrivedNs != 0 && now - m_Queue.front()->arrivedNs > kAsapPendingNs) {
        m_Queue.pop_front();
    }
}

void AudioScheduler::noteLead(qint64 now)
{
    qint64 head = m_Sink->playbackHead();
    qint64 lead = jround(m_FrameZeroNs + double(head + m_AheadFrames + m_SamplesPerFrame) * 1e9 / m_Rate) - now;
    m_LeadMostNs = std::max(m_LeadMostNs, lead);
    if (now - m_LeadSince < 1'000'000'000LL) {
        return;
    }
    m_Leads[m_LeadCount++ % 10] = m_LeadMostNs;
    m_LeadMostNs = 0;
    m_LeadSince = now;
    std::vector<qint64> sorted(m_Leads, m_Leads + std::min(m_LeadCount, 10));
    std::sort(sorted.begin(), sorted.end());
    m_LeadNs = sorted[sorted.size() / 2];

    PlayTogether::Report report;
    const bool host = m_OnStrm.load();
    bool lateKnown = host ? m_Host->lateKnown() : m_Schedule.baseNs(now) && m_Schedule.pastStart(now);
    if (lateKnown && m_LeadCount >= kLeadsBeforeReport) {
        std::vector<qint64> late = host ? m_Host->latePercentilesNs(now, {0.50, 0.95})
                                        : m_Schedule.latePercentilesNs(now, {0.50, 0.95});
        qint64 own = m_LeadNs + m_OffsetNs + kSlackNs;
        report.p50Ms = double(late[0] + own) / 1e6;
        report.p95Ms = double(late[1] + own) / 1e6;
        report.jitterMs = double(late[1] - late[0]) / 1e6;
        m_Together->setLatencyMs(report.p95Ms);
    }
    publishAv(now);
    qint64 asSoon = asSoonNs(now);
    report.route = m_Route;
    report.errorMs = m_PlayingAtD ? m_SmoothedErrorNs / 1e6 : std::nan("");
    report.late = m_LatePackets;
    report.underruns = m_Underruns;
    report.asSoonMs = asSoon >= 0 ? double(asSoon) / 1e6 : -1;
    report.held = m_Muted;
    m_Together->setReport(report);
}

void AudioScheduler::start()
{
    if (m_Running) {
        return;
    }
    m_Running = true;
    m_Thread = std::thread([this]() { run(); });
}

void AudioScheduler::run()
{
    while (!m_Stopped) {
        m_WriterTurns++;
        int waitMs = pump();
        if (waitMs < 0) {
            return;
        }
        if (waitMs > 0) {
            // Woken early by a packet only when it waits for one (as soon as
            // it can, with nothing to play); ahead at D, packets are always
            // waiting, and it sleeps (as Android's Thread.sleep(2)).
            bool wakeOnPacket = m_WakeOnPacket;
            std::unique_lock<std::mutex> lock(m_QueueLock);
            m_QueueWake.wait_for(lock, std::chrono::milliseconds(waitMs), [this, wakeOnPacket]() {
                return m_Stopped.load() || (wakeOnPacket && !m_Queue.empty());
            });
        }
    }
}

void AudioScheduler::stop()
{
    m_Stopped = true;
    m_QueueWake.notify_all();
    if (m_Thread.joinable()) {
        m_Thread.join();
    }
    m_Running = false;
    // The picture follows no plan of a stream that has stopped, nor its delay.
    if (m_Plan) {
        m_Together->clearPlan(m_Plan);
    }
    m_Together->setSoundPassing(false);
    m_Together->setModesApply(false);
    m_Together->setLipSyncNs(0);
    m_Together->setAudioAv(QString(), std::nan(""), std::nan(""), 0);
}

}
