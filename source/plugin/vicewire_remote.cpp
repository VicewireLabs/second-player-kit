#include "remote_state.hpp"
#include "ride_follow.hpp"
#include "gait_profile.hpp"

#include <shvi/natives_full.hpp>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>

namespace {

namespace A = shvi::nativedb::all;
namespace fs = std::filesystem;
using remote::Key;
using remote::Mode;
using remote::Pose;
using remote::Vec3;
using Ref = shvi_entity_ref;
using Ms = std::uint64_t;
using Model = std::uint64_t;

constexpr std::uint32_t kXboxBuild = 1794606036u;
constexpr std::uint32_t kNativeProgram = 0x48391B87u;
constexpr std::uint32_t kCreatePed = 0x18247u;
constexpr std::uint32_t kBuildPoll = 250;
constexpr std::uint32_t kStatusInterval = 1000;
constexpr DWORD kStatusBytes = 4096;
constexpr Ms kConfigPoll = 250;
constexpr Ms kTaskTimeout = 10000;
constexpr Ms kTaskBackoff = 30000;
constexpr Ms kSpawnDelay = 500;
constexpr Ms kSpawnWaitNotice = 3000;
constexpr Ms kDeleteDelay = 250;
constexpr unsigned kSpawnTries = 5;
constexpr unsigned kDeleteTries = 8;
constexpr int kTaskComplete = 5;
constexpr int kTaskCanceled = 6;
constexpr int kTaskFailed = 7;
// Meeting point (remote_meet.txt): the local player is teleported there once the world is up.
constexpr float kMeetNear = 30.0f;
constexpr Ms kMeetSettle = 20000;
constexpr Ms kMeetCheck = 8000;
constexpr Ms kMeetTimeout = 45000;
constexpr unsigned kMeetTries = 3;
constexpr float kEnterRadius = 120.0f;
constexpr float kLeaveRadius = 160.0f;
// About 300 entities are in the ped pool in the city (birds included): 128 missed most of the street.
constexpr int kAmbientPoolLimit = 1024;
// Measured in the running game on 2026-11-30 with the console plugin (peds detail): walking pedestrians and
// drivers report population type 6; type 4 is birds and posed scenario people; 5 was never seen.
constexpr std::uint32_t kRandomAmbientPopulation = 6;
constexpr const char* kEquippedOutfit = "_0xC876053467457493";

fs::path g_shvi_dir;
bool g_heap_ok = false;

fs::path plugin_settings_dir() {
    // SHVI_THIS_MODULE is an address inside this module, not its HMODULE.
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(SHVI_THIS_MODULE), &module)) return {};
    wchar_t path[4096];
    const auto len = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (!len || len >= std::size(path)) return {};
    return fs::path(path).parent_path().parent_path();
}

// Missing is distinct from unreadable. Bound both the reads and the allocations.
std::optional<std::string> read_file(const fs::path& path, DWORD limit) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::string{};
        return std::nullopt;
    }
    std::array<char, std::max<std::size_t>(remote::kModelFileBytes, kStatusBytes) + 1> data{};
    DWORD read = 0;
    const bool ok = ReadFile(file, data.data(), limit + 1, &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!ok || read > limit) return std::nullopt;
    return std::string(data.data(), read);
}

class Mailbox {
public:
    Mailbox() = default;
    Mailbox(const Mailbox&) = delete;
    Mailbox& operator=(const Mailbox&) = delete;
    ~Mailbox() { close(); }

    bool open() {
        if (view_) return true;
        const auto prefix = L"Local\\VicewireRemote-v1-" + std::to_wstring(GetCurrentProcessId());
        HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, (prefix + L"-data").c_str());
        if (!section) return false;
        view_ = MapViewOfFile(section, FILE_MAP_READ, 0, 0, remote::Bytes{}.size());
        CloseHandle(section);
        if (!view_) return false;
        mutex_ = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (prefix + L"-lock").c_str());
        if (!mutex_) close();
        return mutex_ != nullptr;
    }

    void close() {
        if (view_) UnmapViewOfFile(view_);
        if (mutex_) CloseHandle(mutex_);
        view_ = nullptr;
        mutex_ = nullptr;
    }

    bool attached() const { return view_ != nullptr; }

    bool copy(remote::Bytes& bytes) const {
        if (!view_) return false;
        switch (WaitForSingleObject(mutex_, 0)) {
        case WAIT_OBJECT_0:
            std::memcpy(bytes.data(), view_, bytes.size());
            return ReleaseMutex(mutex_) != FALSE;
        case WAIT_ABANDONED:
            ReleaseMutex(mutex_);
            return false;
        default:
            return false;
        }
    }

private:
    const void* view_ = nullptr;
    HANDLE mutex_ = nullptr;
};

// Which character the layer's frame-step ghost should move. This plugin only chooses; it writes no transforms in
// the ghost modes, because coordinate natives called from a script tick crashed the game within seconds.
class PickBox {
public:
    void set(const void* entity) {
        if (!view_) {
            const auto name = L"Local\\VicewireRemote-v1-" + std::to_wstring(GetCurrentProcessId()) + L"-pick";
            HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 16, name.c_str());
            if (!section) return;
            view_ = static_cast<volatile LONG64*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 16));
            if (!view_) return;
            InterlockedExchange64(&view_[0], 0x31304B5057565657ll);  // "WVVWPK01"
        }
        InterlockedExchange64(&view_[1], static_cast<LONG64>(reinterpret_cast<std::uintptr_t>(entity)));
    }

private:
    volatile LONG64* view_ = nullptr;
};

bool same_ref(const Ref& a, const Ref& b) {
    return a.lo == b.lo && a.hi == b.hi;
}

Model entity_model(const Ref& ref) {
    return shvi::invoke<Model>(shvi::sdk::EngineHash("GET_ENTITY_MODEL"), ref.lo, ref.hi);
}

Vec3 entity_position(const Ref& ref) {
    const auto pos = A::GET_ENTITY_COORDS(ref, true);
    return {pos.x, pos.y, pos.z};
}

struct LocalPlayer {
    Ref ref{};
    const void* entity = nullptr;
    Vec3 pos{};
    bool position_valid = false;
};

LocalPlayer player() {
    LocalPlayer local;
    local.ref = A::PLAYER_PED_ID();
    local.entity = local.ref.lo ? shvi::entity_ptr(local.ref) : nullptr;
    if (local.entity && A::DOES_ENTITY_EXIST(local.ref)) {
        local.pos = entity_position(local.ref);
        local.position_valid = remote::plausible_position(local.pos);
    }
    return local;
}

struct TaskResult {
    std::uint64_t type;
    std::uint64_t owner_cell;
    std::uint64_t status_cell;
    std::uint64_t before_ref[2];
    Ref ref;

    int status() const { return static_cast<int>((status_cell >> 16) & 0xff); }
    std::uint32_t owner() const { return static_cast<std::uint32_t>(owner_cell); }
    bool empty() const { return !ref.lo && !ref.hi; }
};
static_assert(offsetof(TaskResult, owner_cell) == 0x08 && offsetof(TaskResult, status_cell) == 0x10
              && offsetof(TaskResult, ref) == 0x28);
static_assert(sizeof(Ref) == 16 && sizeof(TaskResult) == 0x38);

std::optional<TaskResult> read_task(std::uint64_t task) {
    if (task < 0x10000 || task > std::numeric_limits<std::uintptr_t>::max() - sizeof(TaskResult)) return std::nullopt;
    TaskResult result{};
    SIZE_T read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(task), &result, sizeof(result), &read)
        || read != sizeof(result)) return std::nullopt;
    return result;
}

void format_state_word(char (&field)[19], const std::optional<TaskResult>& task) {
    if (task) std::snprintf(field, sizeof(field), "0x%016llX", static_cast<unsigned long long>(task->status_cell));
    else std::memcpy(field, "unreadable", sizeof("unreadable"));
}

enum class Phase { Active, Retiring, Failed };

struct SpawnWait {
    Ms since;
    const char* reason;
    bool logged = false;
};

struct AmbientLease {
    Vec3 position;
    float heading;
};

constexpr Ms kSeatReadbackMs = 500;
bool ride_mode(Mode mode) { return mode == Mode::Ride || mode == Mode::Follow; }
struct FrontSeat {
    Ref vehicle;
    const void* entity;
    std::uint16_t epoch;
    Ms paired_at;
    std::uint32_t paired_sender;
    Ms requested_at;
    bool confirmed;
    int replica_seat;
    Ref local_ped;
    const void* local_entity;
    Ms last_frame;
    std::optional<Pose> target;

    bool remote_driver() const { return replica_seat == -1; }
    int local_seat() const { return remote_driver() ? 0 : -1; }
};

struct GaitRequest {
    remote::Gait gait = remote::Gait::Idle;
    std::optional<float> requested;
    Ms next_read = 0;
    unsigned mismatches = 0;
};

