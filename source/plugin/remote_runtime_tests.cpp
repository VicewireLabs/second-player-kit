// Run the real script-tick logic against a fake ABI and a real Win32 mailbox.
// This executable never loads ScriptHook, the layer or a title image.
#include "vicewire_remote.cpp"

#include <bit>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while (false)

namespace {

constexpr Model kModel = 0x6B13B6B43F959856ULL;
constexpr Ref kLocal{1, 2};
constexpr Ref kVehicle{80, 5};
constexpr Ref kOccupant{81, 5};
Ref driver{}, front{};
bool vehicle_present = false, seat_free = true, allow_seating = true;
unsigned seat_calls = 0;
bool seated_test = false;
Vec3 driven_at{};
bool missing_seat_native = false;
bool gait_test = false, missing_blend_native = false, reject_blend = false;
int observed_gait = 0;
constexpr float observed_ratios[]{0.05f, 1.24f, 2.36f};
unsigned blend_writes = 0, local_reads = 0, blend_reads = 0;
bool follow_test = false, mission = false, grounded = true, driveable = true;
int passenger_capacity = 1;
float car_speed = 0, car_heading = 0;
unsigned throttle_calls = 0, steering_calls = 0;
void check_follow_target(const Ref& vehicle);
constexpr std::uint64_t kTaskStateBits = 0xFF0000ull;
constexpr std::uint64_t kRunningWord = 0x1122334440030012ull;
constexpr std::uint32_t kBorrowedOwner = 11;
constexpr auto hash = shvi::sdk::EngineHash;
struct MockPed {
    TaskResult task{};
    bool live = false;
    float blend = -1;
    float north_position = 0;
};
std::array<MockPed, 32> peds;
std::array<bool, peds.size() + 1> active_pins{};
TaskResult refused_task{};
bool borrowed_owner = true;
int wrapper_result = SHVI_OK;
bool wrapper_returns_task = true;
bool unpin_not_ready = false;
bool model_resident = true;
bool replaying = false;
float unpack_float(std::uint64_t cell) {
    return std::bit_cast<float>(static_cast<std::uint32_t>(cell));
}

void check_circle(std::uint64_t xy, std::uint64_t z) {
    const auto x = unpack_float(xy);
    const auto y = unpack_float(xy >> 32);
    CHECK(std::abs(std::hypot(x + 2755.0f, y + 2915.0f) - 5.0f) < 0.3f);
    CHECK(unpack_float(z) == 12.0f);
}
std::uint32_t tick_owner = 42;
std::vector<std::string> spawn_log;
unsigned wrapper_calls = 0, starts = 0, pins = 0, unpins = 0, moves = 0, deletes = 0, native_calls = 0;
unsigned build_queries = 0, registrations = 0, native_lookups = 0;
std::uint32_t game_build = 0;
std::uint64_t native_name;
std::array<std::uint64_t, 16> args;
std::size_t argc;
std::uint64_t ret[4];

MockPed* mock_ped(const Ref& ref) {
    if (ref.lo >= 10 && ref.lo < 10 + peds.size() && ref.hi == 3) return &peds[ref.lo - 10];
    return nullptr;
}

void* entity(const Ref* ref) {
    if (same_ref(*ref, kLocal)) return &starts;
    if (same_ref(*ref, kVehicle) && vehicle_present) return &vehicle_present;
    const auto mock = mock_ped(*ref);
    return mock && mock->live ? mock : nullptr;
}

void check_follow_target(const Ref& vehicle) {
    CHECK(follow_test && same_ref(vehicle, kVehicle) && vehicle_present);
    CHECK(!mission && grounded && driveable && passenger_capacity == 1);
    CHECK(same_ref(front, kLocal) && mock_ped(driver) && mock_ped(driver)->live);
}

void init(std::uint64_t name) {
    native_name = name;
    argc = 0;
    std::fill(std::begin(ret), std::end(ret), 0);
}

std::uint64_t* call() {
    ++native_calls;
    const Ref ped{args[0], args[1]};
    switch (native_name) {
    case hash("PLAYER_PED_ID"):
        CHECK(argc == 0);
        ret[0] = kLocal.lo;
        ret[1] = kLocal.hi;
        break;
    case hash("IS_MODEL_A_PED"):
        CHECK(argc == 1 && args[0] == kModel);
        ret[0] = 1;
        break;
    case hash("HAS_MODEL_LOADED"):
        CHECK(argc == 1 && args[0] == kModel);
        ret[0] = model_resident;
        break;
    case hash("GET_ID_OF_THIS_THREAD"):
        CHECK(argc == 0);
        ret[0] = tick_owner;
        break;
    case hash("DOES_ENTITY_EXIST"):
        CHECK(argc == 2);
        ret[0] = entity(&ped) != nullptr;
        break;
    case hash("IS_ENTITY_A_PED"):
        CHECK(argc == 2);
        ret[0] = !same_ref(ped, kVehicle);
        break;
    case hash("IS_PED_IN_ANY_VEHICLE"):
        CHECK((seated_test || gait_test) && argc == 5);
        ret[0] = vehicle_present && (same_ref(ped, kLocal) || same_ref(ped, front));
        break;
    case hash("IS_ENTITY_DEAD"):
    case hash("IS_PED_HUMAN"):
        CHECK(gait_test && argc == 2 && entity(&ped));
        ret[0] = native_name == hash("IS_PED_HUMAN");
        break;
    case hash("IS_PED_STILL"):
    case hash("IS_PED_WALKING"):
    case hash("IS_PED_RUNNING"):
    case hash("IS_PED_SPRINTING"):
        CHECK(gait_test && argc == 2 && same_ref(ped, kLocal));
        ret[0] = (native_name == hash("IS_PED_STILL") && observed_gait == 0)
            || (native_name == hash("IS_PED_WALKING") && observed_gait == 1)
            || (native_name == hash("IS_PED_RUNNING") && observed_gait == 2)
            || (native_name == hash("IS_PED_SPRINTING") && observed_gait == 3);
        break;
    case hash("GET_PED_DESIRED_MOVE_BLEND_RATIO"):
        CHECK(gait_test && argc == 2 && entity(&ped));
        if (same_ref(ped, kLocal)) {
            CHECK(observed_gait >= 0 && observed_gait <= 2 && !vehicle_present);
            ++local_reads;
            ret[0] = shvi_f2u(observed_ratios[observed_gait]);
        } else {
            CHECK(mock_ped(ped) && mock_ped(ped)->live);
            ++blend_reads;
            ret[0] = shvi_f2u(mock_ped(ped)->blend);
        }
        break;
    case hash("SET_PED_DESIRED_MOVE_BLEND_RATIO"):
        CHECK(gait_test && argc == 3 && mock_ped(ped) && mock_ped(ped)->live);
        CHECK(!same_ref(ped, front) && !same_ref(ped, kLocal));
        if (!reject_blend) mock_ped(ped)->blend = unpack_float(args[2]);
        ++blend_writes;
        break;
    case hash("GET_VEHICLE_PED_IS_USING"):
        CHECK(seated_test && same_ref(ped, kLocal) && argc == 3 && !args[2]);
        if (vehicle_present) { ret[0] = kVehicle.lo; ret[1] = kVehicle.hi; }
        break;
    case hash("IS_ENTITY_A_VEHICLE"):
        CHECK(seated_test && argc == 2);
        ret[0] = same_ref(ped, kVehicle) && vehicle_present;
        break;
    case hash("GET_PED_IN_VEHICLE_SEAT"): {
        CHECK(seated_test && same_ref(ped, kVehicle) && argc == 3);
        const auto seat = static_cast<std::int32_t>(args[2]);
        CHECK(seat == -1 || seat == 0);
        const auto occupant = seat == -1 ? driver : front;
        ret[0] = occupant.lo;
        ret[1] = occupant.hi;
        break;
    }
    case hash("IS_VEHICLE_SEAT_FREE"):
        CHECK(seated_test && same_ref(ped, kVehicle) && argc == 3);
        if (static_cast<std::int32_t>(args[2]) == -1) {
            CHECK(follow_test);
            ret[0] = seat_free && !driver.lo;
        } else {
            CHECK(args[2] == 0);
            ret[0] = seat_free && !front.lo;
        }
        break;
    case hash("SET_PED_INTO_VEHICLE"):
        CHECK(seated_test && argc == 5);
        CHECK(mock_ped(ped) && mock_ped(ped)->live);
        CHECK(vehicle_present && args[2] == kVehicle.lo && args[3] == kVehicle.hi);
        if (static_cast<std::int32_t>(args[4]) == -1) {
            CHECK(follow_test && same_ref(front, kLocal) && !driver.lo && seat_free);
            CHECK(!mission && driveable && grounded && passenger_capacity == 1);
            if (allow_seating) driver = ped;
        } else {
            CHECK(args[4] == 0 && same_ref(driver, kLocal) && !front.lo && seat_free);
            if (allow_seating) front = ped;
        }
        ++seat_calls;
        break;
    case hash("IS_ENTITY_A_MISSION_ENTITY"):
        CHECK(follow_test && same_ref(ped, kVehicle));
        ret[0] = mission;
        break;
    case hash("IS_VEHICLE_ON_ALL_WHEELS"):
        CHECK(follow_test && same_ref(ped, kVehicle));
        ret[0] = grounded;
        break;
    case hash("IS_VEHICLE_DRIVEABLE"):
        CHECK(follow_test && same_ref(ped, kVehicle) && argc == 4);
        ret[0] = driveable;
        break;
    case hash("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS"):
        CHECK(follow_test && same_ref(ped, kVehicle));
        ret[0] = passenger_capacity;
        break;
    case hash("GET_ENTITY_HEADING"):
        CHECK(follow_test && same_ref(ped, kVehicle));
        ret[0] = shvi_f2u(car_heading);
        break;
    case hash("GET_ENTITY_SPEED"):
        CHECK(follow_test && same_ref(ped, kVehicle));
        ret[0] = shvi_f2u(car_speed);
        break;
    case hash("SET_VEHICLE_FORWARD_SPEED"):
        check_follow_target(ped);
        CHECK(argc == 4 && !args[3]);
        car_speed = unpack_float(args[2]);
        CHECK(car_speed >= 0 && car_speed <= 6.001f);
        ++throttle_calls;
        break;
    case hash("IS_PED_A_PLAYER"):
        CHECK(argc == 2);
        ret[0] = same_ref(ped, kLocal);
        break;
    case hash("GET_ENTITY_COORDS"):
        CHECK(argc == 3 && (same_ref(ped, kLocal) || (follow_test && same_ref(ped, kVehicle))));
        if (follow_test && vehicle_present && same_ref(front, kLocal)) {
            ret[0] = shvi_f2u(driven_at[0]) | (shvi_f2u(driven_at[1]) << 32);
            ret[1] = shvi_f2u(driven_at[2]);
            break;
        }
        if (replaying && vehicle_present) {
            ret[0] = shvi_f2u(driven_at[0]) | (shvi_f2u(driven_at[1]) << 32);
            ret[1] = shvi_f2u(driven_at[2]);
            break;
        }
        if (replaying) {
            ret[0] = shvi_f2u(-2755.f) | (shvi_f2u(-2915.f) << 32);
            ret[1] = shvi_f2u(12.f);
            break;
        }
        ret[0] = shvi_f2u(101.0f) | (shvi_f2u(200.0f) << 32);
        ret[1] = shvi_f2u(10.0f);
        break;
    case hash("GET_ENTITY_MODEL"):
        CHECK(argc == 2 && mock_ped(ped) && mock_ped(ped)->live);
        ret[0] = kModel;
        break;
    case hash("SET_ENTITY_COORDS"):
        CHECK(argc == 9 && mock_ped(ped) && mock_ped(ped)->live);
        CHECK(!same_ref(ped, front));
        mock_ped(ped)->north_position = unpack_float(args[2] >> 32);
        if (replaying) check_circle(args[2], args[3]);
        else CHECK(args[3] == shvi_f2u(10.0f));
        CHECK(args[7] == 0 && args[8] == shvi_f2u(-1.0f));
        ++moves;
        break;
    case hash("SET_ENTITY_HEADING"):
        if (same_ref(ped, kVehicle)) {
            check_follow_target(ped);
            CHECK(argc == 3);
            const float requested = unpack_float(args[2]);
            CHECK(std::abs(std::remainder(requested - car_heading, 2.0f * std::numbers::pi_v<float>)) <= 0.081f);
            car_heading = requested;
            ++steering_calls;
            break;
        }
        CHECK(!same_ref(ped, front));
        [[fallthrough]];
    case hash("SET_ENTITY_INVINCIBLE"):
    case hash("CLEAR_PED_TASKS"):
    case hash("SET_BLOCKING_OF_NON_TEMPORARY_EVENTS"):
    case hash("SET_ENTITY_COLLISION"):
    case hash("FREEZE_ENTITY_POSITION"):
    case hash("SET_ENTITY_AS_MISSION_ENTITY"):
        CHECK(mock_ped(ped) && mock_ped(ped)->live);
        break;
    case hash("DELETE_PED"): {
        CHECK(argc == 1);
        auto& ref = *reinterpret_cast<Ref*>(args[0]);
        auto* object = mock_ped(ref);
        CHECK(object && object->live);
        if (same_ref(ref, front)) front = {};
        if (same_ref(ref, driver)) driver = {};
        object->live = false;
        ref = {};
        ++deletes;
        break;
    }
    default:
        CHECK(false);
    }
    return ret;
}

shvi_api mock_api() {
    shvi_api api{};
    api.size = sizeof(api);
    api.abi_major = 1;
    api.abi_minor = 7;
    api.game_build = [] { ++build_queries; return game_build; };
    api.script_register = [](void* module, shvi_script_fn fn, void* user) {
        CHECK(module == SHVI_THIS_MODULE && fn == script_main && !user);
        ++registrations;
        return SHVI_OK;
    };
    api.script_wait = [](std::uint32_t) { CHECK(false); };
    api.native_exists = [](std::uint64_t name) {
        ++native_lookups;
        if (missing_blend_native && name == hash("SET_PED_DESIRED_MOVE_BLEND_RATIO")) return 0;
        return missing_seat_native && name == hash("SET_PED_INTO_VEHICLE") ? 0 : 1;
    };
    api.native_init = init;
    api.native_push64 = [](std::uint64_t v) { args.at(argc++) = v; };
    api.native_call = call;
    api.entity_ptr = entity;
    api.is_blocked = [] { return 0; };
    api.log = [](const char* message) {
        if (std::string_view(message).starts_with("vicewire_remote: spawn ")) spawn_log.emplace_back(message);
    };
    api.script_function_call = [](std::uint32_t program, std::uint32_t offset, const std::uint64_t* cells,
                                  std::uint32_t count, std::uint64_t* out, std::uint32_t out_count) {
        CHECK(program == kNativeProgram && offset == kCreatePed && count == 13 && out_count == 1);
        CHECK(cells[0] == kModel && starts < peds.size());
        if (replaying) {
            check_circle(cells[1], cells[2]);
            CHECK(std::isfinite(unpack_float(cells[3])));
        } else {
            const auto y = shvi_f2u(200.0f) << 32;
            CHECK(cells[1] == (shvi_f2u(102.0f) | y) || cells[1] == (shvi_f2u(103.0f) | y));
            CHECK(cells[2] == shvi_f2u(10.0f) && cells[3] == shvi_f2u(0.0f));
        }
        for (std::size_t i = 4; i < count; ++i) CHECK(cells[i] == ((i == 6 || i == 10) ? 1u : 0u));
        ++wrapper_calls;
        if (wrapper_result != SHVI_OK || !wrapper_returns_task) return wrapper_result;
        if (!borrowed_owner) {
            refused_task.status_cell = 5ull << 16;
            *out = reinterpret_cast<std::uint64_t>(&refused_task);
            return SHVI_OK;
        }
        auto& task = peds[starts++].task;
        task.owner_cell = kBorrowedOwner;
        task.status_cell = kRunningWord;
        *out = reinterpret_cast<std::uint64_t>(&task);
        return SHVI_OK;
    };
    api.script_object_pin = [](std::uint64_t task, std::uint64_t* pin) {
        CHECK(task == reinterpret_cast<std::uint64_t>(&peds[starts - 1].task));
        *pin = ++pins;
        active_pins.at(pins) = true;
        return SHVI_OK;
    };
    api.script_object_unpin = [](std::uint64_t pin) {
        if (unpin_not_ready) {
            unpin_not_ready = false;
            return SHVI_E_NOT_READY;
        }
        CHECK(pin > 0 && pin < active_pins.size() && active_pins[pin]);
        active_pins[pin] = false;
        ++unpins;
        return SHVI_OK;
    };
    return api;
}

void load_mock(const shvi_api& api, std::uint32_t initial_build) {
    game_build = initial_build;
    build_queries = 0;
    const auto registrations_before = registrations;
    const auto load_result = shvi_plugin_load(&api);
    if (load_result != SHVI_OK) std::cerr << "shvi_plugin_load returned " << load_result << '\n';
    CHECK(load_result == SHVI_OK);
    CHECK(registrations == registrations_before + 1 && build_queries == 0);
    wchar_t executable[4096];
    const auto len = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    CHECK(len && len < std::size(executable));
    CHECK(g_shvi_dir == fs::path(executable).parent_path().parent_path());
}

std::string status_at(const fs::path& dir) {
    const auto status = read_file(dir / "remote_status.txt", kStatusBytes);
    CHECK(status && !status->empty());
    return *status;
}

void test_delayed_build(const shvi_api& api, const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    load_mock(api, 0);
    Runtime runtime(dir, true);

    CHECK(runtime.frame(1000) == kBuildPoll);
    CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
    const auto status_path = dir / "remote_status.txt";
    fs::last_write_time(status_path, fs::last_write_time(status_path) - std::chrono::hours(1));
    const auto first_write = fs::last_write_time(status_path);
    CHECK(runtime.frame(1250) == kBuildPoll);
    CHECK(runtime.frame(2000) == kBuildPoll);
    CHECK(build_queries == 3 && native_lookups == 0 && native_calls == 0 && starts == 0);
    CHECK(fs::last_write_time(status_path) == first_write);

    game_build = kXboxBuild;
    CHECK(runtime.frame(2250) == 0);
    CHECK(build_queries == 4 && native_lookups > 0 && native_calls == 1);
    CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
    runtime.frame(3000);
    CHECK(build_queries == 4 && status_at(dir).find("mode=on\n") != std::string::npos);
}

void test_wrong_build(const shvi_api& api, const fs::path& dir, bool delayed) {
    constexpr auto wrong_build = kXboxBuild + 1;
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    const auto lookups_before = native_lookups, calls_before = native_calls, starts_before = starts;
    load_mock(api, delayed ? 0 : wrong_build);
    Runtime runtime(dir, true);

    if (delayed) {
        CHECK(runtime.frame(1000) == kBuildPoll);
        CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
        game_build = wrong_build;
        CHECK(runtime.frame(1250) == kStatusInterval);
        CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
        CHECK(runtime.frame(2250) == kStatusInterval);
    } else {
        CHECK(runtime.frame(1000) == kStatusInterval);
    }

    const auto status = status_at(dir);
    CHECK(status.find("mode=blocked\n") != std::string::npos);
    CHECK(status.find("last_failure=unsupported title build (PE timestamp mismatch)\n") != std::string::npos);
    const auto queries_before = build_queries;
    game_build = kXboxBuild;
    CHECK(runtime.frame(4000) == kStatusInterval);
    CHECK(build_queries == queries_before && status_at(dir) == status);
    CHECK(native_lookups == lookups_before && native_calls == calls_before && starts == starts_before);
}

class TestPublisher {
public:
    TestPublisher() {
        const auto prefix = L"Local\\VicewireRemote-v1-" + std::to_wstring(GetCurrentProcessId());
        lock = CreateMutexW(nullptr, FALSE, (prefix + L"-lock").c_str());
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     static_cast<DWORD>(bytes.size()), (prefix + L"-data").c_str());
        CHECK(lock && section);
        view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, bytes.size());
        CHECK(view);
        constexpr char header[] = "VWRM\x01\x00\x40\x00\x08\x00\x00\x00\x00\x00\x00\x00";
        std::memcpy(bytes.data(), header, remote::kHeaderBytes);
    }

    ~TestPublisher() {
        UnmapViewOfFile(view);
        CloseHandle(section);
        CloseHandle(lock);
    }

    void record(std::size_t slot, remote::Kind kind, Key key, Ms tick, float x_offset = 0.0f,
                std::uint32_t flags = 1, float north = 0.f, std::optional<std::uint32_t> sender = {},
                float y = 200.0f) {
        auto* p = bytes.data() + remote::kHeaderBytes + remote::kRecordBytes * slot;
        std::memset(p, 0, remote::kRecordBytes);
        put(p, 0, static_cast<std::uint32_t>(kind));
        put(p, 4, key.peer);
        put(p, 8, key.generation);
        put(p, 16, tick);
        if (kind == remote::Kind::Pose) {
            put(p, 24, ++seq);
            put(p, 28, flags);
            put(p, 32, 102.0f + static_cast<float>(slot) + x_offset);
            put(p, 36, y);
            put(p, 40, 10.0f);
            put(p, 48, north);
            put(p, 60, sender.value_or(static_cast<std::uint32_t>(tick)));
        }
        publish(bytes);
    }

    void publish(const remote::Bytes& sample) {
        CHECK(WaitForSingleObject(lock, 0) == WAIT_OBJECT_0);
        std::memcpy(view, sample.data(), sample.size());
        CHECK(ReleaseMutex(lock));
    }

