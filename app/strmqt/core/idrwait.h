#pragma once

namespace StrmQt {

// Frames held before the decoder, after one could not be decoded (or some
// were dropped): every frame up to the next IDR frame refers to what is gone,
// so they are let go, and the IDR frame asked for once.
class IdrWait
{
public:
    // Whether a frame that has just come is kept (false while waiting for an
    // IDR frame); an IDR frame ends the wait.
    bool admit(bool isIdr);
    // The frames held are to be let go: true the first time, when the IDR
    // frame is to be asked for.
    bool needIdr();
    bool waiting() const { return m_Waiting; }

private:
    bool m_Waiting = false;
};

}