struct Replica {
    Key key{};
    Phase phase = Phase::Active;
    unsigned spawn_attempts = 0;
    unsigned delete_attempts = 0;
    Ms next_action = 0;
    Ms task_started = 0;
    Ms refresh_pose = 0;
    std::uint64_t task = 0;
    std::uint64_t pin = 0;
    Model model = 0;
    std::int64_t tick_owner = -1;
    unsigned task_frames = 0;
    std::optional<TaskResult> task_at_return;
    std::optional<TaskResult> task_observed;
    int model_loaded = -1;
    std::optional<SpawnWait> spawn_wait;
    Ref ped{};
    const void* entity = nullptr;
    bool initialized = false;
    bool delete_issued = false;
    std::optional<Pose> applied;
    std::optional<FrontSeat> front;
    bool applying_speed = false;
    GaitRequest blend;
    std::optional<AmbientLease> ambient;
    // The other lead character stands in for this peer. `ambient` then holds where he was parked.
    bool lead = false;
    // The layer's ghost moves this character; the plugin only keeps the choice current.
    bool ghost = false;
};

class Runtime {
public:
    Runtime(const fs::path& dir, bool heap_ok)
        : control_(dir / L"remote.txt"), models_(dir / L"remote_models.txt"), status_(dir / L"remote_status.txt"),
          status_temp_(dir / L"remote_status.txt.tmp"), meet_file_(dir / L"remote_meet.txt"), heap_ok_(heap_ok) {}

    std::uint32_t frame(Ms now) {
        if (shvi::api()->is_blocked()) return 0;
        if (!build_) {
            build_ = shvi::api()->game_build();
            if (build_ && build_ != kXboxBuild) failure("unsupported title build (PE timestamp mismatch)");
        }
        if (build_ != kXboxBuild) {
            publish_status(now);
            return build_ ? kStatusInterval : kBuildPoll;
        }
        if (now >= next_config_) {
            next_config_ = now + kConfigPoll;
            const auto setting = read_file(control_, 32);
            const Mode requested = setting ? remote::parse_mode(*setting) : Mode::Off;
            if (requested != requested_) set_requested(requested);
            const auto point = read_file(meet_file_, 96);
            const std::string text = point ? std::string(remote::trim(*point)) : std::string{};
            if (text != meet_text_) {
                meet_text_ = text;
                meet_target_ = remote::parse_point(text);
                meet_state_ = meet_target_ ? "waiting" : (text.empty() ? "none" : "invalid");
                meet_seen_ = 0;
                meet_next_ = 0;
                meet_tries_ = 0;
            }
        }
        if (!ever_requested_) {
            publish_status(now);
            return 0;
        }
        if (ready_) read_mailbox(now);
        if (ready_ && requested_ != Mode::Off) meet(now);

        std::array<std::optional<Pose>, remote::kSlots> poses;
        unsigned peers = 0;
        bool has_entities = false;
        for (std::size_t i = 0; i < remote::kSlots; ++i) {
            if (ready_) poses[i] = tracks_[i].sample(now);
            if (poses[i]) ++peers;
            has_entities |= replicas_[i].entity != nullptr || replicas_[i].pin != 0;
        }
        const auto local = (peers || has_entities) ? player() : LocalPlayer{};
        if (ready_ && requested_ == Mode::Gaits && peers) learn_gaits(local, now);
        const auto first_slot = next_spawn_slot_;
        for (std::size_t offset = 0; offset < remote::kSlots; ++offset) {
            const auto i = (first_slot + offset) % remote::kSlots;
            step(i, poses[i], local, now);
        }

        const bool off_and_drained = requested_ == Mode::Off && std::none_of(replicas_.begin(), replicas_.end(), [](const auto& r) {
            return r.entity || r.pin;
        });
        publish_status(now, peers, poses);
        if (off_and_drained) ever_requested_ = false;
        return 0;
    }

private:
    void failure(const char* reason) {
        ++failures_;
        if (std::strcmp(last_failure_, reason) != 0) {
            last_failure_ = reason;
            char message[160];
            std::snprintf(message, sizeof(message), "vicewire_remote: %s", reason);
            shvi::api()->log(message);
        }
    }

    bool check_natives(std::span<const char* const> names) {
        for (const char* name : names) {
            if (!shvi::native_exists(name)) {
                failure("required native unavailable");
                shvi::api()->log(name);
                return false;
            }
        }
        return true;
    }

    void set_requested(Mode requested) {
        requested_ = requested;
        gaits_ = {};
        gait_source_ = nullptr;
        next_gait_sample_ = 0;
        for (auto& r : replicas_) {
            if (r.entity || r.pin) r.phase = Phase::Retiring;
            r.spawn_wait.reset();
        }
        mailbox_.close();
        tracks_ = {};
        seen_bytes_ = false;
        next_open_ = 0;
        ready_ = false;
        if (requested == Mode::Off) return;
        ever_requested_ = true;
        if (!heap_ok_) return failure("script_heap.txt must select heap 2 before startup");

        constexpr const char* common[] = {
            "PLAYER_PED_ID", "GET_ENTITY_COORDS", "DOES_ENTITY_EXIST", "IS_ENTITY_A_PED", "IS_PED_A_PLAYER",
            "IS_MODEL_A_PED", "GET_ENTITY_MODEL", "SET_ENTITY_COORDS", "SET_ENTITY_HEADING",
        };
        constexpr const char* wrapper[] = {
            "SET_ENTITY_INVINCIBLE",
            "SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", "CLEAR_PED_TASKS", "FREEZE_ENTITY_POSITION", "SET_ENTITY_COLLISION",
            "SET_ENTITY_AS_MISSION_ENTITY", "DELETE_PED",
        };
        constexpr const char* ambient[] = {
            "GET_ENTITY_POPULATION_TYPE", "GET_ENTITY_HEADING", "IS_ENTITY_A_MISSION_ENTITY", "IS_ENTITY_DEAD",
            "IS_PED_HUMAN", "IS_PED_IN_ANY_VEHICLE", "VI_GET_SECONDARY_PLAYER_PED", "_GET_PERSCHAR_INDEX_FROM_PED_INDEX",
        };
        constexpr const char* lead[] = {
            "VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_HEADING", "SET_ENTITY_VISIBLE", "CLEAR_PED_TASKS",
            "SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", "SET_ENTITY_INVINCIBLE", "FREEZE_ENTITY_POSITION",
        };
        if (!check_natives(common)) return;
        constexpr const char* ghost[] = {
            "VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_POPULATION_TYPE", "IS_ENTITY_A_MISSION_ENTITY", "IS_ENTITY_DEAD",
            "IS_PED_HUMAN", "IS_PED_IN_ANY_VEHICLE", "SET_ENTITY_VISIBLE", "IS_ENTITY_VISIBLE", "GET_ENTITY_HEADING",
        };
        if (is_ghost(requested)) {
            const auto* api = shvi::api();
            if (!SHVI_API_HAS(api, world_get_all) || !api->world_get_all) return failure("ped pool API unavailable");
            if (!check_natives(ghost)) return;
            pick_.set(nullptr);
            ready_ = true;
            return;
        }
        if (is_lead(requested)) {
            // The second lead already exists: no model list and no creation.
            if (!check_natives(lead)) return;
            ready_ = true;
            return;
        }
        if (requested == Mode::Ambient) {
            const auto* api = shvi::api();
            if (!SHVI_API_HAS(api, world_get_all) || !api->world_get_all) {
                return failure("ambient ped pool API unavailable");
            }
            if (!check_natives(ambient)) return;
            has_equipped_outfit_ = shvi::native_exists(kEquippedOutfit);
        } else if (!check_natives(wrapper)) {
            return;
        }
        if (requested == Mode::Gaits) {
            constexpr const char* gait[] = {
                "IS_PED_HUMAN", "IS_ENTITY_DEAD", "IS_PED_IN_ANY_VEHICLE", "IS_PED_STILL",
                "IS_PED_WALKING", "IS_PED_RUNNING", "IS_PED_SPRINTING",
                "GET_PED_DESIRED_MOVE_BLEND_RATIO", "SET_PED_DESIRED_MOVE_BLEND_RATIO",
            };
            if (!check_natives(gait)) return;
        }
        if (ride_mode(requested)) {
            constexpr const char* ride[] = {
                "IS_PED_IN_ANY_VEHICLE", "GET_VEHICLE_PED_IS_USING", "IS_ENTITY_A_VEHICLE",
                "GET_PED_IN_VEHICLE_SEAT", "IS_VEHICLE_SEAT_FREE", "SET_PED_INTO_VEHICLE",
            };
            if (!check_natives(ride)) return;
        }
        if (requested == Mode::Follow) {
            constexpr const char* follow[] = {
                "GET_ENTITY_SPEED", "GET_ENTITY_HEADING", "IS_ENTITY_A_MISSION_ENTITY",
                "GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS", "IS_VEHICLE_ON_ALL_WHEELS",
                "IS_VEHICLE_DRIVEABLE", "SET_VEHICLE_FORWARD_SPEED",
            };
            if (!check_natives(follow)) return;
        }
        const auto text = read_file(models_, static_cast<DWORD>(remote::kModelFileBytes));
        const auto list = text ? remote::parse_models(*text) : std::nullopt;
        if (!list) return failure("missing or invalid remote_models.txt");
        model_ = list->keys[0];
        if (!shvi::invoke<bool>(shvi::sdk::EngineHash("IS_MODEL_A_PED"), model_)) {
            return failure("first allowlisted model is unavailable or is not a ped");
        }
        has_model_loaded_ = shvi::native_exists("HAS_MODEL_LOADED");
        has_tick_owner_ = requested != Mode::Ambient && shvi::native_exists("GET_ID_OF_THIS_THREAD");
        ready_ = true;
    }

