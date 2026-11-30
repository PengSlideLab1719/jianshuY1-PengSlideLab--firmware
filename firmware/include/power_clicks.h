#pragma once
#include <stdint.h>

class PowerClicks {
public:
    enum class Action { None, Lock, Confirm, PowerOff };

    Action press(uint32_t at) {
        if (!pending_) return Action::None;
        if (at - releasedAt_ > DoubleClickMs) return flush();
        secondPress_ = true;
        return Action::None;
    }

    Action release(uint32_t at) {
        if (pending_) {
            const bool doubleClick = secondPress_;
            flush();
            return doubleClick ? Action::Confirm : Action::Lock;
        }
        releasedAt_ = at;
        pending_ = true;
        return Action::None;
    }

    Action hold() {
        flush();
        return Action::PowerOff;
    }

    Action expire(uint32_t now) {
        return pending_ && !secondPress_ && now - releasedAt_ > DoubleClickMs ? flush() : Action::None;
    }

    Action flush() {
        if (!pending_) return Action::None;
        pending_ = secondPress_ = false;
        return Action::Lock;
    }

private:
    static constexpr uint32_t DoubleClickMs = 380;
    uint32_t releasedAt_ = 0;
    bool pending_ = false;
    bool secondPress_ = false;
};