private:
    template <typename T>
    static void put(std::uint8_t* ptr, std::size_t at, const T& value) {
        static_assert(std::endian::native == std::endian::little);
        std::memcpy(ptr + at, &value, sizeof(value));
    }
    remote::Bytes bytes{};
    std::uint32_t seq = 0;
    HANDLE lock = nullptr, section = nullptr;
    void* view = nullptr;
};

void set_task_status(unsigned index, int status) {
    auto& word = peds[index].task.status_cell;
    word = (word & ~kTaskStateBits) | (static_cast<std::uint64_t>(status) << 16);
}

void complete(unsigned index, Ref ref) {
    set_task_status(index, kTaskComplete);
    peds[index].task.ref = ref;
    peds[index].live = mock_ped(ref) == &peds[index];
}

// Exercise the exported entry point, the registered script fiber and the
// plugin's own settings lookup. Only the game-side ABI is supplied by the host.
void test_binary(shvi_api api, const fs::path& dir, const fs::path& built) {
    CHECK(built.is_absolute() && built.filename() == "vicewire_remote.asi" && fs::is_regular_file(built));
    const auto plugin = dir / "plugins/vicewire_remote.asi";
    CHECK(fs::create_directory(plugin.parent_path()));
    CHECK(fs::copy_file(built, plugin));
    std::ofstream(dir / "remote.txt") << "on ride\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    static const auto library = LoadLibraryExW(plugin.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    CHECK(library);
    const auto load = std::bit_cast<shvi_plugin_load_fn>(GetProcAddress(library, "shvi_plugin_load"));
    CHECK(load && load != shvi_plugin_load);
    static shvi_script_fn entry = nullptr;
    static auto host = ConvertThreadToFiber(nullptr);
    CHECK(host);
    api.script_register = [](void* module, shvi_script_fn fn, void* user) {
        HMODULE owner = nullptr;
        CHECK(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(module), &owner) && owner == library);
        CHECK(!entry && fn && fn != script_main && !user);
        entry = fn;
        return SHVI_OK;
    };
    api.script_wait = [](std::uint32_t ms) {
        CHECK(ms == 0);
        SwitchToFiber(host);
    };
    auto old = api;
    old.abi_minor = 6;
    CHECK(load(&old) == SHVI_E_ABI_MISMATCH && !entry);
    CHECK(load(&api) == SHVI_OK && entry && !build_queries);
    auto fiber = CreateFiber(0, [](void*) {
        entry(nullptr);
        CHECK(false); // the script must yield to the host
    }, nullptr);
    CHECK(fiber);
    game_build = kXboxBuild;
    seated_test = vehicle_present = true;
    driver = kLocal;
    TestPublisher writer;
    const auto tick = [&](remote::Kind kind, bool paired) {
        const auto flags = (2u << 24) | (7u << 8) | (paired ? 1u << 31 : 0u);
        writer.record(0, kind, {7, 1}, GetTickCount64(), 0, flags);
        SwitchToFiber(fiber);
    };
    tick(remote::Kind::Pose, false);
    CHECK(build_queries == 1 && !seat_calls && !starts);
    CHECK(status_at(dir).find("mode=on\nmailbox=open\npeers=1\n") != std::string::npos);
    tick(remote::Kind::Pose, true);
    CHECK(starts == 1 && pins == 1 && !seat_calls);
    complete(0, {10, 3});
    tick(remote::Kind::Pose, true);
    CHECK(unpins == 1 && seat_calls == 1 && same_ref(front, {10, 3}) && !moves);
    tick(remote::Kind::Left, false);
    CHECK(deletes == 1 && !front.lo && !peds[0].live && same_ref(driver, kLocal));
    // The real script has no return path. This test runs in its own process.
    DeleteFiber(fiber);
    CHECK(ConvertFiberToThread());
    CHECK(FreeLibrary(library));
    CHECK(fs::remove(plugin));
    std::cout << "Compiled plugin loaded. Old ABI rejected, paired passenger seated and removed on leave. Mock game calls only.\n";
}

