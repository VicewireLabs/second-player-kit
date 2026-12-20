#include "remote_state.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <numbers>

namespace remote {
namespace {

constexpr std::array<std::uint8_t, kHeaderBytes> kHeader{
    'V', 'W', 'R', 'M', 1, 0, kRecordBytes, 0, kSlots, 0, 0, 0, 0, 0, 0, 0,
};
constexpr auto kFullTurn = 2 * std::numbers::pi_v<float>;
constexpr std::uint64_t kDelayMs = 100;
constexpr std::uint64_t kExtrapolateMs = 100;
// Keep half the prediction window available for the next 20 Hz update.
constexpr auto kMaxBackdateMs = kDelayMs + kExtrapolateMs / 2;
constexpr std::uint64_t kMaxGapMs = 250;
constexpr float kTeleportSquared = 15.0f * 15.0f;

template <typename UInt>
UInt read_le(std::span<const std::uint8_t> bytes, std::size_t offset) {
    UInt value = 0;
    for (std::size_t i = 0; i < sizeof(UInt); ++i) {
        value |= static_cast<UInt>(bytes[offset + i]) << (8 * i);
    }
    return value;
}

float read_float(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return std::bit_cast<float>(read_le<std::uint32_t>(bytes, offset));
}

bool zeros(std::span<const std::uint8_t> bytes) {
    return std::all_of(bytes.begin(), bytes.end(), [](auto byte) { return byte == 0; });
}

bool valid_pose(const Pose& pose) {
    return plausible_position(pose.pos)
        && std::isfinite(pose.heading) && std::abs(pose.heading) <= 64.0f
        && distance_squared(pose.vel, {}) < 100.0f * 100.0f;
}

std::optional<Record> decode_record(std::span<const std::uint8_t> bytes) {
    Record record;
    record.kind = static_cast<Kind>(read_le<std::uint32_t>(bytes, 0));
    if (record.kind == Kind::Empty) {
        return zeros(bytes) ? std::optional{record} : std::nullopt;
    }
    record.key = {read_le<std::uint32_t>(bytes, 4), read_le<std::uint64_t>(bytes, 8)};
    record.received_ms = read_le<std::uint64_t>(bytes, 16);
    if (!record.key.peer || !record.key.generation) return std::nullopt;
    if (record.kind == Kind::Left) {
        return zeros(bytes.subspan(24)) ? std::optional{record} : std::nullopt;
    }
    if (record.kind != Kind::Pose) return std::nullopt;

    record.seq = read_le<std::uint32_t>(bytes, 24);
    record.pose.flags = read_le<std::uint32_t>(bytes, 28);
    for (std::size_t i = 0; i < 3; ++i) {
        record.pose.pos[i] = read_float(bytes, 32 + 4 * i);
        record.pose.vel[i] = read_float(bytes, 44 + 4 * i);
    }
    record.pose.heading = read_float(bytes, 56);
    record.pose.sender_ms = read_le<std::uint32_t>(bytes, 60);
    return valid_pose(record.pose) ? std::optional{record} : std::nullopt;
}

bool newer(std::uint32_t seq, std::uint32_t previous) {
    const auto delta = seq - previous;
    return delta != 0 && delta < 0x8000'0000u;
}

Pose interpolate(const Record& a, const Record& b, float alpha) {
    auto pose = a.pose;
    for (std::size_t i = 0; i < 3; ++i) {
        pose.pos[i] = std::lerp(a.pose.pos[i], b.pose.pos[i], alpha);
        pose.vel[i] = std::lerp(a.pose.vel[i], b.pose.vel[i], alpha);
    }
    pose.heading += alpha * std::remainder(b.pose.heading - a.pose.heading, kFullTurn);
    return pose;
}

}  // namespace

std::optional<Snapshot> decode(std::span<const std::uint8_t> bytes) {
    if (bytes.size() != Bytes{}.size() || !std::equal(kHeader.begin(), kHeader.end(), bytes.begin())) {
        return std::nullopt;
    }
    Snapshot result;
    for (std::size_t i = 0; i < kSlots; ++i) {
        const auto record = decode_record(bytes.subspan(kHeaderBytes + i * kRecordBytes, kRecordBytes));
        if (!record) return std::nullopt;
        if (record->kind == Kind::Pose) {
            for (std::size_t previous = 0; previous < i; ++previous) {
                if (result[previous].kind == Kind::Pose && result[previous].key.peer == record->key.peer) {
                    return std::nullopt;
                }
            }
        }
        result[i] = *record;
    }
    return result;
}

bool plausible_position(const Vec3& p) {
    return std::abs(p[0]) < 20'000.0f && std::abs(p[1]) < 20'000.0f && std::abs(p[2]) < 3000.0f
        && std::abs(p[0]) + std::abs(p[1]) > 1.0f;
}

float distance_squared(const Vec3& a, const Vec3& b) {
    const auto dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

float engine_heading(float radians) {
    const auto wrapped = std::fmod(radians, kFullTurn);
    return wrapped < 0 ? wrapped + kFullTurn : wrapped;
}

std::uint32_t seat(const Pose& pose) {
    return (pose.flags >> 24) & 7u;
}

const char* motion_name(const Pose& pose) {
    if (seat(pose) == 1) return "driver";
    if (seat(pose) == 2) return "passenger";
    const auto speed = std::hypot(pose.vel[0], pose.vel[1]);
    if (speed < 0.3f) return "idle";
    return speed < 3.0f ? "walk" : "run";
}

void Track::accept(const Record& r, std::uint64_t now) {
    if (r.kind == Kind::Empty || r.received_ms > now || r.key.generation < key_.generation) return;
    if (r.kind == Kind::Pose && now - r.received_ms >= kTimeoutMs) return;
    if (r.key.generation > key_.generation) {
        key_ = r.key;
        count_ = 0;
        left_ = false;
    }
    if (r.key != key_ || left_) return;
    if (r.kind == Kind::Left) {
        left_ = true;
        count_ = 0;
        return;
    }
    auto motion_ms = r.received_ms;
    std::optional<Pose> predicted;
    if (count_) {
        auto& previous = samples_[count_ - 1];
        auto& last = previous.record;
        if (r.seq == last.seq) {
            // The driver's datagram may precede our own confirmation. Accept
            // only the local marker on an otherwise identical mailbox record.
            const auto& p = r.pose;
            const auto bit = seat(p) == 1 ? kPairedDriver : seat(p) == 2 ? kPairedPassenger : 0u;
            if (bit && !(last.pose.flags & (kPairedDriver | kPairedPassenger))
                && p.flags == (last.pose.flags | bit) && p.sender_ms == last.pose.sender_ms
                && r.received_ms == last.received_ms && now - r.received_ms < kPairFreshMs
                && p.pos == last.pose.pos && p.vel == last.pose.vel && p.heading == last.pose.heading) {
                last.pose.flags |= bit;
            }
            return;
        }
        if (!newer(r.seq, last.seq) || r.received_ms < last.received_ms) return;
        const auto role = seat(r.pose);
        // Assigned driver/passenger roles identify shared-car samples. Their
        // epoch is bits 8..23 and can change without changing this peer's role.
        // On-foot legacy flags do not establish shared-car epoch semantics.
        const bool seat_epoch_changed = (role == 1 || role == 2)
            && ((r.pose.flags ^ last.pose.flags) & 0x00ffff00u) != 0;
        if (role != seat(last.pose) || seat_epoch_changed || distance_squared(r.pose.pos, last.pose.pos) > kTeleportSquared
            || r.received_ms - last.received_ms > kMaxGapMs) {
            count_ = 0;
        } else {
            // An on-foot burst can contain multiple samples in one local
            // millisecond. Use only the sender's relative spacing, including
            // u32 rollover. Repeated, regressing and discontinuous timestamps
            // fall back to local time. Never schedule into the future or
            // backdate beyond the existing interpolation + prediction window.
            const auto elapsed = r.received_ms - previous.motion_ms;
            const auto spacing = r.pose.sender_ms - last.pose.sender_ms;
            if (role == 0 && spacing && spacing <= kMaxGapMs) {
                if (spacing < elapsed) motion_ms -= std::min(elapsed - spacing, kMaxBackdateMs);
                if (elapsed > kDelayMs) predicted = raw_sample(r.received_ms);
            }
            if (motion_ms == previous.motion_ms) {
                previous.record = r;
                return;
            }
            if (motion_ms - previous.motion_ms > kMaxGapMs) count_ = 0;
        }
    }
    if (!count_) correction_ = {};
    if (count_ == samples_.size()) {
        std::move(samples_.begin() + 1, samples_.end(), samples_.begin());
        --count_;
    }
    samples_[count_++] = {r, motion_ms};
    if (count_ > 1 && predicted) settle(predicted->pos, r.received_ms);
}

float Track::correction_weight(std::uint64_t now) const {
    if (now < correction_at_ || now - correction_at_ >= kDelayMs) return 0;
    return 1.f - static_cast<float>(now - correction_at_) / static_cast<float>(kDelayMs);
}

void Track::settle(const Vec3& previous, std::uint64_t now) {
    // A delayed brake or turn can invalidate an otherwise valid prediction.
    // Ease out small errors over one render delay. Never hide large jumps
    // or renew a correction on every update from an already stopped peer.
    const auto current = raw_sample(now);
    if (!current) return;
    const auto error = distance_squared(previous, current->pos);
    if (error < 0.02f * 0.02f) return;
    const auto weight = correction_weight(now);
    for (std::size_t i = 0; i < 3; ++i) {
        correction_[i] = previous[i] - current->pos[i] + correction_[i] * weight;
    }
    if (distance_squared(correction_, {}) > 2.0f * 2.0f) correction_ = {};
    correction_at_ = now;
}

std::optional<Pose> Track::raw_sample(std::uint64_t now) const {
    if (!count_) return std::nullopt;
    const auto& last = samples_[count_ - 1];
    if (now < last.record.received_ms || now - last.record.received_ms >= kTimeoutMs) return std::nullopt;
    const auto time = now > kDelayMs ? now - kDelayMs : 0;
    if (time <= samples_[0].motion_ms) return samples_[0].record.pose;
    for (std::size_t i = 1; i < count_; ++i) {
        const auto& a = samples_[i - 1];
        const auto& b = samples_[i];
        if (time < b.motion_ms) {
            const auto alpha = static_cast<float>(time - a.motion_ms) / static_cast<float>(b.motion_ms - a.motion_ms);
            return interpolate(a.record, b.record, alpha);
        }
    }
    auto pose = last.record.pose;
    const auto ahead = time - last.motion_ms;
    const float dt = static_cast<float>(std::min(ahead, kExtrapolateMs)) / 1000.0f;
    for (std::size_t i = 0; i < 3; ++i) pose.pos[i] += pose.vel[i] * dt;
    if (ahead > kExtrapolateMs) pose.vel = {};
    return plausible_position(pose.pos) ? pose : last.record.pose;
}

std::optional<Pose> Track::sample(std::uint64_t now) const {
    auto pose = raw_sample(now);
    const auto weight = correction_weight(now);
    if (!pose || !weight) return pose;
    auto adjusted = pose->pos;
    for (std::size_t i = 0; i < 3; ++i) adjusted[i] += correction_[i] * weight;
    if (plausible_position(adjusted)) pose->pos = adjusted;
    return pose;
}

std::string_view trim(std::string_view text) {
    constexpr auto whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

Mode parse_mode(std::string_view text) {
    const auto setting = trim(text);
    if (setting == "on") return Mode::Wrapper;
    if (setting == "on ride") return Mode::Ride;
    if (setting == "on follow") return Mode::Follow;
    if (setting == "on gaits") return Mode::Gaits;
    if (setting == "on ambient") return Mode::Ambient;
    if (setting == "on lead") return Mode::Lead;
    if (setting == "on lead free") return Mode::LeadFree;
    if (setting == "on ghost") return Mode::Ghost;
    if (setting == "on ghost lead") return Mode::GhostLead;
    return Mode::Off;
}

std::optional<ModelList> parse_models(std::string_view text) {
    if (text.size() > kModelFileBytes) return std::nullopt;
    ModelList models;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        line = trim(line.substr(0, line.find('#')));
        if (line.empty()) continue;
        if (models.size == models.keys.size() || line.size() != 18 || !line.starts_with("0x")) return std::nullopt;
        std::uint64_t key = 0;
        const auto result = std::from_chars(line.data() + 2, line.data() + line.size(), key, 16);
        const auto used = models.keys.begin() + models.size;
        if (result.ec != std::errc{} || result.ptr != line.data() + line.size() || key <= UINT32_MAX
            || std::find(models.keys.begin(), used, key) != used) return std::nullopt;
        models.keys[models.size++] = key;
    }
    return models.size ? std::optional{models} : std::nullopt;
}

std::optional<Vec3> parse_point(std::string_view text) {
    text = trim(text.substr(0, text.find('#')));
    Vec3 point{};
    for (std::size_t i = 0; i < point.size(); ++i) {
        text = trim(text);
        const auto end = text.find_first_of(" \t,");
        const auto word = text.substr(0, end);
        const auto result = std::from_chars(word.data(), word.data() + word.size(), point[i]);
        if (word.empty() || result.ec != std::errc{} || result.ptr != word.data() + word.size()) return std::nullopt;
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    }
    if (!trim(text).empty() || !plausible_position(point)) return std::nullopt;
    return point;
}

}  // namespace remote
