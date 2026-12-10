#include "idrwait.h"

namespace StrmQt {

bool IdrWait::admit(bool isIdr)
{
    if (isIdr) {
        m_Waiting = false;
    }
    return !m_Waiting;
}

bool IdrWait::needIdr()
{
    if (m_Waiting) {
        return false;
    }
    m_Waiting = true;
    return true;
}

}