void test_replica_lifecycle(const shvi_api& api, const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    TestPublisher writer;
    Runtime runtime(dir, true);

    const auto calls_before_idle = native_calls;
    CHECK(runtime.frame(1000) == 0);
    CHECK(build_queries == 1 && native_calls == calls_before_idle);
    CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
    std::ofstream(dir / "remote.txt") << "on\n";
    writer.record(0, remote::Kind::Pose, {2, 1}, 1250);
    writer.record(1, remote::Kind::Pose, {3, 2}, 1250);
    runtime.frame(1250);
    CHECK(starts == 1 && pins == 1 && moves == 0);
    complete(0, {10, 3});
    runtime.frame(1350);
    CHECK(starts == 1 && pins == 1 && unpins == 1 && moves == 1);
    runtime.frame(1749);
    CHECK(starts == 1);
    runtime.frame(1750);
    CHECK(starts == 2 && pins == 2);
    complete(1, {11, 3});
    runtime.frame(1800);
    CHECK(unpins == 2 && peds[0].live && peds[1].live);

    writer.record(0, remote::Kind::Left, {2, 1}, 1850);
    runtime.frame(1850);
    CHECK(deletes == 1 && !peds[0].live && peds[1].live);
    runtime.frame(4249);
    CHECK(peds[1].live);
    runtime.frame(4250);
    CHECK(deletes == 2 && !peds[1].live);

    writer.record(0, remote::Kind::Pose, {4, 3}, 4500);
    runtime.frame(4500);
    CHECK(starts == 3 && pins == 3 && unpins == 2);
    std::ofstream(dir / "remote.txt") << "off\n";
    runtime.frame(4750);
    complete(2, {12, 3});
    const auto moved_before_late = moves;
    runtime.frame(4800);
    CHECK(unpins == 3 && deletes == 3 && moves == moved_before_late);
    CHECK(status_at(dir).find("mode=on\n") != std::string::npos);
    runtime.frame(5249);
    const auto status = status_at(dir);
    CHECK(status.find("mode=off\n") != std::string::npos);
    CHECK(status.find("peds_alive=0\n") != std::string::npos);
    CHECK(status.find("tasks_pending=0\n") != std::string::npos);
    CHECK(status.find("creates=3\ndeletes=3\nfailures=0\n") != std::string::npos);

    std::ofstream(dir / "remote.txt") << "on\n";
    writer.record(0, remote::Kind::Pose, {5, 4}, 5500);
    runtime.frame(5500);
    CHECK(starts == 4 && pins == 4);
    complete(3, kLocal);
    runtime.frame(5600);
    CHECK(unpins == 4 && deletes == 3 && moves == moved_before_late);
    runtime.frame(7000);
    CHECK(starts == 4);
    const auto halted = status_at(dir);
    CHECK(halted.find("mode=halted\n") != std::string::npos);
    CHECK(halted.find("failures=1\n") != std::string::npos);
}

