#pragma once

#include <Wt/WApplication.h>

#include <cstddef>

namespace orca::web {

// Wt server push is one flag per session, while several independent jobs may
// complete asynchronously. Keep it enabled until the last active job releases.
class SessionUpdates
{
public:
    void acquire()
    {
        auto* application = Wt::WApplication::instance();
        if (!application)
            return;
        if (m_active++ == 0)
            application->enableUpdates(true);
    }

    void release()
    {
        auto* application = Wt::WApplication::instance();
        if (!application || m_active == 0)
            return;
        if (--m_active == 0)
            application->enableUpdates(false);
    }

    std::size_t active() const { return m_active; }

private:
    std::size_t m_active{0};
};

} // namespace orca::web