    void read_mailbox(Ms now) {
        if (!mailbox_.attached() && now >= next_open_) {
            mailbox_.open();
            next_open_ = now + 500;
        }
        remote::Bytes bytes;
        if (!mailbox_.copy(bytes) || (seen_bytes_ && bytes == last_bytes_)) return;
        const auto snapshot = remote::decode(bytes);
        // A freshly mapped section can be zero until its first publish.
        if (!snapshot && std::all_of(bytes.begin(), bytes.end(), [](auto byte) { return byte == 0; })) return;
        seen_bytes_ = true;
        last_bytes_ = bytes;
        if (!snapshot) return failure("invalid mailbox snapshot");
        for (std::size_t i = 0; i < remote::kSlots; ++i) {
            const auto& record = (*snapshot)[i];
            // The writer can publish after this frame sampled GetTickCount64.
            if (record.received_ms > now && record.received_ms - now <= 250) seen_bytes_ = false;
            // Slots belong to the current snapshot. Empty or reassigned slots must
            // retire their former track even when its pose has not timed out.
            if (record.kind == remote::Kind::Empty || record.key != tracks_[i].key()) tracks_[i] = {};
            tracks_[i].accept(record, now);
        }
    }

    static bool follow_vehicle(Ref car, bool boarding) {
        if (A::IS_ENTITY_A_MISSION_ENTITY(car) || A::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(car) != 1
            || !A::IS_VEHICLE_DRIVEABLE(car, false, false) || !A::IS_VEHICLE_ON_ALL_WHEELS(car)) return false;
        const float speed = A::GET_ENTITY_SPEED(car);
        return std::isfinite(speed) && speed >= 0 && speed <= (boarding ? 0.25f : 6.f);
    }

    // Only a plugin-created pedestrian may board. The local player must
    // already occupy the complementary seat, and is never moved by this code.
    std::optional<FrontSeat> seat_candidate(const Replica& r, const remote::Record& sample,
                                            const LocalPlayer& local, Ms now) {
        const auto& p = sample.pose;
        const auto epoch = static_cast<std::uint16_t>(p.flags >> 8);
        const bool driver = remote::seat(p) == 1;
        if (driver ? requested_ != Mode::Follow : remote::seat(p) != 2) return {};
        const int slot = driver ? -1 : 0;
        if (r.front && (r.front->epoch != epoch || r.front->replica_seat != slot
            || !same_ref(local.ref, r.front->local_ped) || local.entity != r.front->local_entity)) return {};
        // A missing echo can preserve the visible replica briefly. It never
        // authorizes boarding or steering from an unconfirmed sample.
        const auto markers = p.flags & (remote::kPairedPassenger | remote::kPairedDriver);
        const bool matched = markers == (driver ? remote::kPairedDriver : remote::kPairedPassenger);
        // Passenger heartbeats may re-publish a driver's last pose with a
        // new relay revision. Never add a second grace window to that pose.
        const bool fresh = matched && (!driver || !r.front || p.sender_ms != r.front->paired_sender);
        const Ms paired = fresh ? sample.received_ms : (r.front ? r.front->paired_at : 0);
        const auto sender = fresh ? p.sender_ms : (r.front ? r.front->paired_sender : 0u);
        if (!paired || now < paired || now - paired >= remote::kPairFreshMs) return {};
        const float radius = r.front ? 25.f : 4.f;
        if (remote::distance_squared(local.pos, p.pos) > radius * radius
            || !A::IS_PED_IN_ANY_VEHICLE(local.ref, false, false, false)) return {};
        const Ref vehicle = A::GET_VEHICLE_PED_IS_USING(local.ref, false);
        const auto ptr = vehicle.lo ? shvi::entity_ptr(vehicle) : nullptr;
        if (!ptr || !A::DOES_ENTITY_EXIST(vehicle) || !A::IS_ENTITY_A_VEHICLE(vehicle)
            || !same_ref(A::GET_PED_IN_VEHICLE_SEAT(vehicle, driver ? 0 : -1), local.ref)) return {};
        if (r.front && (!same_ref(vehicle, r.front->vehicle) || ptr != r.front->entity)) return {};
        if (driver && !follow_vehicle(vehicle, !r.front)) return {};
        const auto occupant = A::GET_PED_IN_VEHICLE_SEAT(vehicle, slot);
        const bool seated = r.front && r.entity && same_ref(occupant, r.ped);
        if (!seated) {
            if (occupant.lo || occupant.hi || !A::IS_VEHICLE_SEAT_FREE(vehicle, slot)) return {};
            if (r.front && r.front->confirmed) return {};
            if (r.front && now - r.front->requested_at >= kSeatReadbackMs) {
                failure("front seat placement not confirmed");
                return {};
            }
        }
        FrontSeat result{vehicle, ptr, epoch, paired, sender, r.front ? r.front->requested_at : now, seated,
                         slot, local.ref, local.entity, now, std::nullopt};
        if (driver && matched && seated) result.target = p;
        else if (driver && r.front) result.last_frame = r.front->last_frame;
        return result;
    }

    void step(std::size_t i, const std::optional<Pose>& pose, const LocalPlayer& local, Ms now) {
        auto& r = replicas_[i];
        const auto key = tracks_[i].key();
        const float radius = r.key == key && r.phase == Phase::Active && (r.entity || r.pin) ? kLeaveRadius : kEnterRadius;
        bool wanted = pose && local.position_valid && remote::plausible_position(pose->pos)
            && remote::distance_squared(pose->pos, local.pos) <= radius * radius;
        std::optional<FrontSeat> front;
        if (wanted && requested_ == Mode::Gaits) {
            const auto* latest = tracks_[i].latest();
            wanted = latest && !remote::seat(latest->pose) && !remote::seat(*pose);
        }
        if (wanted && ride_mode(requested_) && remote::seat(*pose)) {
            if (const auto* latest = tracks_[i].latest()) front = seat_candidate(r, *latest, local, now);
            // Never draw a standing pedestrian through a car.
            wanted = front.has_value();
        } else if (r.front) {
            // Retire the seated replica before returning to on-foot movement.
            wanted = false;
        }
        const bool replaced = !wanted || r.key != key;
        if (replaced && (r.pin || r.entity)) r.phase = Phase::Retiring;
        if (replaced || halted_) r.spawn_wait.reset();
        if (r.pin) finish_spawn(r, local, now);
        if (r.entity) {
            if (r.ghost) step_ghost(r, pose, local, now);
            else if (r.lead) step_lead(r, pose, local, now);
            else if (r.ambient) step_ambient(r, pose, local, now);
            else if (r.phase == Phase::Active && pose) move(r, *pose, local, now, front);
            else erase(r, local, now);
        }
        if (r.pin || r.entity || !wanted || halted_) return;
        // Keep the budget when the same generation goes out of range or briefly loses its pose.
        if (r.key != key) {
            r = {};
            r.key = key;
        } else if (r.phase == Phase::Retiring) {
            r.phase = Phase::Active;
        }
        if ((requested_ == Mode::Wrapper || requested_ == Mode::Gaits || ride_mode(requested_))
            && (r.phase == Phase::Failed || r.spawn_attempts >= kSpawnTries)) return;
        if (now < r.next_action || now < next_spawn_) return defer_spawn(r, now);
        next_spawn_slot_ = (i + 1) % remote::kSlots;
        if (is_ghost(requested_)) start_ghost(r, *pose, local, now);
        else if (is_lead(requested_)) start_lead(r, local, now);
        else if (requested_ == Mode::Ambient) start_ambient(r, *pose, local, now);
        else start_spawn(r, *pose, now);
    }

    static bool is_lead(Mode mode) { return mode == Mode::Lead || mode == Mode::LeadFree; }
    static bool is_ghost(Mode mode) { return mode == Mode::Ghost || mode == Mode::GhostLead; }

    bool on_foot_human(const Ref& ref) const {
        return A::DOES_ENTITY_EXIST(ref) && A::IS_ENTITY_A_PED(ref) && A::IS_PED_HUMAN(ref) && !A::IS_ENTITY_DEAD(ref)
            && !A::IS_PED_IN_ANY_VEHICLE(ref, false, false, true);
    }