void test_borrowed_owner(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    tick_owner = 0;
    model_resident = false;
    const auto first_start = starts, first_pin = pins, first_unpin = unpins;
    TestPublisher writer;
    Runtime runtime(dir, true);
    writer.record(0, remote::Kind::Pose, {6, 5}, 1000);
    runtime.frame(1000);
    CHECK(starts == first_start + 1 && pins == first_pin + 1 && unpins == first_unpin);
    runtime.frame(1050);
    runtime.frame(1100);
    runtime.frame(1150);
    CHECK(unpins == first_unpin && !peds[first_start].live && spawn_log.empty());
    complete(first_start, {10 + first_start, 3});
    unpin_not_ready = true;
    runtime.frame(1200);
    CHECK(unpins == first_unpin && spawn_log.size() == 1);
    const auto& created = spawn_log.back();
    CHECK(created.find("attempt=1/5 outcome=created rc=0 tick_owner=0 model=0x6B13B6B43F959856 model_loaded=0 task=0x") != std::string::npos);
    CHECK(created.find("frames=4 waited_ms=200 return_status=3 status=5 result=") != std::string::npos);
    CHECK(created.find(":0000000000000003 limit=0") != std::string::npos);
    CHECK(created.find("task_owner=11 return_state_word=0x1122334440030012 state_word=0x1122334440050012") != std::string::npos);
    runtime.frame(1250);
    CHECK(unpins == first_unpin + 1 && spawn_log.size() == 1);
    writer.record(0, remote::Kind::Left, {6, 5}, 2000);
    runtime.frame(2000);
    CHECK(!peds[first_start].live);
    CHECK(status_at(dir).find("spawn_calls=1\nlast_spawn_deferred=none\n") != std::string::npos);
    model_resident = true;
    tick_owner = 42;
}

void test_deferred_refusals(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    borrowed_owner = false;
    const auto first_call = wrapper_calls, first_start = starts, first_pin = pins;
    TestPublisher writer;
    Runtime runtime(dir, true);
    const Key first_peer{7, 6}, second_peer{8, 7};
    for (Ms now = 1000; now <= 6500; now += 250) {
        writer.record(0, remote::Kind::Pose, first_peer, now);
        writer.record(1, remote::Kind::Pose, second_peer, now);
        runtime.frame(now);
        CHECK(wrapper_calls == first_call + 1 + (now - 1000) / kSpawnDelay);
        CHECK(starts == first_start && pins == first_pin);
        if (now <= 4000) CHECK(spawn_log.empty());
        else CHECK(spawn_log.size() == 2);
    }
    CHECK(spawn_log[0].find("peer=8 gen=7 waited_ms=3250 reason=task_result_empty_at_return") != std::string::npos);
    CHECK(spawn_log[1].find("peer=7 gen=6 waited_ms=3250 reason=task_result_empty_at_return") != std::string::npos);
    CHECK(spawn_log[1].find("tick_owner=42 model_loaded=1") != std::string::npos);
    const auto deferred = status_at(dir);
    CHECK(deferred.find("creates=0\ndeletes=0\nfailures=0\n") != std::string::npos);
    CHECK(deferred.find("last_spawn_deferred=7,6,task_result_empty_at_return\n") != std::string::npos);
    CHECK(deferred.find("spawn_deferred_0=task_result_empty_at_return\n") != std::string::npos);
    CHECK(deferred.find("spawn_deferred_1=task_result_empty_at_return\n") != std::string::npos);

    borrowed_owner = true;
    writer.record(0, remote::Kind::Pose, first_peer, 7000);
    writer.record(1, remote::Kind::Left, second_peer, 7000);
    runtime.frame(7000);
    CHECK(wrapper_calls == first_call + 13 && starts == first_start + 1 && pins == first_pin + 1);
    complete(first_start, {10 + first_start, 3});
    runtime.frame(7050);
    CHECK(spawn_log.size() == 3);
    CHECK(spawn_log.back().find("peer=7 gen=6 attempt=1/5 outcome=created") != std::string::npos);
    CHECK(status_at(dir).find("spawn_deferred_0=") == std::string::npos);
    CHECK(status_at(dir).find("spawn_deferred_1=") == std::string::npos);
    writer.record(0, remote::Kind::Left, first_peer, 8000);
    runtime.frame(8000);
    CHECK(!peds[first_start].live);
    CHECK(status_at(dir).find("last_spawn_deferred=7,6,task_result_empty_at_return\n") != std::string::npos);
}

void test_wrapper_wait(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    wrapper_result = SHVI_E_NOT_READY;
    const auto first_start = starts, first_call = wrapper_calls;
    TestPublisher writer;
    Runtime runtime(dir, true);
    const Key peer{9, 8};
    for (Ms now = 1000; now <= 4500; now += 500) {
        writer.record(0, remote::Kind::Pose, peer, now);
        runtime.frame(now);
    }
    CHECK(spawn_log.size() == 1 && wrapper_calls == first_call + 8 && starts == first_start);
    CHECK(spawn_log.back().find("reason=wrapper_not_ready") != std::string::npos);

    wrapper_result = SHVI_OK;
    wrapper_returns_task = false;
    writer.record(0, remote::Kind::Pose, peer, 5000);
    runtime.frame(5000);
    CHECK(spawn_log.size() == 1 && wrapper_calls == first_call + 9 && starts == first_start);
    CHECK(status_at(dir).find("spawn_deferred_0=wrapper_returned_no_task\n") != std::string::npos);
    CHECK(status_at(dir).find("last_spawn_deferred=9,8,wrapper_not_ready\n") != std::string::npos);

    std::ofstream(dir / "remote.txt") << "off\n";
    runtime.frame(6000);
    CHECK(status_at(dir).find("mode=off\n") != std::string::npos);
    CHECK(status_at(dir).find("spawn_deferred_0=") == std::string::npos);
    wrapper_returns_task = true;
}

