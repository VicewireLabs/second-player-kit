#pragma once

#include "remote_state.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace remote {

struct FollowCommand {
    float heading;
    float speed;
};

// Opt-in, forward-only parking-lot controller, not road navigation. All input
// and output speeds are limited to 6 m/s, yaw to 0.8 rad/s, acceleration to
// 2 m/s^2 and braking to 4 m/s^2. Reject gaps >30 m or >3 m vertically:
// a teleport, another road level, or a lost peer is not a chase instruction.
// The caller must stop/release its guarded test car on nullopt. This pure API
// cannot check record freshness, ownership, collisions, or the local occupant.
inline std::optional<FollowCommand> follow_command(
    const Pose& target, const Vec3& vehicle_pos, float vehicle_heading,
    float vehicle_speed, float dt_seconds) {
    constexpr float max_speed = 6.0f;
    constexpr float acceleration = 2.0f;
    constexpr float braking = 4.0f;
    constexpr float yaw_rate = 0.8f;
    constexpr float stop_radius = 0.5f;
    constexpr float full_turn = 2.0f * std::numbers::pi_v<float>;
    if (!plausible_position(target.pos) || !plausible_position(vehicle_pos)
        || !std::isfinite(target.heading) || std::abs(target.heading) > 64
        || !std::isfinite(vehicle_heading) || std::abs(vehicle_heading) > 64
        || !std::isfinite(vehicle_speed) || vehicle_speed < 0 || vehicle_speed > max_speed
        || !std::isfinite(dt_seconds) || dt_seconds <= 0 || dt_seconds > 0.1f) return std::nullopt;
    for (float component : target.vel) if (!std::isfinite(component)) return std::nullopt;
    const float target_speed = std::hypot(target.vel[0], target.vel[1], target.vel[2]);
    if (target_speed > max_speed) return std::nullopt;
    const float dx = target.pos[0] - vehicle_pos[0];
    const float dy = target.pos[1] - vehicle_pos[1];
    const float distance = std::hypot(dx, dy);
    if (distance > 30 || std::abs(target.pos[2] - vehicle_pos[2]) > 3) return std::nullopt;
    const bool stationary = target_speed < 0.25f;
    const bool at_goal = stationary && distance <= stop_radius;
    float turn = 0;
    if (!at_goal) {
        // Aim slightly ahead of a moving peer. Engine heading zero is +Y;
        // positive heading turns toward -X. Never rotate onto a target behind us.
        const float aim_x = dx + (stationary ? 0 : 0.35f * target.vel[0]);
        const float aim_y = dy + (stationary ? 0 : 0.35f * target.vel[1]);
        if (std::hypot(aim_x, aim_y) > 0.001f) {
            turn = std::remainder(std::atan2(-aim_x, aim_y) - vehicle_heading, full_turn);
            if (distance > stop_radius && std::abs(turn) > 100.0f * std::numbers::pi_v<float> / 180.0f) return std::nullopt;
        }
    }
    float wanted = at_goal ? 0.0f : stationary ? distance : target_speed + 0.9f * (distance - 1.0f);
    wanted = std::clamp(wanted, 0.0f, max_speed) * std::max(0.0f, std::cos(turn));
    if (stationary) wanted = std::min(wanted, std::sqrt(2 * braking * std::max(0.0f, distance - stop_radius)));
    const float speed = std::clamp(wanted, std::max(0.0f, vehicle_speed - braking * dt_seconds),
                                 std::min(max_speed, vehicle_speed + acceleration * dt_seconds));
    float heading = std::fmod(vehicle_heading + std::clamp(turn, -yaw_rate * dt_seconds, yaw_rate * dt_seconds), full_turn);
    if (heading < 0) heading += full_turn;
    return FollowCommand{heading, speed};
}

}  // namespace remote
