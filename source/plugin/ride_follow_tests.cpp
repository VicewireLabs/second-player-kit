#include "ride_follow.hpp"

#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>

#define CHECK(expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while (false)

using namespace remote;
constexpr float pi = std::numbers::pi_v<float>;

float heading_error(float a, float b) { return std::abs(std::remainder(a - b, 2 * pi)); }

Pose trajectory(float t, bool moving) {
    // A 2.5 m/s left turn on a 20 m radius. Nothing here calls the SDK.
    constexpr float radius = 20, speed = 2.5f;
    const float angle = speed * t / radius;
    Pose p;
    p.pos = {100 + radius * (std::cos(angle) - 1), 200 + radius * std::sin(angle), 3};
    if (moving) p.vel = {-speed * std::sin(angle), speed * std::cos(angle), 0};
    p.heading = angle;
    return p;
}

void check_limits(const FollowCommand& command, float heading, float speed, float dt) {
    CHECK(std::isfinite(command.heading) && command.heading >= 0 && command.heading < 2 * pi);
    CHECK(command.speed >= 0 && command.speed <= 6.00001f);
    CHECK(heading_error(command.heading, heading) <= 0.8f * dt + 0.00001f);
    CHECK(command.speed - speed <= 2.0f * dt + 0.00001f);
    CHECK(speed - command.speed <= 4.0f * dt + 0.00001f);
}

void tracking(int hz) {
    const float dt = 1.0f / hz;
    Vec3 position{100, 199, 3};
    float heading = 0, speed = 2.5f, maximum_distance = 0, maximum_heading = 0;
    double distance_squared_sum = 0;
    int measured = 0;
    for (int frame = 0; frame < 20 * hz; ++frame) {
        const float time = static_cast<float>(frame) / hz;
        const bool moving = time < 12;
        const auto target = trajectory(std::min(time, 12.0f), moving);
        const auto command = follow_command(target, position, heading, speed, dt);
        CHECK(command);
        check_limits(*command, heading, speed, dt);
        heading = command->heading;
        speed = command->speed;
        position[0] -= std::sin(heading) * speed * dt;
        position[1] += std::cos(heading) * speed * dt;
        const float distance = std::hypot(target.pos[0] - position[0], target.pos[1] - position[1]);
        if (moving && time >= 2) {
            maximum_distance = std::max(maximum_distance, distance);
            maximum_heading = std::max(maximum_heading, heading_error(heading, target.heading));
            distance_squared_sum += distance * distance;
            ++measured;
        }
    }
    const auto end = trajectory(12, false);
    const float stop_distance = std::hypot(position[0] - end.pos[0], position[1] - end.pos[1]);
    CHECK(maximum_distance < 3);
    CHECK(maximum_heading < 0.5f);
    CHECK(stop_distance < 0.75f && speed < 0.01f);
    const Vec3 stopped = position;
    const float stopped_heading = heading;
    for (int n = 0; n < 2 * hz; ++n) {
        const auto command = follow_command(end, position, heading, speed, dt);
        CHECK(command && command->speed == 0 && heading_error(command->heading, stopped_heading) < 0.00001f);
        heading = command->heading;
    }
    CHECK(position == stopped);
    std::cout << hz << " Hz: max gap=" << maximum_distance
              << " m rms gap=" << std::sqrt(distance_squared_sum / measured)
              << " m max heading error=" << maximum_heading * 180 / pi
              << " deg final gap=" << stop_distance << " m speed=" << speed << " m/s\n";
}

void guards_and_wrap() {
    auto target = trajectory(0, false);
    const Vec3 position{100, 199, 3};
    CHECK(follow_command(target, position, 0, 0, 1.0f / 60));
    for (float dt : {0.0f, -0.1f, 0.101f, std::numeric_limits<float>::quiet_NaN()}) {
        CHECK(!follow_command(target, position, 0, 0, dt));
    }
    CHECK(!follow_command(target, position, 0, -0.1f, 0.02f));
    CHECK(!follow_command(target, position, 0, 6.1f, 0.02f));
    CHECK(!follow_command(target, position, pi, 1, 0.02f)); // Behind, not a U-turn.
    auto invalid = target;
    invalid.pos[1] += 31;
    CHECK(!follow_command(invalid, position, 0, 0, 0.02f));
    invalid = target;
    invalid.pos[2] += 3.1f;
    CHECK(!follow_command(invalid, position, 0, 0, 0.02f));
    invalid = target;
    invalid.vel[0] = 6.1f;
    CHECK(!follow_command(invalid, position, 0, 0, 0.02f));
    invalid.vel[0] = std::numeric_limits<float>::infinity();
    CHECK(!follow_command(invalid, position, 0, 0, 0.02f));
    invalid = target;
    invalid.heading = std::numeric_limits<float>::quiet_NaN();
    CHECK(!follow_command(invalid, position, 0, 0, 0.02f));
    Vec3 bad_position = position;
    bad_position[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!follow_command(target, bad_position, 0, 0, 0.02f));
    for (float start : {-0.01f, 2 * pi - 0.01f}) {
        const auto command = follow_command(target, position, start, 1, 0.02f);
        CHECK(command);
        check_limits(*command, start, 1, 0.02f);
        CHECK(heading_error(command->heading, 0) < 0.01f);
    }
    // A stationary target already behind but inside the stop region must
    // brake without turning around or trying to reverse.
    target.pos = {100, 198.8f, 3};
    const auto stop = follow_command(target, position, 0.7f, 1, 0.02f);
    CHECK(stop && heading_error(stop->heading, 0.7f) < 0.00001f && stop->speed < 1);
}

int main() {
    std::cout << std::fixed << std::setprecision(3);
    guards_and_wrap();
    for (int hz : {30, 60, 120}) tracking(hz);
    std::cout << "guards, bounds, wrap, forward turning, stopping and rest stability checked\n";
}
