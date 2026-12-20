#include "remote_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
#include <string>

#define CHECK(expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while (false)

using namespace remote;

Bytes fixture() {
    // The same bytes the Rust encoder test writes for one pose and one leave.
    constexpr std::uint8_t prefix[] = {
        'V', 'W', 'R', 'M', 1, 0, 64, 0, 8, 0, 0, 0, 0, 0, 0, 0,
        1, 0, 0, 0, 0x78, 0x56, 0x34, 0x12, 1, 0, 0, 0, 0, 0, 0, 0,
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xc0, 0xd0, 0xe0, 0xf0, 0x42, 0, 0, 0,
        0, 0, 0xcb, 0x42, 0, 0x40, 0x4a, 0xc3, 0, 0, 0x48, 0x41, 0, 0, 0x80, 0x3f,
        0, 0, 0, 0x40, 0, 0, 0x40, 0xc0, 0, 0, 0xc0, 0xbf, 4, 3, 2, 1,
        2, 0, 0, 0, 77, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0,
        0x99, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
    };
    Bytes bytes{};
    std::copy(std::begin(prefix), std::end(prefix), bytes.begin());
    return bytes;
}

void wire() {
    auto bytes = fixture();
    const auto decoded = decode(bytes);
    CHECK(decoded);
    const auto& [kind, key, tick, seq, pose] = (*decoded)[0];
    CHECK((kind == Kind::Pose && key == Key{0x12345678, 1}));
    CHECK(tick == 0x1122334455667788ULL && seq == 0xf0e0d0c0);
    CHECK((pose.pos == Vec3{101.5f, -202.25f, 12.5f}));
    CHECK((pose.vel == Vec3{1.0f, 2.0f, -3.0f}));
    CHECK(pose.heading == -1.5f && pose.flags == 0x42 && pose.sender_ms == 0x01020304);
    const auto& left = (*decoded)[1];
    CHECK((left.kind == Kind::Left && left.key == Key{77, 2} && left.received_ms == 0x1122334455667799ULL));
    CHECK((*decoded)[2].kind == Kind::Empty && (*decoded)[7].kind == Kind::Empty);

    // One live pose per peer, including reconnect generations.
    for (const auto generation : {1, 2}) {
        bytes = fixture();
        std::copy_n(bytes.begin() + kHeaderBytes, kRecordBytes,
                    bytes.begin() + kHeaderBytes + 2 * kRecordBytes);
        bytes[kHeaderBytes + 2 * kRecordBytes + 8] = static_cast<std::uint8_t>(generation);
        CHECK(!decode(bytes));
    }
    bytes = fixture();

    CHECK(!decode(std::span(bytes).first(bytes.size() - 1)));
    bytes[4] = 2;
    CHECK(!decode(bytes));
    bytes = fixture();
    bytes[8] = 9;
    CHECK(!decode(bytes));
    bytes = fixture();
    bytes[16] = 99;
    CHECK(!decode(bytes));
    bytes = fixture();
    bytes[50] = 0xc0;
    bytes[51] = 0x7f;  // NaN x position
    CHECK(!decode(bytes));
    bytes = fixture();
    bytes[104] = 1;  // Leave records have no state payload.
    CHECK(!decode(bytes));
}

Record pose(std::uint64_t tick, std::uint32_t seq, float x, float heading = 0) {
    return {Kind::Pose, {7, 1}, tick, seq, {{x, 20, 3}, {2, 0, 0}, heading}};
}

void interpolation() {
    Track track;
    constexpr auto pi = std::numbers::pi_v<float>;
    track.accept(pose(1000, 1, 101, pi - 0.1f), 1000);
    track.accept(pose(1050, 2, 102, -pi + 0.1f), 1050);
    const auto middle = track.sample(1125);
    CHECK(middle && middle->pos[0] == 101.5f && std::abs(middle->heading - pi) < 0.001f);
    CHECK(track.sample(1175)->pos[0] == 102.05f);
    CHECK(track.sample(1400)->pos[0] == 102.2f);  // At most 100 ms of prediction.
    CHECK(std::abs(engine_heading(-pi / 2) - 3 * pi / 2) < 0.001f);

    track.accept(pose(1100, 3, 160), 1100);
    CHECK(track.sample(1100)->pos[0] == 160);  // Teleport snaps.
    track.accept(pose(1500, 4, 161), 1500);
    CHECK(track.sample(1500)->pos[0] == 161);  // A gap breaks the interpolation window.
    for (std::uint32_t n = 0; n < 10; ++n) track.accept(pose(1550 + 50 * n, 5 + n, 162.0f + n), 1550 + 50 * n);
    CHECK(track.sample(2075)->pos[0] == 170.5f);
}