    // Only read the local character. A new character needs its own measurements.
    // No animation IDs, blend ratios or task names come from a network peer.
    void learn_gaits(const LocalPlayer& local, Ms now) {
        if (gait_source_ != local.entity || !same_ref(gait_ref_, local.ref)) {
            if (gait_source_) {
                for (auto& r : replicas_) if (r.entity || r.pin) r.phase = Phase::Retiring;
            }
            gait_source_ = local.entity;
            gait_ref_ = local.ref;
            gaits_ = {};
            next_gait_sample_ = 0;
        }
        if (gaits_.ready() || now < next_gait_sample_) return;
        next_gait_sample_ = now + 50;
        if (!local.position_valid || !on_foot_human(local.ref) || A::IS_PED_SPRINTING(local.ref))
            return gaits_.interrupt();
        const bool idle = A::IS_PED_STILL(local.ref);
        const bool walk = A::IS_PED_WALKING(local.ref);
        const bool run = A::IS_PED_RUNNING(local.ref);
        if (idle + walk + run != 1) return gaits_.interrupt();
        const auto gait = idle ? remote::Gait::Idle : walk ? remote::Gait::Walk : remote::Gait::Run;
        gaits_.observe(gait, A::GET_PED_DESIRED_MOVE_BLEND_RATIO(local.ref), now);
    }

    void request_gait(Replica& r, const Pose& pose, Ms now) {
        auto& request = r.blend;
        if (!gaits_.ready() || request.mismatches >= 3) return;
        const auto gait = std::hypot(pose.vel[0], pose.vel[1]) > 12.f || std::abs(pose.vel[2]) > 3.f
            ? remote::Gait::Idle : remote::requested_gait(pose, request.gait);
        const auto ratio = gaits_.ratio(gait);
        if (!ratio) return;
        if (request.requested && gait == request.gait) {
            if (now < request.next_read) return;
            // This checks the requested value only. It cannot establish that
            // the engine played a visible animation on the frozen replica.
            const float read = A::GET_PED_DESIRED_MOVE_BLEND_RATIO(r.ped);
            if (std::isfinite(read) && std::abs(read - *request.requested) <= 0.02f) {
                ++gait_matches_;
                request.mismatches = 0;
                request.next_read = now + 500;
                return;
            }
            ++gait_mismatches_;
            if (++request.mismatches >= 3) return failure("replica gait readback mismatch");
        }
        A::SET_PED_DESIRED_MOVE_BLEND_RATIO(r.ped, *ratio);
        request.gait = gait;
        request.requested = ratio;
        request.next_read = now + 100;
        ++gait_requests_;
    }

    // Choose one character for the layer's ghost: the other lead ("on ghost lead") or the walking pedestrian
    // nearest to the peer ("on ghost"). One peer only: the ghost has one target.
    void start_ghost(Replica& r, const Pose& pose, const LocalPlayer& local, Ms now) {
        next_spawn_ = now + kSpawnDelay;
        if (std::any_of(replicas_.begin(), replicas_.end(), [](const Replica& other) { return other.ghost; })) {
            return defer_spawn(r, now, "ghost_in_use");
        }
        const Ref secondary = A::VI_GET_SECONDARY_PLAYER_PED();
        Ref best{};
        if (requested_ == Mode::GhostLead) {
            best = secondary;
        } else {
            std::array<Ref, kAmbientPoolLimit> refs{};
            const int count = shvi::world_get_all(SHVI_ENTITY_PED, refs.data(), kAmbientPoolLimit);
            if (count < 0) return defer_spawn(r, now, "ped_pool_unavailable");
            float best_distance = 60.0f * 60.0f;
            for (int i = 0; i < std::min(count, kAmbientPoolLimit); ++i) {
                const auto& ref = refs[static_cast<std::size_t>(i)];
                if (!ref.lo || same_ref(ref, local.ref) || same_ref(ref, secondary)) continue;
                const void* entity = shvi::entity_ptr(ref);
                if (!entity || entity == local.entity) continue;
                if (A::GET_ENTITY_POPULATION_TYPE(ref) != kRandomAmbientPopulation || A::IS_ENTITY_A_MISSION_ENTITY(ref)
                    || !on_foot_human(ref)) continue;
                const auto position = entity_position(ref);
                if (!remote::plausible_position(position)) continue;
                const float distance = remote::distance_squared(position, pose.pos);
                if (distance >= best_distance) continue;
                best_distance = distance;
                best = ref;
            }
        }
        const void* entity = best.lo ? shvi::entity_ptr(best) : nullptr;
        if (!entity || entity == local.entity || same_ref(best, local.ref) || !A::DOES_ENTITY_EXIST(best)) {
            return defer_spawn(r, now, requested_ == Mode::GhostLead ? "lead_unavailable" : "no_walking_pedestrian");
        }
        const auto origin = entity_position(best);
        const float heading = A::GET_ENTITY_HEADING(best);
        r.ped = best;
        r.entity = entity;
        r.ghost = true;
        r.lead = requested_ == Mode::GhostLead;
        r.ambient = AmbientLease{origin, std::isfinite(heading) ? heading : 0.0f};
        r.model = entity_model(best);
        r.refresh_pose = now + 1000;
        r.spawn_wait.reset();
        ++creates_;
        int visible_before = -1;
        if (r.lead) {
            visible_before = A::IS_ENTITY_VISIBLE(best) ? 1 : 0;
            A::SET_ENTITY_VISIBLE(best, true);
        }
        pick_.set(entity);
        std::snprintf(last_spawn_, sizeof(last_spawn_),
            "peer=%u gen=%llu route=ghost%s outcome=picked model=0x%016llX result=%016llX:%016llX entity=%p "
            "origin=%.1f,%.1f,%.1f visible_before=%d",
            r.key.peer, static_cast<unsigned long long>(r.key.generation), r.lead ? "-lead" : "",
            static_cast<unsigned long long>(r.model), static_cast<unsigned long long>(r.ped.lo),
            static_cast<unsigned long long>(r.ped.hi), entity, origin[0], origin[1], origin[2], visible_before);
        char message[sizeof(last_spawn_) + 32];
        std::snprintf(message, sizeof(message), "vicewire_remote: spawn %s", last_spawn_);
        shvi::api()->log(message);
    }

    void step_ghost(Replica& r, const std::optional<Pose>& pose, const LocalPlayer& local, Ms now) {
        const bool wanted = r.phase == Phase::Active && pose && is_ghost(requested_);
        if (wanted && now < r.refresh_pose) return;
        r.refresh_pose = now + 1000;
        const void* current = shvi::entity_ptr(r.ped);
        const bool present = current == r.entity && current != local.entity;
        if (wanted && present && (r.lead || on_foot_human(r.ped))) return;
        pick_.set(nullptr);
        const char* restore = present ? "left_in_place" : "identity_lost";
        if (present && r.lead) {
            // One coordinate write to put him back where the game keeps him.
            place(r.ped, r.ambient->position);
            A::SET_ENTITY_VISIBLE(r.ped, false);
            restore = "parked";
        }
        char message[176];
        std::snprintf(message, sizeof(message), "vicewire_remote: ghost released peer=%u gen=%llu restore=%s",
                      r.key.peer, static_cast<unsigned long long>(r.key.generation), restore);
        shvi::api()->log(message);
        r.ghost = false;
        r.lead = false;
        r.ambient.reset();
        r.entity = nullptr;
        r.ped = {};
        r.applied.reset();
        r.refresh_pose = 0;
        r.next_action = now + kSpawnDelay;
    }

