#pragma once

#include "remote_state.hpp"

#include <algorithm>
#include <cmath>

namespace remote {

enum class Gait { Idle, Walk, Run };

// Experimental calibration from engine reads, never a table of guessed blends.
// A stable streak spans >=100 ms, has >=3 samples, no gap >200 ms, and
// max-min <=0.02 ratio units. The stored value is their measured mean.
class GaitProfile {
public:
    void observe(Gait kind, float value, std::uint64_t now_ms) {
        if (last_seen_ && now_ms <= *last_seen_) return;
        last_seen_ = now_ms;
        const auto index = static_cast<std::size_t>(kind);
        if (index >= learned_.size() || !std::isfinite(value) || value < 0 || value > 10) {
            interrupt();
            return;
        }
        if (learned_[index]) {
            // Neither one anomalous read nor a later stable stance overwrites
            // an established value. Explicit reset is required to learn anew.
            interrupt();
            return;
        }
        if (!streak_ || kind != streak_->kind || now_ms - streak_->last > 200
            || std::max(streak_->high, value) - std::min(streak_->low, value) > 0.02f) {
            streak_ = Streak{kind, now_ms, now_ms, value, value, value, 1};
            return;
        }
        auto& streak = *streak_;
        streak.last = now_ms;
        streak.low = std::min(streak.low, value);
        streak.high = std::max(streak.high, value);
        streak.sum += value;
        ++streak.count;
        if (streak.count < 3 || now_ms - streak.first < 100) return;
        learned_[index] = static_cast<float>(streak.sum / streak.count);
        interrupt();
        if (learned_[0] && learned_[1] && learned_[2]
            && !(*learned_[0] < *learned_[1] && *learned_[1] < *learned_[2])) {
            // A contradictory triplet cannot be repaired with guessed values
            // or by retaining a mixture of incompatible calibration sessions.
            learned_ = {};
        }
    }

    void interrupt() { streak_.reset(); }
    bool ready() const { return learned_[0] && learned_[1] && learned_[2]; }
    std::optional<float> ratio(Gait kind) const {
        const auto index = static_cast<std::size_t>(kind);
        return index < learned_.size() ? learned_[index] : std::nullopt;
    }

private:
    struct Streak {
        Gait kind;
        std::uint64_t first, last;
        float low, high;
        double sum;
        std::uint64_t count;
    };
    std::array<std::optional<float>, 3> learned_{};
    std::optional<Streak> streak_;
    std::optional<std::uint64_t> last_seen_;
};

// Horizontal-speed classification around the existing 0.3 and 3.0 m/s
// boundaries. Caller gates seat assignment, freshness and plausible motion.
inline Gait requested_gait(const Pose& pose, Gait previous) {
    const float speed = std::hypot(pose.vel[0], pose.vel[1]);
    if (!std::isfinite(speed)) return previous;
    if (speed <= 0.2f) return Gait::Idle;
    if (previous == Gait::Idle && speed < 0.4f) return Gait::Idle;
    if (previous == Gait::Run && speed >= 2.8f) return Gait::Run;
    return speed >= 3.2f ? Gait::Run : Gait::Walk;
}

}  // namespace remote