void test_task_retry_limit(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    const auto first_start = starts, first_pin = pins, first_unpin = unpins;
    TestPublisher writer;
    Runtime runtime(dir, true);
    const Key same_generation{10, 9};
    for (unsigned attempt = 1; attempt <= 5; ++attempt) {
        const Ms now = 1000 + (attempt - 1) * 600;
        writer.record(0, remote::Kind::Pose, same_generation, now);
        runtime.frame(now);
        CHECK(starts == first_start + attempt && pins == first_pin + attempt);
        complete(starts - 1, {});
        runtime.frame(now + 50);
        runtime.frame(now + 549);
        CHECK(starts == first_start + attempt && unpins == first_unpin + attempt);
        CHECK(spawn_log.size() == attempt);
        CHECK(spawn_log.back().find("outcome=completed-empty") != std::string::npos);
        CHECK(spawn_log.back().find("frames=1 waited_ms=50 return_status=3 status=5 result=0000000000000000:0000000000000000") != std::string::npos);
    }
    CHECK(spawn_log.back().find("limit=1") != std::string::npos);
    writer.record(0, remote::Kind::Pose, same_generation, 4500, 300.0f);
    runtime.frame(4500);
    CHECK(status_at(dir).find("failures=5\nlast_failure=ped creation retry limit reached\n") != std::string::npos);

    // Leaving range, coming back, and switching off then on cannot reset this generation's budget.
    writer.record(0, remote::Kind::Pose, same_generation, 5000);
    runtime.frame(5000);
    std::ofstream(dir / "remote.txt") << "off\n";
    runtime.frame(5250);
    std::ofstream(dir / "remote.txt") << "on\n";
    runtime.frame(5500);
    CHECK(starts == first_start + 5 && spawn_log.size() == 5);

    const auto new_task = starts;
    writer.record(0, remote::Kind::Pose, {11, 10}, 6000);
    runtime.frame(6000);
    CHECK(starts == new_task + 1 && pins == first_pin + 6 && spawn_log.size() == 5);
    complete(new_task, {});
    runtime.frame(6100);
    CHECK(unpins == first_unpin + 6 && spawn_log.size() == 6);
    CHECK(spawn_log.back().find("peer=11 gen=10 attempt=1/5 outcome=completed-empty") != std::string::npos);
    CHECK(spawn_log.back().find("frames=1 waited_ms=100 return_status=3 status=5") != std::string::npos);
    runtime.frame(6599);
    CHECK(starts == new_task + 1);
    runtime.frame(6600);
    CHECK(starts == new_task + 2);
    complete(new_task + 1, {});
    runtime.frame(6650);
    CHECK(unpins == first_unpin + 7);
}

void test_title_failure_backoff(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    const auto first = starts, first_unpin = unpins;
    TestPublisher writer;
    Runtime runtime(dir, true);
    const Key failed_peer{16, 1}, another_peer{17, 2};
    writer.record(0, remote::Kind::Pose, failed_peer, 1000);
    runtime.frame(1000);
    const auto pending = status_at(dir);
    CHECK(pending.find("task_state_0=peer=16 gen=1 task=0x") != std::string::npos);
    CHECK(pending.find("return_state_word=0x1122334440030012 state_word=0x1122334440030012") != std::string::npos);

    set_task_status(first, kTaskFailed);
    runtime.frame(1050);
    CHECK(unpins == first_unpin + 1 && spawn_log.size() == 1);
    const auto& failed = spawn_log.back();
    CHECK(failed.find("peer=16 gen=1 attempt=1/5 outcome=task-failed") != std::string::npos);
    CHECK(failed.find("waited_ms=50 return_status=3 status=7 result=0000000000000000:0000000000000000") != std::string::npos);
    CHECK(failed.find("task_owner=11 return_state_word=0x1122334440030012 state_word=0x1122334440070012 retry_after_ms=30000") != std::string::npos);
    runtime.frame(2000);
    const auto failed_status = status_at(dir);
    CHECK(failed_status.find("mode=on\n") != std::string::npos);
    CHECK(failed_status.find("tasks_pending=0\n") != std::string::npos);
    CHECK(failed_status.find("failures=1\nlast_failure=spawn request failed in title\n") != std::string::npos);
    CHECK(failed_status.find("last_spawn=peer=16 gen=1 attempt=1/5 outcome=task-failed") != std::string::npos);
    CHECK(failed_status.find("state_word=0x1122334440070012") != std::string::npos);

    writer.record(1, remote::Kind::Pose, another_peer, 2050);
    runtime.frame(2050);
    CHECK(starts == first + 2);
    complete(first + 1, {11 + first, 3});
    runtime.frame(2100);
    CHECK(peds[first + 1].live && unpins == first_unpin + 2);
    writer.record(1, remote::Kind::Left, another_peer, 2150);
    runtime.frame(2150);
    CHECK(!peds[first + 1].live);

    writer.record(0, remote::Kind::Pose, failed_peer, 31049);
    runtime.frame(31049);
    CHECK(starts == first + 2);
    runtime.frame(31050);
    CHECK(starts == first + 3);
    set_task_status(first + 2, kTaskCanceled);
    runtime.frame(31100);
    CHECK(unpins == first_unpin + 3);
    CHECK(spawn_log.back().find("peer=16 gen=1 attempt=2/5 outcome=task-canceled") != std::string::npos);
    CHECK(spawn_log.back().find("status=6 result=") != std::string::npos);
}

void test_unsettled_task_backoff(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    spawn_log.clear();
    const auto first = starts, first_unpin = unpins;
    TestPublisher writer;
    Runtime runtime(dir, true);
    const Key stuck_peer{18, 3}, another_peer{19, 4};
    writer.record(0, remote::Kind::Pose, stuck_peer, 1000);
    runtime.frame(1000);

    writer.record(1, remote::Kind::Pose, another_peer, 1500);
    runtime.frame(1500);
    CHECK(starts == first + 2 && unpins == first_unpin);
    complete(first + 1, {11 + first, 3});
    runtime.frame(1550);
    CHECK(peds[first + 1].live && unpins == first_unpin + 1);
    writer.record(1, remote::Kind::Left, another_peer, 1600);
    runtime.frame(1600);
    CHECK(!peds[first + 1].live);

    writer.record(0, remote::Kind::Pose, stuck_peer, 10000);
    runtime.frame(10000);
    CHECK(status_at(dir).find("tasks_pending=1\n") != std::string::npos);
    runtime.frame(10999);
    CHECK(unpins == first_unpin + 1 && spawn_log.size() == 1);
    unpin_not_ready = true;
    runtime.frame(11000);
    CHECK(unpins == first_unpin + 1 && spawn_log.size() == 2);
    CHECK(spawn_log.back().find("outcome=task-did-not-settle") != std::string::npos);
    CHECK(spawn_log.back().find("waited_ms=10000 return_status=3 status=3") != std::string::npos);
    CHECK(spawn_log.back().find("state_word=0x1122334440030012 retry_after_ms=30000") != std::string::npos);
    runtime.frame(11001);
    runtime.frame(12000);
    CHECK(unpins == first_unpin + 2 && spawn_log.size() == 2);
    const auto status = status_at(dir);
    CHECK(status.find("mode=on\n") != std::string::npos);
    CHECK(status.find("tasks_pending=0\n") != std::string::npos);
    CHECK(status.find("failures=1\nlast_failure=spawn task did not settle\n") != std::string::npos);
    CHECK(status.find("last_spawn=peer=18 gen=3 attempt=1/5 outcome=task-did-not-settle") != std::string::npos);
    CHECK(status.find("task_state_0=") == std::string::npos);

    writer.record(0, remote::Kind::Pose, stuck_peer, 40999);
    runtime.frame(40999);
    CHECK(starts == first + 2);
    runtime.frame(41000);
    CHECK(starts == first + 3);
    complete(first + 2, {12 + first, 3});
    writer.record(0, remote::Kind::Pose, stuck_peer, 45000);
    runtime.frame(45000);
    CHECK(peds[first + 2].live && unpins == first_unpin + 3);
    CHECK(spawn_log.back().find("peer=18 gen=3 attempt=2/5 outcome=created") != std::string::npos);
    writer.record(0, remote::Kind::Left, stuck_peer, 45050);
    runtime.frame(45050);
    CHECK(!peds[first + 2].live);
}

}  // namespace

void test_slot_reuse(const fs::path& dir) {
    CHECK(fs::create_directory(dir));
    std::ofstream(dir / "remote.txt") << "on\n";
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    TestPublisher writer;
    Runtime runtime(dir, true);
    const auto saved_result = wrapper_result;
    wrapper_result = SHVI_E_NOT_READY;
    writer.record(0, remote::Kind::Pose, {20, 10}, 1000);
    runtime.frame(1000);
    runtime.frame(2000);
    CHECK(status_at(dir).find("peers=1\n") != std::string::npos);
    // A fresh mailbox can reuse a slot with a lower generation and new peer.
    writer.record(0, remote::Kind::Pose, {21, 1}, 2100);
    runtime.frame(2100);
    runtime.frame(3000);
    CHECK(status_at(dir).find("peer_0=21,1\n") != std::string::npos);
    // Reconnect moves the peer, leaving its former slot empty.
    writer.record(0, remote::Kind::Empty, {}, 0);
    writer.record(1, remote::Kind::Pose, {21, 2}, 3100);
    runtime.frame(3100);
    runtime.frame(4000);
    const auto status = status_at(dir);
    CHECK(status.find("peers=1\n") != std::string::npos);
    CHECK(status.find("peer_0=") == std::string::npos);
    CHECK(status.find("peer_1=21,2\n") != std::string::npos);
    writer.record(1, remote::Kind::Empty, {}, 0);
    runtime.frame(4100);
    runtime.frame(5000);
    CHECK(status_at(dir).find("peers=0\n") != std::string::npos);
    wrapper_result = saved_result;
}