    // One friend: the other lead character, who always exists, is moved to the peer's pose. No creation, no
    // pool scan, and no per-frame checks beyond the pointer: the pose is written 20 times a second.
    void start_lead(Replica& r, const LocalPlayer& local, Ms now) {
        next_spawn_ = now + kSpawnDelay;
        if (std::any_of(replicas_.begin(), replicas_.end(), [](const Replica& other) { return other.lead; })) {
            return defer_spawn(r, now, "lead_in_use");
        }
        const Ref ref = A::VI_GET_SECONDARY_PLAYER_PED();
        const void* entity = ref.lo ? shvi::entity_ptr(ref) : nullptr;
        if (!entity || entity == local.entity || same_ref(ref, local.ref) || !A::DOES_ENTITY_EXIST(ref)
            || !A::IS_ENTITY_A_PED(ref)) return defer_spawn(r, now, "lead_unavailable");
        const auto parked = entity_position(ref);
        const float heading = A::GET_ENTITY_HEADING(ref);
        r.ped = ref;
        r.entity = entity;
        r.lead = true;
        r.ambient = AmbientLease{parked, std::isfinite(heading) ? heading : 0.0f};
        r.model = entity_model(ref);
        r.applied.reset();
        r.refresh_pose = 0;
        r.spawn_wait.reset();
        ++creates_;
        const bool visible_before = A::IS_ENTITY_VISIBLE(ref);
        A::SET_ENTITY_VISIBLE(ref, true);
        A::CLEAR_PED_TASKS(ref, false, false);
        A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ref, true);
        A::SET_ENTITY_INVINCIBLE(ref, true);
        A::FREEZE_ENTITY_POSITION(ref, requested_ == Mode::Lead);
        std::snprintf(last_spawn_, sizeof(last_spawn_),
            "peer=%u gen=%llu route=lead%s outcome=leased model=0x%016llX result=%016llX:%016llX "
            "parked=%.1f,%.1f,%.1f visible_before=%d",
            r.key.peer, static_cast<unsigned long long>(r.key.generation), requested_ == Mode::Lead ? "" : "-free",
            static_cast<unsigned long long>(r.model), static_cast<unsigned long long>(r.ped.lo),
            static_cast<unsigned long long>(r.ped.hi), parked[0], parked[1], parked[2], visible_before ? 1 : 0);
        char message[sizeof(last_spawn_) + 32];
        std::snprintf(message, sizeof(message), "vicewire_remote: spawn %s", last_spawn_);
        shvi::api()->log(message);
    }

    void step_lead(Replica& r, const std::optional<Pose>& pose, const LocalPlayer& local, Ms now) {
        const void* current = shvi::entity_ptr(r.ped);
        const bool present = current == r.entity && current != local.entity;
        if (present && r.phase == Phase::Active && pose && is_lead(requested_)) {
            if (now < r.refresh_pose) return;
            r.refresh_pose = now + 50;
            place(r.ped, pose->pos);
            A::SET_ENTITY_HEADING(r.ped, remote::engine_heading(pose->heading));
            r.applied = *pose;
            return;
        }
        const char* restore = "identity_lost";
        if (present) {
            // Back to where the game keeps him, held in place as he was found.
            A::FREEZE_ENTITY_POSITION(r.ped, true);
            place(r.ped, r.ambient->position);
            A::SET_ENTITY_HEADING(r.ped, r.ambient->heading);
            A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(r.ped, false);
            A::SET_ENTITY_INVINCIBLE(r.ped, false);
            restore = "parked";
        } else {
            failure("second lead changed or disappeared");
        }
        char message[176];
        std::snprintf(message, sizeof(message), "vicewire_remote: lead released peer=%u gen=%llu restore=%s",
                      r.key.peer, static_cast<unsigned long long>(r.key.generation), restore);
        shvi::api()->log(message);
        r.lead = false;
        r.ambient.reset();
        r.entity = nullptr;
        r.ped = {};
        r.applied.reset();
        r.refresh_pose = 0;
        r.next_action = now + kSpawnDelay;
    }

    int model_loaded(Model model) const {
        // The generated Hash wrapper takes 32 bits. The engine reads the whole cell.
        if (!has_model_loaded_) return -1;
        return shvi::invoke<bool>(shvi::sdk::EngineHash("HAS_MODEL_LOADED"), model) ? 1 : 0;
    }

    void defer_spawn(Replica& r, Ms now, const char* reason = nullptr) {
        if (!r.spawn_wait) r.spawn_wait = SpawnWait{now, "spawn_cooldown"};
        auto& wait = *r.spawn_wait;
        if (reason) wait.reason = reason;
        if (wait.logged || now - wait.since <= kSpawnWaitNotice) return;
        wait.logged = true;
        const auto gen = static_cast<unsigned long long>(r.key.generation);
        std::snprintf(last_spawn_deferred_, sizeof(last_spawn_deferred_), "%u,%llu,%s", r.key.peer, gen, wait.reason);
        char return_word[19];
        format_state_word(return_word, r.task_at_return);
        char message[288];
        std::snprintf(message, sizeof(message),
                      "vicewire_remote: spawn deferred peer=%u gen=%llu waited_ms=%llu reason=%s "
                      "model=0x%016llX tick_owner=%lld model_loaded=%d return_state_word=%s",
                      r.key.peer, gen, static_cast<unsigned long long>(now - wait.since), wait.reason,
                      static_cast<unsigned long long>(model_), static_cast<long long>(r.tick_owner), r.model_loaded, return_word);
        shvi::api()->log(message);
    }

    void report_spawn(Replica& r, Ms now, const char* outcome, const std::optional<TaskResult>& result,
                      const char* reason = nullptr, int rc = SHVI_OK, Ms retry_delay = kSpawnDelay) {
        bool exhausted = false;
        Ms retry_ms = 0;
        if (reason) {
            ++failures_;
            exhausted = r.spawn_attempts == kSpawnTries && r.phase == Phase::Active && !halted_;
            if (exhausted) r.phase = Phase::Failed;
            last_failure_ = exhausted ? "ped creation retry limit reached" : reason;
            if (r.spawn_attempts < kSpawnTries && !halted_) {
                retry_ms = retry_delay;
                r.next_action = now + retry_ms;
            }
        }
        const char* field = r.task ? "unreadable" : "none";
        char ref_field[40];
        if (result) {
            std::snprintf(ref_field, sizeof(ref_field), "%016llX:%016llX",
                          static_cast<unsigned long long>(result->ref.lo), static_cast<unsigned long long>(result->ref.hi));
            field = ref_field;
        }
        char return_word[19], observed_word[19];
        format_state_word(return_word, r.task_at_return);
        format_state_word(observed_word, result);
        const auto owner = result ? static_cast<long long>(result->owner()) : -1LL;
        std::snprintf(last_spawn_, sizeof(last_spawn_),
                      "peer=%u gen=%llu attempt=%u/%u outcome=%s rc=%d tick_owner=%lld model=0x%016llX "
                      "model_loaded=%d task=0x%016llX pin=0x%llX frames=%u waited_ms=%llu return_status=%d status=%d result=%s limit=%d "
                      "task_owner=%lld return_state_word=%s state_word=%s retry_after_ms=%llu",
                      r.key.peer, static_cast<unsigned long long>(r.key.generation), r.spawn_attempts, kSpawnTries,
                      outcome, rc, static_cast<long long>(r.tick_owner), static_cast<unsigned long long>(r.model), r.model_loaded,
                      static_cast<unsigned long long>(r.task), static_cast<unsigned long long>(r.pin), r.task_frames,
                      static_cast<unsigned long long>(now - r.task_started),
                      r.task_at_return ? r.task_at_return->status() : -1, result ? result->status() : -1,
                      field, exhausted ? 1 : 0, owner, return_word, observed_word, static_cast<unsigned long long>(retry_ms));
        char message[sizeof(last_spawn_) + 32];
        std::snprintf(message, sizeof(message), "vicewire_remote: spawn %s", last_spawn_);
        shvi::api()->log(message);
        r.task = 0;  // Emit once even when unpin must wait for the next callback.
    }

    bool report_failed_task(Replica& r, Ms now, const std::optional<TaskResult>& result) {
        if (!result || (result->status() != kTaskCanceled && result->status() != kTaskFailed)) return false;
        const bool canceled = result->status() == kTaskCanceled;
        report_spawn(r, now, canceled ? "task-canceled" : "task-failed", result,
                     canceled ? "spawn task canceled by title" : "spawn request failed in title", SHVI_OK, kTaskBackoff);
        return true;
    }

    void start_spawn(Replica& r, const Pose& pose, Ms now) {
        next_spawn_ = now + kSpawnDelay;
        ++spawn_calls_;
        r.model = model_;
        // The VM installs the borrowed script thread inside script_function_call.
        // This native reads the ambient context, so its result is diagnostic only.
        r.tick_owner = has_tick_owner_ ? static_cast<std::int64_t>(static_cast<std::uint32_t>(A::GET_ID_OF_THIS_THREAD())) : -1;
        r.task_started = now;
        r.task_frames = 0;
        r.task_at_return.reset();
        r.task_observed.reset();
        r.model_loaded = model_loaded(r.model);
        std::uint64_t args[13]{};
        args[0] = r.model;
        args[1] = shvi_f2u(pose.pos[0]) | (shvi_f2u(pose.pos[1]) << 32);
        args[2] = shvi_f2u(pose.pos[2]);
        args[3] = shvi_f2u(remote::engine_heading(pose.heading));
        args[6] = 1;
        args[10] = 1;
        const int rc = shvi::script_function_call(kNativeProgram, kCreatePed, args, 13, &r.task, 1);
        if (rc == SHVI_E_NOT_READY) {
            r.task = 0;
            return defer_spawn(r, now, "wrapper_not_ready");
        }
        if (rc == SHVI_OK && !r.task) {
            return defer_spawn(r, now, "wrapper_returned_no_task");
        }
        if (rc != SHVI_OK) {
            r.spawn_wait.reset();
            ++r.spawn_attempts;
            halted_ = true;
            return report_spawn(r, now, "wrapper-error", std::nullopt, "spawn wrapper failed; new creates halted", rc);
        }
        r.task_at_return = read_task(r.task);
        r.task_observed = r.task_at_return;
        const auto& initial = r.task_at_return;
        if (initial && initial->status() == kTaskComplete && initial->empty()) {
            // The title can reject the owner, model, position or pool here.
            // As in the trainer, let a later borrowed tick try again.
            r.task = 0;
            return defer_spawn(r, now, "task_result_empty_at_return");
        }
        r.spawn_wait.reset();
        ++r.spawn_attempts;
        if (report_failed_task(r, now, initial)) return;
        std::uint64_t pin = 0;
        const int pin_rc = shvi::script_object_pin(r.task, &pin);
        if (pin_rc != SHVI_OK || !pin) {
            halted_ = true;
            return report_spawn(r, now, "pin-error", initial, "could not pin spawn task; new creates halted", pin_rc);
        }
        r.pin = pin;
    }

    void unpin(Replica& r) {
        const int rc = shvi::script_object_unpin(r.pin);
        if (rc == SHVI_E_NOT_READY) return;  // Retry release on the next borrowed script thread.
        r.pin = 0;
        r.task = 0;
        if (rc != SHVI_OK) {
            halted_ = true;
            failure("spawn pin release failed; new creates halted");
        }
    }

    void finish_spawn(Replica& r, const LocalPlayer& local, Ms now) {
        if (!r.task) return unpin(r);
        ++r.task_frames;
        r.task_observed = read_task(r.task);
        const auto& task = r.task_observed;
        if (report_failed_task(r, now, task)) return unpin(r);
        if (task && task->status() == kTaskComplete) {
            if (task->empty()) {
                const char* reason = r.phase == Phase::Active ? "spawn task completed without a ped" : nullptr;
                report_spawn(r, now, "completed-empty", task, reason);
            } else if (!adopt(r, task->ref, local)) {
                r.phase = Phase::Failed;
                halted_ = true;
                report_spawn(r, now, "invalid-ped", task, "spawn result failed ownership checks; new creates halted");
            } else {
                const char* outcome = r.phase == Phase::Active ? "created" : "created-for-cleanup";
                report_spawn(r, now, outcome, task);
            }
            return unpin(r);
        }
        if (now - r.task_started >= kTaskTimeout) {
            report_spawn(r, now, "task-did-not-settle", task, "spawn task did not settle", SHVI_OK, kTaskBackoff);
            unpin(r);
        }
    }

    bool is_replica(const Ref& ref, const void* entity, const LocalPlayer& local) const {
        return entity && entity != local.entity && !same_ref(ref, local.ref) && A::DOES_ENTITY_EXIST(ref)
            && A::IS_ENTITY_A_PED(ref) && !A::IS_PED_A_PLAYER(ref);
    }

    bool ref_available(const Ref& ref, const void* entity) const {
        return std::none_of(replicas_.begin(), replicas_.end(), [&](const Replica& other) {
            return other.entity && (other.entity == entity || same_ref(other.ped, ref));
        });
    }

    bool adopt(Replica& r, const Ref& ref, const LocalPlayer& local) {
        const void* entity = shvi::entity_ptr(ref);
        if (!is_replica(ref, entity, local) || entity_model(ref) != r.model || !ref_available(ref, entity)) return false;
        r.ped = ref;
        r.entity = entity;
        r.blend = {};
        r.next_action = 0;
        ++creates_;
        return true;
    }

    bool is_ambient(const Ref& ref, const void* entity, const LocalPlayer& local, const Ref& secondary) const {
        if (same_ref(ref, secondary) || !is_replica(ref, entity, local)
            || A::GET_ENTITY_POPULATION_TYPE(ref) != kRandomAmbientPopulation || A::IS_ENTITY_A_MISSION_ENTITY(ref)
            || !A::IS_PED_HUMAN(ref) || A::IS_ENTITY_DEAD(ref) || A::IS_PED_IN_ANY_VEHICLE(ref, false, false, true)) {
            return false;
        }
        const auto character = A::_GET_PERSCHAR_INDEX_FROM_PED_INDEX(ref);
        return !character.lo && !character.hi;
    }

    remote::OutfitRecord capture_outfit(const LocalPlayer& local) const {
        if (!has_equipped_outfit_) return {};
        const auto key = shvi::invoke<std::uint32_t>(shvi::sdk::EngineHash(kEquippedOutfit), local.ref.lo, local.ref.hi);
        return {entity_model(local.ref), key};
    }

    void start_ambient(Replica& r, const Pose& pose, const LocalPlayer& local, Ms now) {
        next_spawn_ = now + kSpawnDelay;
        r.model = model_;
        r.tick_owner = -1;
        r.task_at_return.reset();
        r.model_loaded = model_loaded(r.model);
        std::array<Ref, kAmbientPoolLimit> refs{};
        const int count = shvi::world_get_all(SHVI_ENTITY_PED, refs.data(), kAmbientPoolLimit);
        if (count < 0) return defer_spawn(r, now, "ambient_pool_unavailable");

        const Ref secondary = A::VI_GET_SECONDARY_PLAYER_PED();
        float best_distance = kEnterRadius * kEnterRadius;
        Ref best{};
        AmbientLease original{};
        for (int i = 0; i < std::min(count, kAmbientPoolLimit); ++i) {
            const auto& ref = refs[static_cast<std::size_t>(i)];
            if (!ref.lo) continue;
            const void* entity = shvi::entity_ptr(ref);
            if (!entity || entity == local.entity || !ref_available(ref, entity)) continue;
            if (entity_model(ref) != model_ || !is_ambient(ref, entity, local, secondary)) continue;
            const auto position = entity_position(ref);
            if (!remote::plausible_position(position)
                || remote::distance_squared(position, local.pos) > kEnterRadius * kEnterRadius) continue;
            const float distance = remote::distance_squared(position, pose.pos);
            if (distance >= best_distance) continue;
            const float heading = A::GET_ENTITY_HEADING(ref);
            if (!std::isfinite(heading)) continue;
            best_distance = distance;
            best = ref;
            original = {position, heading};
        }
        if (!best.lo || !adopt(r, best, local)) return defer_spawn(r, now, "ambient_model_unavailable");
        r.ambient = original;
        r.spawn_wait.reset();
        const auto outfit = capture_outfit(local);
        std::snprintf(last_spawn_, sizeof(last_spawn_),
            "peer=%u gen=%llu route=ambient outcome=leased model=0x%016llX result=%016llX:%016llX "
            "local_outfit_model=0x%016llX local_outfit=0x%08X",
            r.key.peer, static_cast<unsigned long long>(r.key.generation), static_cast<unsigned long long>(r.model),
            static_cast<unsigned long long>(r.ped.lo), static_cast<unsigned long long>(r.ped.hi),
            static_cast<unsigned long long>(outfit.model), outfit.equipped_key);
        char message[sizeof(last_spawn_) + 32];
        std::snprintf(message, sizeof(message), "vicewire_remote: spawn %s", last_spawn_);
        shvi::api()->log(message);
    }

    void step_ambient(Replica& r, const std::optional<Pose>& pose, const LocalPlayer& local, Ms now) {
        const void* current = shvi::entity_ptr(r.ped);
        const bool eligible = current == r.entity && is_ambient(r.ped, current, local, A::VI_GET_SECONDARY_PLAYER_PED())
            && entity_model(r.ped) == r.model;
        if (eligible && r.phase == Phase::Active && pose) return apply_pose(r, *pose, now);

        const char* restore = "untouched";
        if (!eligible) {
            restore = "identity_lost";
            failure("ambient ped disappeared or changed eligibility");
        } else if (r.applied) {
            restore = restore_ambient(r, local);
        }
        char message[176];
        std::snprintf(message, sizeof(message), "vicewire_remote: ambient released peer=%u gen=%llu restore=%s",
                      r.key.peer, static_cast<unsigned long long>(r.key.generation), restore);
        shvi::api()->log(message);
        r.ambient.reset();
        r.entity = nullptr;
        r.ped = {};
        r.applied.reset();
        r.refresh_pose = 0;
        r.next_action = now + kSpawnDelay;
    }

    const char* restore_ambient(const Replica& r, const LocalPlayer& local) {
        const auto& original = *r.ambient;
        if (!local.position_valid || remote::distance_squared(original.position, local.pos) > kLeaveRadius * kLeaveRadius) {
            failure("ambient original position outside safe range");
            return "out_of_range";
        }
        place(r.ped, original.position);
        if (shvi::entity_ptr(r.ped) == r.entity) {
            A::SET_ENTITY_HEADING(r.ped, original.heading);
            const auto position = entity_position(r.ped);
            const float turn = std::remainder(A::GET_ENTITY_HEADING(r.ped) - original.heading, 2 * std::numbers::pi_v<float>);
            if (remote::plausible_position(position) && remote::distance_squared(position, original.position) <= 2.25f
                && std::abs(turn) <= 0.15f) return "confirmed";
        }
        failure("ambient transform restore unconfirmed");
        return "unconfirmed";
    }

    static bool same_pair(const Replica& r, const FrontSeat& seat, const LocalPlayer& local) {
        const auto car = seat.vehicle;
        return seat.remote_driver() && seat.confirmed && local.entity && local.entity == seat.local_entity
            && same_ref(local.ref, seat.local_ped) && shvi::entity_ptr(car) == seat.entity
            && shvi::entity_ptr(r.ped) == r.entity && same_ref(A::GET_PED_IN_VEHICLE_SEAT(car, -1), r.ped)
            && same_ref(A::GET_PED_IN_VEHICLE_SEAT(car, 0), local.ref);
    }

    void release_speed(Replica& r, const LocalPlayer& local) {
        if (!r.applying_speed) return;
        if (!r.front || !same_pair(r, *r.front, local) || !is_replica(r.ped, r.entity, local)
            || entity_model(r.ped) != r.model) {
            r.applying_speed = false;
            return;
        }
        const auto car = r.front->vehicle;
        if (!A::DOES_ENTITY_EXIST(car) || !A::IS_ENTITY_A_VEHICLE(car)
            || A::IS_ENTITY_A_MISSION_ENTITY(car) || A::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(car) != 1
            || !A::IS_VEHICLE_DRIVEABLE(car, false, false)) {
            r.applying_speed = false;
            return;
        }
        // The speed limit restricts acceleration, never a stop. While airborne
        // keep the driver and retry after landing, rechecking both seats first.
        if (!A::IS_VEHICLE_ON_ALL_WHEELS(car)) return;
        A::SET_VEHICLE_FORWARD_SPEED(car, 0.f, false);
        r.applying_speed = false;
    }

    void follow_driver(Replica& r, const FrontSeat& seat, const LocalPlayer& local, Ms now) {
        if (!r.front || now <= r.front->last_frame) return;
        if (now - r.front->last_frame > 100) return release_speed(r, local);
        if (!seat.target) return; // Ordinary peer sample, still awaiting the matching echo.
        const auto car = seat.vehicle;
        const auto dt = static_cast<float>(now - r.front->last_frame) / 1000.f;
        const auto command = remote::follow_command(*seat.target, entity_position(car),
            A::GET_ENTITY_HEADING(car), A::GET_ENTITY_SPEED(car), dt);
        if (!command || !same_pair(r, seat, local)) return release_speed(r, local);
        A::SET_ENTITY_HEADING(car, command->heading);
        A::SET_VEHICLE_FORWARD_SPEED(car, command->speed, false);
        r.applying_speed = command->speed > 0;
        ++follow_updates_;
    }

    void move(Replica& r, const Pose& pose, const LocalPlayer& local, Ms now,
              const std::optional<FrontSeat>& front) {
        const void* current = shvi::entity_ptr(r.ped);
        if (current != r.entity) {
            r.entity = nullptr;
            r.ped = {};
            r.initialized = false;
            r.applied.reset();
            r.front.reset();
            r.applying_speed = false;
            r.next_action = now + kSpawnDelay;
            return failure("replica ref changed or was culled");
        }
        if (!is_replica(r.ped, current, local) || entity_model(r.ped) != r.model) {
            r.phase = Phase::Failed;
            return failure("replica identity check failed");
        }
        if (requested_ == Mode::Gaits && !on_foot_human(r.ped)) {
            r.phase = Phase::Retiring;
            return;
        }
        if (!r.initialized) {
            A::SET_ENTITY_INVINCIBLE(r.ped, true);
            A::CLEAR_PED_TASKS(r.ped, false, false);
            A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(r.ped, true);
            A::SET_ENTITY_COLLISION(r.ped, false, false, false);
            if (!front) A::FREEZE_ENTITY_POSITION(r.ped, true);
            r.initialized = true;
        }
        if (front) {
            if (!r.front) {
                // A spawn may have finished this frame. Recheck the actual
                // seats after initialization and before the only seat write.
                if (shvi::entity_ptr(front->vehicle) != front->entity
                    || !same_ref(A::GET_PED_IN_VEHICLE_SEAT(front->vehicle, front->local_seat()), local.ref)
                    || !A::IS_VEHICLE_SEAT_FREE(front->vehicle, front->replica_seat)
                    || (front->remote_driver() && !follow_vehicle(front->vehicle, true))
                    || A::IS_PED_IN_ANY_VEHICLE(r.ped, false, false, true)) {
                    r.phase = Phase::Retiring;
                    return;
                }
                A::FREEZE_ENTITY_POSITION(r.ped, false);
                A::SET_PED_INTO_VEHICLE(r.ped, front->vehicle, front->replica_seat);
            } else if (front->confirmed && front->remote_driver() && requested_ == Mode::Follow) {
                follow_driver(r, *front, local, now);
            }
            // A successful boarding is not a failed create. Keep the retry cap
            // on consecutive failures, including void seat calls with no readback.
            if (front->confirmed) r.spawn_attempts = 0;
            r.front = front;
            return;
        }
        apply_pose(r, pose, now);
        if (requested_ == Mode::Gaits) request_gait(r, pose, now);
        if (ride_mode(requested_) || requested_ == Mode::Gaits) r.spawn_attempts = 0;
    }

    static void place(const Ref& ref, const Vec3& pos) {
        A::SET_ENTITY_COORDS(ref, {pos[0], pos[1], pos[2]}, false, false, false, false, -1.0f);
    }

    // Puts the local player on the meeting point with the game's own teleport, which loads the area before it
    // sets him down. Placing him directly (SET_ENTITY_COORDS, in hops of 100 m) dropped him under the map where
    // the ground was not loaded yet and ended the game on the second fall (2026-12-01); the game's teleport
    // landed within 0.3 m over 1.07 km, three times of three.
    void meet(Ms now) {
        const bool moving = std::strcmp(meet_state_, "moving") == 0;
        if (!meet_target_ || now < meet_next_ || (!moving && std::strcmp(meet_state_, "waiting") != 0)) return;
        const auto local = player();
        if (!local.position_valid) {
            meet_seen_ = 0;
            return;
        }
        if (!meet_natives_) {
            constexpr const char* needed[] = {"START_PLAYER_TELEPORT", "IS_PLAYER_TELEPORT_ACTIVE", "GET_PLAYER_INDEX",
                                              "GET_ENTITY_HEADING", "IS_SCREEN_FADED_IN"};
            if (!check_natives(needed)) {
                meet_state_ = "blocked";
                return;
            }
            meet_natives_ = true;
        }
        const auto dx = (*meet_target_)[0] - local.pos[0], dy = (*meet_target_)[1] - local.pos[1];
        const bool at_point = std::hypot(dx, dy) <= kMeetNear;
        if (moving) {
            if (A::IS_PLAYER_TELEPORT_ACTIVE() && now - meet_started_ < kMeetTimeout) {
                meet_next_ = now + 500;
                return;
            }
            if (at_point) {
                meet_state_ = "arrived";
                shvi::api()->log("vicewire_remote: meet arrived");
                return;
            }
            if (meet_tries_ >= kMeetTries) {
                meet_state_ = "stopped";
                failure("meet: the game's teleport did not reach the meeting point");
                return;
            }
        } else {
            // The world is up when the picture has faded in and he has stood in it for a while.
            if (!A::IS_SCREEN_FADED_IN()) {
                meet_seen_ = 0;
                meet_next_ = now + 1000;
                return;
            }
            if (!meet_seen_) meet_seen_ = now;
            if (now - meet_seen_ < kMeetSettle) {
                meet_next_ = now + 1000;
                return;
            }
            // Already standing there: he is left alone.
            if (at_point) {
                meet_state_ = "arrived";
                shvi::api()->log("vicewire_remote: meet arrived (already there)");
                return;
            }
        }
        A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), {(*meet_target_)[0], (*meet_target_)[1], (*meet_target_)[2]},
                                 A::GET_ENTITY_HEADING(local.ref), false, false, false, false, false, false);
        ++meet_tries_;
        meet_state_ = "moving";
        meet_started_ = now;
        meet_next_ = now + kMeetCheck;
    }

    void apply_pose(Replica& r, const Pose& pose, Ms now) {
        const bool refresh = now >= r.refresh_pose;
        if (refresh || !r.applied || pose.pos != r.applied->pos) {
            place(r.ped, pose.pos);
        }
        if (refresh || !r.applied || pose.heading != r.applied->heading) {
            A::SET_ENTITY_HEADING(r.ped, remote::engine_heading(pose.heading));
        }
        r.applied = pose;
        if (refresh) r.refresh_pose = now + 250;
    }

    void erase(Replica& r, const LocalPlayer& local, Ms now) {
        const void* current = shvi::entity_ptr(r.ped);
        if (current != r.entity) return forget_deleted(r);
        release_speed(r, local);
        if (r.applying_speed) return;
        if (r.delete_attempts >= kDeleteTries || now < r.next_action) return;
        ++r.delete_attempts;
        r.next_action = now + kDeleteDelay;
        if (is_replica(r.ped, current, local) && entity_model(r.ped) == r.model) {
            A::SET_ENTITY_AS_MISSION_ENTITY(r.ped, true, true);
            if (shvi::entity_ptr(r.ped) != r.entity) return forget_deleted(r);
            // DELETE_PED consumes the address of a writable two-cell ref.
            alignas(16) Ref ref = r.ped;
            r.delete_issued = true;
            A::DELETE_PED(shvi_p2u(&ref));
            if (shvi::entity_ptr(r.ped) != r.entity) return forget_deleted(r);
        }
        if (r.delete_attempts == kDeleteTries) failure("owned ped deletion unconfirmed; slot held until it disappears");
    }

    void forget_deleted(Replica& r) {
        if (r.delete_issued) ++deletes_;
        else failure("replica disappeared before delete");
        r.entity = nullptr;
        r.ped = {};
        r.initialized = false;
        r.delete_attempts = 0;
        r.delete_issued = false;
        r.applied.reset();
        r.front.reset();
        r.applying_speed = false;
    }

    void publish_status(Ms now, unsigned peers = 0, std::span<const std::optional<Pose>> poses = {}) {
        if (now < next_status_) return;
        next_status_ = now + kStatusInterval;
        unsigned peds = 0, pending = 0;
        for (const auto& r : replicas_) {
            if (r.entity) ++peds;
            if (r.pin) ++pending;
        }
        const char* mode = "off";
        if (build_ && build_ != kXboxBuild) mode = "blocked";
        else if (requested_ != Mode::Off) mode = ready_ ? (halted_ ? "halted" : "on") : "blocked";
        char data[kStatusBytes];
        const int size = std::snprintf(data, sizeof(data),
            "version=1\nmode=%s\nmailbox=%s\npeers=%u\npeds_alive=%u\ntasks_pending=%u\n"
            "creates=%llu\ndeletes=%llu\nfailures=%llu\nlast_failure=%s\nspawn_calls=%llu\nlast_spawn_deferred=%s\nlast_spawn=%s\n"
            "meet=%s\nmeet_tries=%u\n",
            mode, mailbox_.attached() ? "open" : "closed", peers, peds, pending,
            static_cast<unsigned long long>(creates_), static_cast<unsigned long long>(deletes_),
            static_cast<unsigned long long>(failures_), last_failure_, static_cast<unsigned long long>(spawn_calls_),
            last_spawn_deferred_, last_spawn_, meet_state_, meet_tries_);
        if (size <= 0 || static_cast<std::size_t>(size) >= sizeof(data)) return;
        auto used = static_cast<std::size_t>(size);
        if (requested_ == Mode::Gaits) {
            const auto written = std::snprintf(data + used, sizeof(data) - used,
                "gaits_ready=%d\ngait_requests=%llu\ngait_matches=%llu\ngait_mismatches=%llu\n",
                gaits_.ready() ? 1 : 0, static_cast<unsigned long long>(gait_requests_),
                static_cast<unsigned long long>(gait_matches_), static_cast<unsigned long long>(gait_mismatches_));
            if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(data) - used) return;
            used += static_cast<std::size_t>(written);
        }
        if (ride_mode(requested_)) {
            unsigned drivers = 0, passengers = 0;
            for (const auto& r : replicas_) {
                if (!r.front || !r.front->confirmed || !r.entity || r.phase != Phase::Active) continue;
                if (r.front->remote_driver()) ++drivers;
                else ++passengers;
            }
            const auto written = std::snprintf(data + used, sizeof(data) - used,
                "front_passenger=%u\nremote_driver=%u\nfollow_updates=%llu\n",
                passengers, drivers, static_cast<unsigned long long>(follow_updates_));
            if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(data) - used) return;
            used += static_cast<std::size_t>(written);
        }
        for (std::size_t i = 0; i < poses.size(); ++i) {
            if (!poses[i]) continue;
            const auto key = tracks_[i].key();
            const int line = std::snprintf(data + used, sizeof(data) - used,
                "peer_%zu=%u,%llu\nmotion_%zu=%s\n", i, key.peer,
                static_cast<unsigned long long>(key.generation), i, remote::motion_name(*poses[i]));
            if (line <= 0 || static_cast<std::size_t>(line) >= sizeof(data) - used) return;
            used += static_cast<std::size_t>(line);
            const auto& wait = replicas_[i].spawn_wait;
            if (wait && wait->logged) {
                const int deferred = std::snprintf(data + used, sizeof(data) - used, "spawn_deferred_%zu=%s\n", i, wait->reason);
                if (deferred <= 0 || static_cast<std::size_t>(deferred) >= sizeof(data) - used) return;
                used += static_cast<std::size_t>(deferred);
            }
        }
        for (std::size_t i = 0; i < replicas_.size(); ++i) {
            const auto& r = replicas_[i];
            if (!r.pin || !r.task) continue;
            char return_word[19], observed_word[19];
            format_state_word(return_word, r.task_at_return);
            format_state_word(observed_word, r.task_observed);
            const int line = std::snprintf(data + used, sizeof(data) - used,
                "task_state_%zu=peer=%u gen=%llu task=0x%016llX return_state_word=%s state_word=%s\n",
                i, r.key.peer, static_cast<unsigned long long>(r.key.generation), static_cast<unsigned long long>(r.task),
                return_word, observed_word);
            if (line <= 0 || static_cast<std::size_t>(line) >= sizeof(data) - used) return;
            used += static_cast<std::size_t>(line);
        }
        const std::string_view status(data, used);
        if (status == last_status_) return;
        const DWORD bytes = static_cast<DWORD>(used);
        HANDLE file = CreateFileW(status_temp_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD wrote = 0;
        const bool ok = WriteFile(file, data, bytes, &wrote, nullptr) != FALSE && wrote == bytes;
        CloseHandle(file);
        if (ok && MoveFileExW(status_temp_.c_str(), status_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            last_status_.assign(status);
        }
    }

    const fs::path control_, models_, status_, status_temp_, meet_file_;
    const bool heap_ok_;
    std::string meet_text_;
    std::optional<Vec3> meet_target_;
    const char* meet_state_ = "none";
    Ms meet_seen_ = 0, meet_next_ = 0, meet_started_ = 0;
    unsigned meet_tries_ = 0;
    bool meet_natives_ = false;
    std::uint32_t build_ = 0;
    Mode requested_ = Mode::Off;
    bool ever_requested_ = false, ready_ = false, halted_ = false, seen_bytes_ = false;
    bool has_model_loaded_ = false, has_tick_owner_ = false, has_equipped_outfit_ = false;
    Ms next_config_ = 0, next_status_ = 0, next_open_ = 0, next_spawn_ = 0;
    std::size_t next_spawn_slot_ = 0;
    Model model_ = 0;
    std::uint64_t creates_ = 0, deletes_ = 0, failures_ = 0, spawn_calls_ = 0;
    std::uint64_t follow_updates_ = 0;
    remote::GaitProfile gaits_;
    Ref gait_ref_{};
    const void* gait_source_ = nullptr;
    Ms next_gait_sample_ = 0;
    std::uint64_t gait_requests_ = 0, gait_matches_ = 0, gait_mismatches_ = 0;
    const char* last_failure_ = "none";
    char last_spawn_deferred_[96] = "none";
    char last_spawn_[512] = "none";
    std::string last_status_;
    Mailbox mailbox_;
    PickBox pick_;
    remote::Bytes last_bytes_{};
    std::array<remote::Track, remote::kSlots> tracks_{};
    std::array<Replica, remote::kSlots> replicas_{};
};

