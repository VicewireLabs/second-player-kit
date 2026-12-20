#include "gait_profile.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

#define CHECK(message, expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " << message << '\n'; std::exit(1); } } while (false)

using namespace remote;

void learn(GaitProfile& profile, Gait gait, float value, std::uint64_t start) {
    profile.observe(gait, value, start);
    profile.observe(gait, value, start + 50);
    profile.observe(gait, value, start + 100);
}

void calibration() {
    GaitProfile profile;
    CHECK("an empty profile invents no ratios", !profile.ready() && !profile.ratio(Gait::Idle));
    profile.observe(Gait::Idle, 0.1f, 0);
    profile.observe(Gait::Idle, 0.11f, 30);
    profile.observe(Gait::Idle, 0.1f, 60);
    CHECK("three fast samples are insufficient", !profile.ratio(Gait::Idle));
    profile.observe(Gait::Idle, 0.11f, 100);
    CHECK("stable measurements learn their mean", profile.ratio(Gait::Idle) && std::abs(*profile.ratio(Gait::Idle) - 0.105f) < 0.00001f);
    learn(profile, Gait::Run, 2.4f, 200);
    CHECK("partial calibration is not ready", !profile.ready());
    learn(profile, Gait::Walk, 1.2f, 400);
    CHECK("capture order need not match gait order", profile.ready());
    learn(profile, Gait::Walk, 8.0f, 600);
    CHECK("later samples cannot overwrite established values", profile.ratio(Gait::Walk) == 1.2f);
    profile.interrupt();
    CHECK("interrupt preserves all learned values", profile.ready() && profile.ratio(Gait::Run) == 2.4f);
    profile = {};
    CHECK("value initialization resets the whole profile", !profile.ready() && !profile.ratio(Gait::Walk));
    learn(profile, Gait::Idle, 0, 0);
    learn(profile, Gait::Walk, 5, 200);
    learn(profile, Gait::Run, 10, 400);
    CHECK("inclusive sanity endpoints are valid measurements", profile.ready());
}

void interruptions_and_invalid_data() {
    GaitProfile profile;
    profile.observe(Gait::Walk, 1, 0);
    profile.observe(Gait::Walk, 1, 50);
    profile.interrupt();
    profile.observe(Gait::Walk, 1, 100);
    CHECK("an interruption prevents completing the old streak", !profile.ratio(Gait::Walk));
    profile.observe(Gait::Walk, 1, 150);
    profile.observe(Gait::Walk, 1, 200);
    CHECK("a fresh uninterrupted streak can learn", profile.ratio(Gait::Walk) == 1);
    for (float bad : {-0.01f, 10.01f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        GaitProfile invalid;
        invalid.observe(Gait::Idle, 0, 0);
        invalid.observe(Gait::Idle, bad, 50);
        invalid.observe(Gait::Idle, 0, 100);
        CHECK("invalid engine data breaks calibration without learning", !invalid.ratio(Gait::Idle));
        invalid.observe(Gait::Idle, 0, 150);
        invalid.observe(Gait::Idle, 0, 200);
        CHECK("valid reads recover after invalid data", invalid.ratio(Gait::Idle) == 0);
    }
    GaitProfile outlier;
    outlier.observe(Gait::Run, 2, 0);
    outlier.observe(Gait::Run, 8, 50);
    learn(outlier, Gait::Run, 2, 100);
    CHECK("an isolated finite outlier is not averaged into calibration", outlier.ratio(Gait::Run) == 2);
    GaitProfile gaps;
    gaps.observe(Gait::Idle, 0, 0);
    gaps.observe(Gait::Idle, 0, 200);
    gaps.observe(Gait::Idle, 0, 401);
    CHECK("a gap over 200ms restarts the streak", !gaps.ratio(Gait::Idle));
    gaps.observe(Gait::Idle, 0, 601);
    gaps.observe(Gait::Idle, 0, 801);
    CHECK("200ms gaps are accepted", gaps.ratio(Gait::Idle) == 0);
    GaitProfile order;
    order.observe(Gait::Walk, 1, 100);
    order.observe(Gait::Walk, 1, 100);
    order.observe(Gait::Walk, 1, 50);
    order.observe(Gait::Walk, 1, 200);
    CHECK("duplicate and regressing timestamps cannot inflate the count", !order.ratio(Gait::Walk));
    order.observe(Gait::Walk, 1, 250);
    CHECK("three increasing timestamps establish a stable streak", order.ratio(Gait::Walk) == 1);
    GaitProfile change;
    change.observe(Gait::Walk, 1, 0);
    change.observe(Gait::Idle, 0, 50);
    change.observe(Gait::Walk, 1, 100);
    CHECK("changing gait interrupts the old gait's streak", !change.ratio(Gait::Walk));
}

void conflicts() {
    for (float bad_walk : {0.5f, 1.0f, 3.0f}) {
        GaitProfile profile;
        learn(profile, Gait::Idle, 1, 0);
        learn(profile, Gait::Walk, bad_walk, 200);
        learn(profile, Gait::Run, 2, 400);
        CHECK("equal or reversed triplets discard all calibration", !profile.ready() && !profile.ratio(Gait::Idle)
            && !profile.ratio(Gait::Walk) && !profile.ratio(Gait::Run));
        learn(profile, Gait::Idle, 0, 600);
        learn(profile, Gait::Walk, 1, 800);
        learn(profile, Gait::Run, 2, 1000);
        CHECK("a conflicting triplet allows a clean recalibration", profile.ready());
    }
}

void hysteresis() {
    Pose pose;
    const auto classify = [&](float speed, Gait previous) {
        pose.vel = {speed, 0, 0};
        return requested_gait(pose, previous);
    };
    CHECK("idle does not chatter at the old threshold", classify(0.31f, Gait::Idle) == Gait::Idle);
    CHECK("walking persists above idle entry", classify(0.29f, Gait::Walk) == Gait::Walk);
    CHECK("clear movement leaves idle", classify(0.41f, Gait::Idle) == Gait::Walk);
    CHECK("near rest enters idle", classify(0.19f, Gait::Walk) == Gait::Idle);
    CHECK("walking does not chatter into running", classify(3.1f, Gait::Walk) == Gait::Walk);
    CHECK("running persists near the old threshold", classify(2.9f, Gait::Run) == Gait::Run);
    CHECK("clear acceleration enters run", classify(3.3f, Gait::Walk) == Gait::Run);
    CHECK("clear deceleration leaves run", classify(2.7f, Gait::Run) == Gait::Walk);
    CHECK("stopping a run enters idle directly", classify(0, Gait::Run) == Gait::Idle);
    pose.vel = {0, 0, 4};
    CHECK("vertical motion does not imply running", requested_gait(pose, Gait::Walk) == Gait::Idle);
}

int main() {
    calibration();
    interruptions_and_invalid_data();
    conflicts();
    hysteresis();
    std::cout << "4 groups checked: measured calibration, interruptions and invalid reads, ordered triplets, gait hysteresis\n";
}
