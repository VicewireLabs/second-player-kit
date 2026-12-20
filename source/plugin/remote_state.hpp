#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace remote {

inline constexpr std::size_t kSlots = 8;
inline constexpr std::size_t kHeaderBytes = 16;
inline constexpr std::size_t kRecordBytes = 64;
inline constexpr std::uint64_t kTimeoutMs = 3000;
inline constexpr std::uint64_t kPairFreshMs = 250;
// Set by the local network worker only after matching both relay echoes.
inline constexpr std::uint32_t kPairedDriver = 1u << 30;
inline constexpr std::uint32_t kPairedPassenger = 1u << 31;
inline constexpr std::size_t kModelFileBytes = 4096;

using Bytes = std::array<std::uint8_t, kHeaderBytes + kSlots * kRecordBytes>;
using Vec3 = std::array<float, 3>;

struct Key {
    std::uint32_t peer = 0;
    std::uint64_t generation = 0;
    bool operator==(const Key&) const = default;
};

enum class Kind : std::uint32_t { Empty, Pose, Left };

struct Pose {
    Vec3 pos{};
    Vec3 vel{};
    float heading = 0;
    std::uint32_t flags = 0;
    std::uint32_t sender_ms = 0;
};

// A locomotion hint for each interpolated peer. No game animation IDs cross
// the wire, and two seats are discrete states rather than a blended pose.
const char* motion_name(const Pose& pose);

struct Record {
    Kind kind = Kind::Empty;
    Key key{};
    std::uint64_t received_ms = 0;
    std::uint32_t seq = 0;
    Pose pose{};
};

using Snapshot = std::array<Record, kSlots>;

std::optional<Snapshot> decode(std::span<const std::uint8_t> bytes);
bool plausible_position(const Vec3& position);
float distance_squared(const Vec3& a, const Vec3& b);
float engine_heading(float radians);
std::uint32_t seat(const Pose& pose);

class Track {
public:
    void accept(const Record& record, std::uint64_t now);
    std::optional<Pose> sample(std::uint64_t now) const;
    // Seat decisions use the last accepted record, never an interpolated flag.
    const Record* latest() const { return count_ ? &samples_[count_ - 1].record : nullptr; }
    Key key() const { return key_; }

private:
    std::optional<Pose> raw_sample(std::uint64_t now) const;
    float correction_weight(std::uint64_t now) const;
    void settle(const Vec3& previous, std::uint64_t now);
    Vec3 correction_{};
    std::uint64_t correction_at_ = 0;
    Key key_{};
    bool left_ = false;
    struct Frame {
        Record record{};
        std::uint64_t motion_ms = 0; // Rendering only. Never authorizes a seat or extends a lifetime.
    };
    std::array<Frame, 8> samples_{};
    std::size_t count_ = 0;
};

std::string_view trim(std::string_view text);
enum class Mode { Off, Wrapper, Ambient, Lead, LeadFree, Ghost, GhostLead, Ride, Follow, Gaits };
Mode parse_mode(std::string_view text);

// Candidate mailbox extension. Only the local equipped key is sampled today.
struct OutfitRecord {
    std::uint64_t model = 0;
    std::uint32_t equipped_key = 0;
    std::uint16_t version = 1;
    std::uint16_t reserved = 0;
};
static_assert(sizeof(OutfitRecord) == 16);

struct ModelList {
    std::array<std::uint64_t, 8> keys{};
    std::size_t size = 0;
};

std::optional<ModelList> parse_models(std::string_view text);

// The meeting point in remote_meet.txt: "x y z" in world metres. Both PCs carry the same point, so both
// players end up standing together without either of them travelling.
std::optional<Vec3> parse_point(std::string_view text);

}  // namespace remote