void script_main(void*) {
    if (g_shvi_dir.empty()) {
        shvi::api()->log("vicewire_remote: could not locate the shvi settings directory");
        return;
    }
    Runtime runtime(g_shvi_dir, g_heap_ok);
    for (;;) {
        shvi::wait(runtime.frame(GetTickCount64()));
    }
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* api) {
    if (!api || api->abi_major != 1 || api->abi_minor < 7 || !SHVI_API_HAS(api, script_object_unpin)) {
        return SHVI_E_ABI_MISMATCH;
    }
    if (!api->game_build || !api->is_blocked || !api->entity_ptr
        || !api->native_init || !api->native_push64 || !api->native_call || !api->native_exists || !api->log
        || !api->script_register || !api->script_wait || !api->script_function_call
        || !api->script_object_pin || !api->script_object_unpin) return SHVI_E_UNSUPPORTED;

    g_shvi_dir = plugin_settings_dir();
    // The core reads this only on startup. Snapshot the override at plugin load too.
    const auto heap = g_shvi_dir.empty() ? std::nullopt : read_file(g_shvi_dir / L"script_heap.txt", 256);
    g_heap_ok = heap && (heap->empty() || remote::trim(*heap) == "2");
    shvi::api() = api;
    return api->script_register(SHVI_THIS_MODULE, script_main, nullptr);
}
