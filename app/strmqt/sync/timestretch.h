#pragma once

#include <cstdint>
#include <vector>

namespace StrmQt {

// Plays sound a few percent faster or slower without changing its pitch, so
// a player can move into step with the others without anyone hearing it.
//
// It is a waveform-similarity overlap-add (WSOLA): the sound is cut into
// 20 ms frames that overlap by half, each new frame is slid a few
// milliseconds either way to where it best continues the previous one (found
// on a mono mix, so every channel moves together and stays aligned), and the
// overlap is cross-faded with a Hann window. Frames are taken from the input
// a little further apart (faster) or closer (slower) than they are laid down
// in the output, which is what changes the length. State is carried between
// calls, so sound can be fed in any-sized pieces.
//
// It takes 16-bit sound or float sound (full scale ±1) by the same
// algorithm: what it holds is kept as float on the 16-bit scale, so the two
// give the same sound, the float one only not rounded to 16 bits. One
// stretcher is fed one kind until it is flushed or reset.
//
// A stretcher that has not stretched since it was made (or reset) passes 1x
// sound through unchanged. Once it has started, a return to 1x keeps going
// through the same overlap-add, so there is no click and nothing is dropped;
// the delay it holds stays, and heldFrames() says how long it is.
class TimeStretch
{
public:
    static constexpr double kMinSpeed = 0.97;
    static constexpr double kMaxSpeed = 1.03;

    TimeStretch(int sampleRate, int channels);

    // Feeds interleaved PCM played at speed (clamped 0.97..1.03; 1 passes
    // through); returns what is ready.
    std::vector<int16_t> process(const int16_t* pcm, int offsetFrames, int frames, double speed);
    std::vector<float> process(const float* pcm, int offsetFrames, int frames, double speed);
    // As process, into one buffer kept between calls: returns how many frames
    // are ready, at the start of output() (floatOutput() for float), good
    // until the next call.
    int processInto(const int16_t* pcm, int offsetFrames, int frames, double speed);
    int processInto(const float* pcm, int offsetFrames, int frames, double speed);
    const int16_t* output() const { return m_Out.data(); }
    const float* floatOutput() const { return m_OutF.data(); }

    // How many input frames have been consumed but not yet come out, as
    // output frames.
    int heldFrames() const;
    // About what heldFrames() comes to once a stretcher that has not started
    // stretches: half a frame (the overlap).
    int startHoldFrames() const { return m_Half; }
    // Returns everything still held, from where the output left off to the
    // last frame fed, and starts afresh: what is fed next follows on from it
    // sample for sample. That may be a few ms more or less than heldFrames();
    // a writer on a schedule takes that out with its nudges.
    std::vector<int16_t> flush();
    std::vector<float> flushFloat();
    void reset();

private:
    static double clamp(double speed);
    static int16_t toShort(float v);
    int stretch(int frames, double speed);
    void ensureOut(int frames);
    void ensureOutF(int frames);
    int heldFrom() const;
    bool room(int frames);
    void mix(int frames);
    int emitFrames(int outLen, int64_t pos, int frames);
    int crossfade(int outLen, int64_t pos);
    int64_t bestFit(int64_t centre) const;
    double score(int a, int b) const;
    void trim();

    int m_Channels;
    int m_Frame;
    int m_Half;
    int m_Search;
    std::vector<float> m_Rising;

    std::vector<float> m_In;
    std::vector<float> m_Laid;
    std::vector<int16_t> m_Out;
    std::vector<float> m_OutF;
    std::vector<float> m_Mono;
    int m_Count = 0;
    int64_t m_StartAbs = 0;

    bool m_Started = false;
    int64_t m_PrevPos = 0;
    double m_Nominal = 0;
    double m_Expected = 0;
    int64_t m_Emitted = 0;
};

}