// Replay only the synthetic loopback fixture produced by the Rust workers.
// The copied bytes go through the actual Windows mapping and script tick.
void replay_worker(const shvi_api& api, const fs::path& dir, const fs::path& file,
                   Mode mode = Mode::Wrapper, bool timed = false) {
    replaying = true;
    const bool ride = ride_mode(mode), follow = mode == Mode::Follow;
    gait_test = mode == Mode::Gaits;
    seated_test = ride;
    follow_test = follow;
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote.txt") << (gait_test ? "on gaits\n" : follow ? "on follow\n" : ride ? "on ride\n" : "on\n");
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    TestPublisher writer;
    Runtime runtime(dir, true);
    std::ifstream stream(file, std::ios::binary);
    CHECK(stream);
    remote::Bytes bytes;
    Ms now = 0;
    unsigned frames = 0;
    const bool first_driver = file.filename() == (timed ? "skew-driver.vwt" : "driver.vwr");
    Ms max_age = 0;
    unsigned delayed_frames = 0;
    bool paired = false, swapped = false, cleared = false, resumed = false;
    Ms calibration_start = 0;
    unsigned seated_frames = 0;
    Ms previous_tick = 0;
    float travelled = 0;
    std::uint64_t last_generation = 0, before_outage = 0;
    unsigned lifetimes = 0;
    while (stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        ++frames;
        if (timed) {
            Ms observed = 0;
            CHECK(stream.read(reinterpret_cast<char*>(&observed), sizeof(observed)));
            CHECK(observed >= now);
            now = observed;
        }
        const auto snapshot = remote::decode(bytes);
        CHECK(snapshot);
        const remote::Record* live = nullptr;
        for (const auto& r : *snapshot) {
            if (timed) CHECK(r.received_ms <= now);
            else now = std::max(now, r.received_ms);
            if (r.kind != remote::Kind::Pose) continue;
            CHECK(!live);
            live = &r;
        }
        if (!now) continue;
        // Only the vehicle and local driver's presence are simulated here.
        // The marker, ordering, position and role come from the captured client.
        const auto revision = live ? ((live->pose.flags >> 8) & 0xffffu) : 0;
        if (timed && live && (live->pose.flags & (remote::kPairedDriver | remote::kPairedPassenger))) {
            const auto age = now - live->received_ms;
            max_age = std::max(max_age, age);
            if (age >= 50) ++delayed_frames;
        }
        const bool local_driver = revision == (first_driver ? 2u : 3u);
        const bool local_passenger = follow && revision == (first_driver ? 3u : 2u);
        if (gait_test) {
            // Only the local character's calibration is synthetic here.
            // The remote gait comes from the reconnecting worker's velocity.
            observed_gait = -1;
            if (cleared && live && revision == 0) {
                if (!calibration_start) calibration_start = now;
                const auto elapsed = now - calibration_start;
                observed_gait = elapsed < 600 ? 0 : elapsed < 1200 ? 1 : 2;
            }
        }
        if (follow) {
            // Simulate manual seat selection only after the old replica has
            // left. Only the first local passenger frame sets an initial car
            // position. Later motion must come from the plugin's commands.
            if (!mock_ped(driver) && !mock_ped(front)) {
                if (local_passenger && !same_ref(front, kLocal)) {
                    car_heading = live->pose.heading;
                    driven_at = live->pose.pos;
                    driven_at[0] += std::sin(car_heading);
                    driven_at[1] -= std::cos(car_heading);
                }
                vehicle_present = local_driver || local_passenger;
                driver = local_driver ? kLocal : Ref{};
                front = local_passenger ? kLocal : Ref{};
            }
            if (same_ref(front, kLocal) && previous_tick && now - previous_tick <= 100) {
                const float ds = car_speed * static_cast<float>(now - previous_tick) / 1000.f;
                driven_at[0] -= std::sin(car_heading) * ds;
                driven_at[1] += std::cos(car_heading) * ds;
                travelled += ds;
            }
            if (local_driver) driven_at = live->pose.pos;
            previous_tick = now;
        } else {
            vehicle_present = ride && local_driver;
            driver = vehicle_present ? kLocal : Ref{};
            if (vehicle_present) driven_at = live->pose.pos;
        }
        writer.publish(bytes);
        const auto before = starts;
        runtime.frame(now);
        if (starts > before) {
            complete(before, {10 + before, 3});
            runtime.frame(now);
        }
        if (ride) {
            if (!vehicle_present) CHECK(!front.lo);
            if (mock_ped(front)) {
                CHECK(live && remote::seat(live->pose) == 2);
                ++seated_frames;
            }
            if (mock_ped(driver)) CHECK(local_passenger && live && remote::seat(live->pose) == 1);
            if (follow && !local_passenger) CHECK(car_speed == 0);
        }
        if (!live) {
            if (swapped) {
                CHECK(gait_test ? starts == deletes : deletes >= 1);
                cleared = true;
            }
            continue;
        }
        const auto generation = live->key.generation;
        // A newer local assignment can retire a stale seat before the
        // partner's new record arrives. Count that extra lifetime separately
        // from the one required for recovery after the outage.
        if (generation != last_generation) {
            CHECK(generation > last_generation);
            ++lifetimes;
            last_generation = generation;
        }
        const auto epoch = (live->pose.flags >> 8) & 0xffffu;
        const std::string_view role = remote::motion_name(live->pose);
        if (epoch == 2) {
            CHECK(role == (first_driver ? "passenger" : "driver"));
            paired = true;
        } else if (epoch == 3) {
            CHECK(paired && role == (first_driver ? "driver" : "passenger"));
            swapped = true;
            before_outage = generation;
        } else if (cleared && epoch == 0 && role == "walk") {
            CHECK(before_outage && generation > before_outage);
            resumed = true;
        }
    }
    CHECK(stream.eof() && stream.gcount() == 0);
    runtime.frame(now + remote::kTimeoutMs + 1);
    CHECK(paired && swapped);
    CHECK(starts == deletes && pins == unpins);
    if (timed) {
        // This fixture exercises a switch under loss, without a relay restart.
        CHECK(follow && delayed_frames >= 20 && max_age >= 50);
        std::cout << "Delayed seat samples: " << delayed_frames << " frames aged at least 50 ms, "
                  << max_age << " ms maximum, " << seat_calls << " seat requests\n";
    } else {
        CHECK(cleared && resumed && moves > 2);
    }
    if (follow) {
        CHECK(seat_calls == 2 && seated_frames >= 2);
        CHECK(!mock_ped(driver) && !mock_ped(front) && steering_calls >= 10 && throttle_calls >= 10);
        CHECK(travelled > 1.f && car_speed == 0);
        std::cout << "Passenger-side replay: " << steering_calls << " updates, "
                  << travelled << " m simulated motion, stopped at " << car_speed << " m/s\n";
    }
    else if (gait_test) {
        CHECK(starts > 0 && !seat_calls && blend_writes && blend_reads && local_reads >= 9);
        CHECK(peds[starts - 1].blend == observed_ratios[1]);
        std::cout << "On-foot replay: local samples=" << local_reads << ", requests=" << blend_writes
                  << ", mock readbacks=" << blend_reads << ", walking after reconnect\n";
    }
    else if (ride) CHECK(seat_calls == 1 && seated_frames >= 2 && !front.lo);
    else CHECK(lifetimes >= 2 && starts == lifetimes && !seat_calls);
    CHECK(status_at(dir).find("peers=0\n") != std::string::npos);
    std::cout << frames << " Windows snapshots passed through the plugin, "
              << moves << " mock placements, " << starts << " balanced replica lifetimes, "
              << seat_calls << " seat placements, " << seated_frames << " passenger frames\n";
}