void locomotion() {
    Track a, b;
    auto p = pose(1000, 1, 10);
    a.accept(p, 1000);
    p.key.peer = 8;
    p.pose.vel = {4, 0, 0};
    b.accept(p, 1000);
    CHECK(std::string_view(motion_name(*a.sample(1000))) == "walk");
    CHECK(std::string_view(motion_name(*b.sample(1000))) == "run");
    CHECK(std::string_view(motion_name(*b.sample(1201))) == "idle");
    p = pose(1050, 2, 12);
    p.pose.flags = 1u << 24;
    a.accept(p, 1050);
    CHECK(a.sample(1050)->pos[0] == 12);
    CHECK(std::string_view(motion_name(*a.sample(1050))) == "driver");
    p = pose(1100, 3, 13);
    p.pose.flags = 2u << 24;
    a.accept(p, 1100);
    CHECK(std::string_view(motion_name(*a.sample(1100))) == "passenger");
    CHECK(a.sample(1100)->pos[0] == 13);
    CHECK(b.sample(1100)->pos[0] == 10);

    // Relay epochs occupy bits 8..23, independent of the assigned seat.
    // A teammate joining/leaving can advance an unchanged driver's or
    // passenger's epoch and stop the car. Do not blend across that boundary.
    for (const auto role : {1u << 24, 2u << 24}) {
        for (const auto old_epoch : {1u, 65535u}) {
            Track seated;
            auto before = pose(1000, 10, 100);
            before.pose.vel = {20, 0, 0};
            before.pose.flags = role | (old_epoch << 8);
            auto after = pose(1050, 11, 101);
            after.pose.vel = {};
            after.pose.flags = role | (((old_epoch + 1) & 0xffffu) << 8);
            seated.accept(before, 1000);
            seated.accept(after, 1050);
            const auto sample = seated.sample(1125);
            CHECK(sample && sample->pos == after.pose.pos);
            CHECK(sample->vel == after.pose.vel);
            CHECK(sample->flags == after.pose.flags);
        }
    }
    // Ordinary on-foot flags have no shared-car marker. Changes in these
    // bits must retain the normal movement interpolation in legacy mode.
    Track legacy;
    auto before = pose(1000, 10, 100);
    before.pose.vel = {20, 0, 0};
    before.pose.flags = 0x00000101u;
    auto after = pose(1050, 11, 101);
    after.pose.vel = {};
    after.pose.flags = 0x00000201u;
    legacy.accept(before, 1000);
    legacy.accept(after, 1050);
    CHECK(legacy.sample(1125)->pos[0] == 100.5f);
    CHECK(legacy.sample(1125)->vel[0] == 10.0f);

    // A stable seat epoch still interpolates normally.
    Track stable;
    before.pose.flags = after.pose.flags = (1u << 24) | (3u << 8);
    stable.accept(before, 1000);
    stable.accept(after, 1050);
    CHECK(stable.sample(1125)->pos[0] == 100.5f);
    CHECK(stable.sample(1125)->vel[0] == 10.0f);
}