void test_front_seat(const shvi_api& api, const fs::path& dir) {
    seated_test = true;
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    std::ofstream(dir / "remote.txt") << "on ride\n";
    TestPublisher writer;
    constexpr auto passenger = (2u << 24) | (7u << 8);
    static constexpr auto pair = passenger | (1u << 31);
    constexpr Key peer{7, 1};
    missing_seat_native = true;
    {
        Runtime blocked(dir, true);
        writer.record(0, remote::Kind::Pose, peer, 500, 0, pair);
        blocked.frame(500);
        CHECK(status_at(dir).find("mode=blocked\n") != std::string::npos && !starts);
    }
    missing_seat_native = false;
    Runtime runtime(dir, true);
    auto tick = [&](Ms now, std::uint32_t flags = pair, float offset = 0) {
        writer.record(0, remote::Kind::Pose, peer, now, offset, flags);
        runtime.frame(now);
    };
    tick(1000); // no local vehicle
    vehicle_present = true;
    driver = kOccupant;
    tick(1100); // wrong driver
    driver = kLocal;
    front = kOccupant;
    tick(1200);
    CHECK(same_ref(front, kOccupant));
    front = {};
    seat_free = false;
    tick(1300);
    seat_free = true;
    tick(1400, passenger); // no matching driver echo
    tick(1500, pair, 30.f);
    CHECK(starts == 0 && seat_calls == 0);
    tick(1600);
    CHECK(starts == 1);
    complete(0, {10, 3});
    tick(1650);
    CHECK(seat_calls == 1 && same_ref(front, {10, 3}) && moves == 0);
    tick(1700);
    tick(1800, passenger); // one missing driver acknowledgement
    tick(1850);
    tick(2000);
    CHECK(status_at(dir).find("front_passenger=1\n") != std::string::npos);
    CHECK(seat_calls == 1 && moves == 0);
    runtime.frame(2251); // stale authority retires the passenger promptly
    CHECK(!front.lo && deletes == 1 && moves == 0);
    tick(2600);
    CHECK(starts == 2);
    complete(1, {11, 3});
    front = kOccupant; // another passenger sat down while the model was loading
    tick(2650);
    CHECK(same_ref(front, kOccupant) && seat_calls == 1 && deletes == 2);
    front = {};
    tick(3200);
    CHECK(starts == 3);
    complete(2, {12, 3});
    tick(3250);
    tick(3300);
    CHECK(front.lo == 12 && seat_calls == 2);
    tick(3350, (1u << 24) | (8u << 8)); // driver handoff
    CHECK(!front.lo && deletes == 3 && moves == 0);
    tick(3900);
    CHECK(starts == 4);
    complete(3, {13, 3});
    allow_seating = false;
    for (Ms now = 3950; now <= 4500; now += 50) tick(now);
    CHECK(!front.lo && seat_calls == 3 && moves == 0 && deletes == 4);
    CHECK(status_at(dir).find("front_passenger=0\n") != std::string::npos);
    allow_seating = true;
    tick(5300);
    CHECK(starts == 5);
    complete(4, {14, 3});
    tick(5350);
    tick(5400);
    CHECK(front.lo == 14 && seat_calls == 4);
    driver = kOccupant;
    tick(5450);
    CHECK(!front.lo && deletes == 5);
    driver = kLocal;
    tick(6000);
    CHECK(starts == 6); // Successful boarding must renew the failure budget.
    complete(5, {15, 3});
    tick(6050);
    tick(6100);
    CHECK(front.lo == 15 && seat_calls == 5);
    writer.record(0, remote::Kind::Left, peer, 6150);
    runtime.frame(6150);
    CHECK(!front.lo && deletes == 6 && pins == unpins && moves == 0);
    std::cout << "Front seat ownership, occupancy, readback, stale pair, handoff and leave passed\n";
}

void test_jitter(const shvi_api& api, const fs::path& dir) {
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    std::ofstream(dir / "remote.txt") << "on\n";
    TestPublisher writer;
    Runtime runtime(dir, true);
    constexpr Key first{2, 1}, second{3, 2};
    writer.record(0, remote::Kind::Pose, first, 1000);
    writer.record(1, remote::Kind::Pose, second, 1000);
    runtime.frame(1000);
    complete(0, {10, 3});
    runtime.frame(1050);
    runtime.frame(1500);
    complete(1, {11, 3});
    runtime.frame(1550);
    CHECK(starts == 2 && peds[0].live && peds[1].live);

    // Peer A runs north. The receiver sees only the first and last
    // updates of each delayed burst. Peer B walks south on a steady link.
    const auto send = [&](bool burst, Ms received, std::uint32_t sent) {
        const auto speed = burst ? 6.f : -2.f;
        const auto y = 200.f + speed * static_cast<float>(sent - 2000) / 1000.f;
        writer.record(burst ? 0 : 1, remote::Kind::Pose, burst ? first : second, received,
                      0, 1, speed, sent, y);
    };
    const auto check_frame = [&](std::uint32_t now) {
        const auto before = moves;
        runtime.frame(now);
        // The first frame and the end of prediction may hold a coordinate.
        // Peer B continues through every burst without stalling.
        if (now > 2100) CHECK(moves >= before + 1 && moves <= before + 2);
        const auto seconds = static_cast<float>(now - 2100) / 1000.f;
        // First peer can rebuffer at most 1 ms (6 mm) of the 201 ms gap.
        const auto north = 200.f + 6.f * seconds;
        CHECK(peds[0].north_position >= north - 0.0061f && peds[0].north_position <= north + 0.0001f);
        CHECK(std::abs(peds[1].north_position - (200.f - 2.f * seconds)) < 0.001f);
    };
    for (std::uint32_t base = 2000; base < 3500; base += 250) {
        send(true, base, base);
        for (std::uint32_t dt = 0; dt <= 200; dt += 50) {
            send(false, base + dt, base + dt);
            if (base + dt >= 2100) check_frame(base + dt);
            else runtime.frame(base + dt);
        }
        send(true, base + 201, base + 50);
        check_frame(base + 201);
        send(true, base + 202, base + 200);
        check_frame(base + 202);
        check_frame(base + 225);
    }
    // Both received the same last sender time. Expiry must use the
    // different local arrival times, even with corrected presentation.
    runtime.frame(3450 + remote::kTimeoutMs);
    CHECK(peds[0].live && !peds[1].live);
    runtime.frame(3452 + remote::kTimeoutMs);
    CHECK(!peds[0].live && starts == 2 && deletes == 2 && pins == unpins);
    std::cout << "Six delayed bursts, independent positions and per-peer expiry passed. Mock game calls only.\n";
}

void test_gaits(const shvi_api& api, const fs::path& dir) {
    gait_test = true;
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    std::ofstream(dir / "remote.txt") << "on gaits\n";
    TestPublisher writer;
    constexpr Key first{3, 4}, second{5, 6};
    missing_blend_native = true;
    {
        Runtime blocked(dir, true);
        writer.record(0, remote::Kind::Pose, first, 500);
        blocked.frame(500);
        CHECK(status_at(dir).find("mode=blocked\n") != std::string::npos && !starts);
    }
    missing_blend_native = false;
    Runtime runtime(dir, true);
    Ms now = 1000;
    auto frames = [&](int gait, unsigned n, float speed, bool both = false) {
        observed_gait = gait;
        for (unsigned i = 0; i < n; ++i) {
            writer.record(0, remote::Kind::Pose, first, now, 0, 1, speed);
            if (both) writer.record(1, remote::Kind::Pose, second, now, 0, 1, 4.5f);
            const auto before = starts;
            runtime.frame(now);
            if (starts != before) {
                complete(before, {10 + before, 3});
                runtime.frame(now);
            }
            now += 50;
        }
    };
    vehicle_present = true;
    frames(2, 5, 1.5f);
    vehicle_present = false;
    frames(3, 5, 1.5f);
    CHECK(local_reads == 0 && !blend_writes);
    frames(0, 6, 1.5f);
    frames(1, 6, 1.5f);
    CHECK(!blend_writes && !blend_reads);
    frames(2, 8, 1.5f, true);
    CHECK(starts == 2 && local_reads >= 9 && blend_reads >= 2);
    CHECK(peds[0].blend == observed_ratios[1] && peds[1].blend == observed_ratios[2]);
    const auto calibrated = local_reads;
    const auto writes = blend_writes;
    frames(0, 4, 1.5f, true);
    CHECK(local_reads == calibrated && blend_writes == writes);
    frames(0, 5, 0.f, true);
    CHECK(peds[0].blend == observed_ratios[0] && peds[1].blend == observed_ratios[2]);
    runtime.frame(now + 300);
    CHECK(peds[1].blend == observed_ratios[0]);
    now += 350;
    reject_blend = true;
    const auto prior = blend_writes;
    frames(0, 28, 4.f);
    CHECK(blend_writes > prior && blend_writes <= prior + 3);
    CHECK(status_at(dir).find("gaits_ready=1\n") != std::string::npos);
    CHECK(status_at(dir).find("gait_mismatches=3\n") != std::string::npos);
    const auto held = blend_writes;
    writer.record(0, remote::Kind::Pose, first, now, 0, 1u << 24, 4.f);
    runtime.frame(now);
    CHECK(deletes == 1 && blend_writes == held);
    writer.record(1, remote::Kind::Left, second, now + 50);
    runtime.frame(now + 50);
    CHECK(deletes == 2 && pins == unpins && blend_writes == held);
    std::cout << "Measured local gaits, independent remote requests, idle, readback and seat guards passed\n";
}

void test_driver(const shvi_api& api, const fs::path& dir) {
    seated_test = follow_test = true;
    load_mock(api, kXboxBuild);
    std::ofstream(dir / "remote_models.txt") << "0x6B13B6B43F959856\n";
    std::ofstream(dir / "remote.txt") << "on follow\n";
    Runtime runtime(dir, true);
    TestPublisher writer;
    constexpr Key peer{3, 4};
    constexpr auto remote_driver = (1u << 24) | (8u << 8);
    static constexpr auto paired = remote_driver | (1u << 30);
    const auto tick = [&](Ms now, std::uint32_t flags = paired, float speed = 2.f) {
        writer.record(0, remote::Kind::Pose, peer, now, 0, flags, speed);
        runtime.frame(now);
    };
    driven_at = {101, 198, 10};
    front = kLocal;
    vehicle_present = true;
    tick(1000, remote_driver);
    mission = true;
    tick(1050);
    mission = false;
    grounded = false;
    tick(1100);
    grounded = true;
    driveable = false;
    tick(1150);
    driveable = true;
    passenger_capacity = 3;
    tick(1200);
    passenger_capacity = 1;
    car_speed = 2;
    tick(1250);
    car_speed = 0;
    driver = kOccupant;
    tick(1300);
    driver = {};
    front = kOccupant;
    tick(1350);
    front = kLocal;
    CHECK(starts == 0 && seat_calls == 0 && throttle_calls == 0);
    tick(1500);
    CHECK(starts == 1);
    complete(0, {10, 3});
    tick(1550);
    CHECK(same_ref(driver, {10, 3}) && seat_calls == 1 && !throttle_calls);
    tick(1600);
    tick(1650);
    CHECK(throttle_calls && steering_calls && car_speed > 0 && moves == 0);
    const auto drives = throttle_calls;
    const auto turns = steering_calls;
    tick(1700, remote_driver);
    CHECK(throttle_calls == drives && steering_calls == turns);
    tick(1750);
    CHECK(throttle_calls > drives && seat_calls == 1);
    CHECK(car_speed > 0);
    runtime.frame(2001);
    CHECK(!driver.lo && same_ref(front, kLocal) && deletes == 1);
    CHECK(car_speed == 0);
    const auto stopped = throttle_calls;
    tick(2200);
    CHECK(starts == 1 && throttle_calls == stopped); // still in deletion cooldown
    tick(2251);
    CHECK(starts == 2);
    complete(1, {11, 3});
    tick(2300);
    tick(2350);
    CHECK(car_speed > 0);
    const auto before_change = throttle_calls;
    driver = kOccupant; // unrelated character replaced the replica
    tick(2400);
    CHECK(same_ref(driver, kOccupant) && throttle_calls == before_change && deletes == 2);
    driver = {};
    tick(2900);
    CHECK(starts == 3);
    complete(2, {12, 3});
    tick(2950);
    tick(3000);
    runtime.frame(3001);
    CHECK(status_at(dir).find("remote_driver=1\n") != std::string::npos);
    CHECK(throttle_calls > stopped);
    tick(3050, paired, 30.f); // target too fast for this private test
    CHECK(car_speed == 0);
    tick(3100);
    CHECK(car_speed > 0);
    tick(3250); // frame stall, no catch-up acceleration
    CHECK(car_speed == 0);
    tick(3300);
    CHECK(car_speed > 0);
    const auto before_loss = throttle_calls;
    tick(3350, (2u << 24) | (9u << 8) | (1u << 31));
    CHECK(!driver.lo && same_ref(front, kLocal) && throttle_calls == before_loss + 1 && car_speed == 0);
    CHECK(deletes == 3 && pins == unpins && moves == 0);
    tick(3900);
    CHECK(starts == 4);
    complete(3, {13, 3});
    tick(3950);
    tick(4000);
    CHECK(car_speed > 0);
    car_speed = 6.01f;
    tick(4050);
    CHECK(car_speed == 0 && !driver.lo && deletes == 4);
    tick(4600);
    CHECK(starts == 5);
    complete(4, {14, 3});
    tick(4650);
    tick(4700);
    CHECK(car_speed > 0);
    grounded = false;
    const auto coasting = throttle_calls;
    tick(4750);
    CHECK(throttle_calls == coasting && mock_ped(driver) && deletes == 4);
    grounded = true;
    tick(4800);
    CHECK(car_speed == 0 && !driver.lo && deletes == 5);
    tick(5400);
    CHECK(starts == 6);
    complete(5, {15, 3});
    tick(5450);
    tick(5500);
    CHECK(car_speed > 0);
    // Passenger heartbeats must not extend the driver's original freshness
    // deadline even if the final marked sample arrives just before expiry.
    for (Ms t = 5550; t < 5750; t += 50) {
        writer.record(0, remote::Kind::Pose, peer, t, 0, paired, 2.f, 5500);
        runtime.frame(t);
    }
    CHECK(car_speed > 0);
    runtime.frame(5750);
    CHECK(!driver.lo && car_speed == 0 && deletes == 6 && pins == unpins);
    std::cout << "Driver readback, local seats, car guards, authority gaps, replacement and handoff passed\n";
}

int wmain(int count, wchar_t** values) {
    const auto api = mock_api();
    // A Windows process ID can be reused between checks in the same build.
    const auto dir = fs::current_path() / (L"mock-shvi-" + std::to_wstring(GetCurrentProcessId())
        + L"-" + std::to_wstring(GetTickCount64()));
    CHECK(fs::create_directory(dir));
    if (count == 3 && std::wstring_view(values[1]) == L"--binary") {
        test_binary(api, dir, values[2]);
        return 0;
    }
    if (count == 2 && std::wstring_view(values[1]) == L"--jitter") {
        test_jitter(api, dir);
        return 0;
    }
    if (count == 2 && std::wstring_view(values[1]) == L"--gaits") {
        test_gaits(api, dir);
        return 0;
    }
    if (count == 2 && std::wstring_view(values[1]) == L"--driver") {
        test_driver(api, dir);
        return 0;
    }
    if (count == 2 && std::wstring_view(values[1]) == L"--passenger") {
        test_front_seat(api, dir);
        return 0;
    }
    if (count == 3 && std::wstring_view(values[1]) == L"--ride") {
        replay_worker(api, dir, values[2], Mode::Ride);
        return 0;
    }
    if (count == 3 && std::wstring_view(values[1]) == L"--follow") {
        replay_worker(api, dir, values[2], Mode::Follow);
        return 0;
    }
    if (count == 3 && std::wstring_view(values[1]) == L"--skew") {
        replay_worker(api, dir, values[2], Mode::Follow, true);
        return 0;
    }
    if (count == 3 && std::wstring_view(values[1]) == L"--gaits") {
        replay_worker(api, dir, values[2], Mode::Gaits);
        return 0;
    }
    if (count == 2) {
        replay_worker(api, dir, values[1]);
        return 0;
    }
    CHECK(count == 1);
    auto missing_build = api;
    missing_build.game_build = nullptr;
    CHECK(shvi_plugin_load(&missing_build) == SHVI_E_UNSUPPORTED);
    CHECK(registrations == 0);
    test_delayed_build(api, dir / "delayed");
    test_wrong_build(api, dir / "wrong", false);
    test_wrong_build(api, dir / "wrong-delayed", true);
    test_replica_lifecycle(api, dir / "replicas");
    test_borrowed_owner(dir / "borrowed-owner");
    test_deferred_refusals(dir / "deferred-refusals");
    test_wrapper_wait(dir / "wrapper-wait");
    test_task_retry_limit(dir / "task-retry-limit");
    test_title_failure_backoff(dir / "task-failure");
    test_unsettled_task_backoff(dir / "task-timeout");
    test_slot_reuse(dir / "slot-reuse");
    CHECK(pins == unpins && std::none_of(active_pins.begin(), active_pins.end(), [](bool pin) { return pin; }));
    std::cout << "ABI load, known, delayed and wrong build gates, and status change limits passed\n";
    std::cout << "Two simultaneous replicas, leave, pose timeout, off with late task, and local-player guard passed\n";
    std::cout << "Borrowed and ambient owner mismatch, cold-model completion, and pin release retry passed\n";
    std::cout << "Long spawn deferrals, two-peer fairness, status reasons, and five accepted tasks per generation passed\n";
    std::cout << "Terminal title failures, ten-second timeout, per-peer backoff, and balanced pin release passed\n";
}