void lifetimes() {
    Track track;
    track.accept(pose(1000, UINT32_MAX, 100), 1000);
    track.accept(pose(1050, 0, 101), 1050);
    track.accept(pose(1100, UINT32_MAX, 199), 1100);
    track.accept(pose(1110, 0, 199), 1110);
    track.accept(pose(1030, 1, 199), 1110);  // Clock regression.
    CHECK(track.sample(1250)->pos[0] == 101.2f);
    CHECK(track.sample(4049));
    CHECK(!track.sample(4050));
    track.accept({Kind::Left, {7, 1}, 4050}, 4050);
    track.accept(pose(4060, 1, 102), 4060);
    CHECK(!track.sample(4060));
    auto fresh = pose(4100, 1, 110);
    fresh.key.generation = 2;
    track.accept(fresh, 4099);  // Future record waits for the local clock.
    CHECK(!track.sample(4099));
    track.accept(fresh, 4100);
    CHECK(track.sample(4100)->pos[0] == 110);
    track.accept({Kind::Left, {7, 1}, 4101}, 4101);
    CHECK(track.sample(4101));
    fresh.key.generation = 3;
    track.accept(fresh, 7200);  // Already expired when first read.
    CHECK(track.key().generation == 2);
    CHECK(!track.sample(7200));
}

void paired_confirmation() {
    for (const auto role : {1u, 2u}) {
        const auto bit = role == 1 ? (1u << 30) : (1u << 31);
        Track track;
        auto ordinary = pose(3000, 90, 120);
        ordinary.pose.flags = (role << 24) | (3u << 8);
        track.accept(ordinary, 3000);
        auto ack = ordinary;
        ack.pose.flags |= bit;
        for (int i = 0; i < 8; ++i) {
            auto changed = ack;
            if (i == 0) ++changed.received_ms;
            if (i == 1) ++changed.pose.sender_ms;
            if (i == 2) changed.pose.heading = 1.25f;
            if (i == 3) changed.pose.vel[0] += 1;
            if (i == 4) changed.pose.pos[1] += 1;
            if (i == 5) changed.pose.flags += 256;
            if (i == 6) changed.pose.flags |= 3u << 30;
            if (i == 7) changed.pose.flags = ordinary.pose.flags | ((3u << 30) ^ bit);
            track.accept(changed, 3002);
            CHECK(track.latest()->pose.flags == ordinary.pose.flags);
        }
        track.accept(ack, 3005);
        CHECK(track.latest()->pose.flags == ack.pose.flags);
        CHECK(track.latest()->received_ms == 3000 && track.latest()->seq == 90);
        track.accept(ordinary, 3020);
        CHECK(track.latest()->pose.flags == ack.pose.flags);
        CHECK(!track.sample(3000 + kTimeoutMs));
        Track stale;
        stale.accept(ordinary, 3000);
        stale.accept(ack, 3250);
        CHECK(stale.latest()->pose.flags == ordinary.pose.flags);
    }
}

void settings() {
    CHECK(parse_mode(" on\r\n") == Mode::Wrapper);
    CHECK(parse_mode("on ride\n") == Mode::Ride);
    CHECK(parse_mode("on ride extra") == Mode::Off);
    CHECK(parse_mode("on follow") == Mode::Follow);
    CHECK(parse_mode("on follow extra") == Mode::Off);
    CHECK(parse_mode("on gaits") == Mode::Gaits);
    CHECK(parse_mode("on gaits extra") == Mode::Off);
    CHECK(parse_mode("") == Mode::Off && parse_mode("off") == Mode::Off && parse_mode("only") == Mode::Off);
    const auto list = parse_models("# one\r\n 0x6B13B6B43F959856 # comment\n0x1000000000000000\n");
    CHECK(list && list->size == 2 && list->keys[0] == 0x6B13B6B43F959856ULL);
    CHECK(!parse_models("") && !parse_models("0x3F959856") && !parse_models("0x0000000000000000"));
    CHECK(!parse_models("0x6B13B6B43F95985G"));
    CHECK(!parse_models("0x6B13B6B43F959856\n0x6B13B6B43F959856"));
    CHECK(!parse_models(std::string(kModelFileBytes + 1, ' ')));
    std::string too_many;
    for (char digit = '1'; digit <= '9'; ++digit) too_many += std::string("0x6B13B6B43F95985") + digit + '\n';
    CHECK(!parse_models(too_many));
}

int main() {
    wire();
    interpolation();
    locomotion();
    lifetimes();
    paired_confirmation();
    settings();
    std::cout << "6 groups passed: mailbox, interpolation, locomotion, lifetimes, paired confirmation, settings\n";
}
