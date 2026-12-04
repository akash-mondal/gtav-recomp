// gtav - keyboard and mouse like GTA V on PC (issue #2).
//
// The SDK's keyboard/mouse driver (mnk_pc_layout) maps every PC key to the pad button of the same
// game action, per context: on foot, car/motorbike/boat, bicycle, aircraft, submarine, parachute,
// pause menu. This file tells it the context and carries out the PC actions the console pad has no
// button for: the mouse wheel and 1-9 select weapons (PC: SELECT_NEXT/PREV_WEAPON and
// SELECT_WEAPON_<category>).
//
// Both run inside the game's own script thread: PLAYER_PED_ID's handler (scripts call it many times
// a frame) is hooked, and from there, at most every 30 ms, the game's own script command handlers
// are called with the player ped (IS_PED_IN_ANY_VEHICLE, ..., SET_CURRENT_PED_WEAPON): exactly the
// game's answers, on the thread that owns the data. Native hashes are joaat of the command names
// (old-gen); handlers from the registration calls to sub_835253D0.

#include "pc_controls.h"
#ifdef __APPLE__
#include <unordered_map>
#include <TargetConditionals.h>
#endif
#include <cmath>
#include "bug_report.h"

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "native/safe_read.h"
#include "native/touch_controls.h"
#ifdef _WIN32
#include <windows.h>
#endif

#include <array>
#include <sstream>
#include <cstdlib>
#include <map>
#include <bit>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <thread>
#include <filesystem>
#include <fstream>
#include "native/paths.h"
#include "native/renderer.h"

REX_EXTERN(__imp__sub_82CE9CA8);  // PLAYER_PED_ID
REX_EXTERN(sub_82C728A8);         // LOAD_STREAM(name, soundset)
REX_EXTERN(sub_82C67E80);         // PLAY_STREAM_FRONTEND()
REX_EXTERN(sub_82C67E90);         // STOP_STREAM()
REX_EXTERN(sub_82D0BF30);         // IS_PED_IN_ANY_VEHICLE(ped, include_entering)
REX_EXTERN(sub_82D0C8E0);         // IS_PED_IN_ANY_PLANE(ped)
REX_EXTERN(sub_82D0C8A0);         // IS_PED_IN_ANY_HELI(ped)
REX_EXTERN(sub_82D0C820);         // IS_PED_IN_ANY_BOAT(ped)
REX_EXTERN(sub_82D0C860);         // IS_PED_IN_ANY_SUB(ped)
REX_EXTERN(sub_82D0C7A0);         // IS_PED_ON_ANY_BIKE(ped)
REX_EXTERN(sub_82D0C510);         // GET_VEHICLE_PED_IS_IN(ped, last)
REX_EXTERN(sub_82CB2690);         // GET_ENTITY_MODEL(entity)
REX_EXTERN(sub_82D32000);         // IS_THIS_MODEL_A_BICYCLE(model)
REX_EXTERN(sub_82D0CD48);         // GET_PED_PARACHUTE_STATE(ped)
REX_EXTERN(sub_82C835F0);         // IS_PAUSE_MENU_ACTIVE()
REX_EXTERN(sub_82D57A40);         // GET_SELECTED_PED_WEAPON(ped)
REX_EXTERN(sub_82D5C080);         // HAS_PED_GOT_WEAPON(ped, hash, 0)
REX_EXTERN(sub_82D5BFD0);         // SET_CURRENT_PED_WEAPON(ped, hash, equip_now)
REX_EXTERN(sub_82D5C0C8);         // GIVE_WEAPON_TO_PED(ped, hash, ammo, hidden, equip_now)
REX_EXTERN(sub_82D574F8);         // GET_AMMO_IN_PED_WEAPON(ped, hash)
REX_EXTERN(sub_82C9C078);         // SET_ENTITY_HEALTH(entity, health)
REX_EXTERN(sub_82C9ADD8);         // GET_ENTITY_COORDS(entity, alive) -> vector3
REX_EXTERN(sub_82D5F218);         // GET_CLOSEST_VEHICLE(x, y, z, radius, model, flags)
REX_EXTERN(sub_82D0C3D8);         // SET_PED_INTO_VEHICLE(ped, vehicle, seat)
REX_EXTERN(sub_82C9AF18);         // GET_ENTITY_HEADING(entity) -> float
REX_EXTERN(sub_82C87678);         // GET_GAME_TIMER() -> ms
REX_EXTERN(sub_82C87690);         // GET_FRAME_TIME() -> float s
REX_EXTERN(sub_83525A90);         // TIMESTEP() -> float s
REX_EXTERN(sub_82C9C000);         // SET_ENTITY_COORDS_NO_OFFSET(entity, x, y, z, 0, 0, 0)
REX_EXTERN(sub_82CA4DB8);         // CLEAR_AREA(x, y, z, radius, 1, 0, 0, 0)
REX_EXTERN(sub_82D5CBC8);         // CREATE_VEHICLE(model, x, y, z, heading, 1, 1)
REX_EXTERN(sub_82D4E168);         // SET_VEHICLE_ON_GROUND_PROPERLY(vehicle)
REX_EXTERN(sub_82D28BB8);         // REQUEST_SCRIPT(name)
REX_EXTERN(sub_82D28BD8);         // HAS_SCRIPT_LOADED(name)
REX_EXTERN(sub_82D28BC8);         // SET_SCRIPT_AS_NO_LONGER_NEEDED(name)
REX_EXTERN(sub_82D1FEC8);         // GET_NUMBER_OF_THREADS_RUNNING_THE_SCRIPT_WITH_THIS_HASH(hash)
REX_EXTERN(sub_82CF0CC0);         // REQUEST_MODEL(hash)
REX_EXTERN(sub_82CF0A90);         // HAS_MODEL_LOADED(hash)
REX_EXTERN(sub_82CE8710);         // SET_PLAYER_MODEL(player, hash)
REX_EXTERN(sub_82CE9A20);         // PLAYER_ID()
REX_EXTERN(sub_82CF0AE0);         // SET_MODEL_AS_NO_LONGER_NEEDED(hash)
REX_EXTERN(sub_83527850);         // START_NEW_SCRIPT(name, stack size) (registered via sub_83524A28)

REXCVAR_DEFINE_BOOL(gtav_trace_cutscene_audio, false, "GTAV",
                    "Diagnostic: log the cutscene audio entity (0x83A320F8) state, its two stream slots and "
                    "their positions whenever they change (cutscene_audio_fix.cpp)");
REXCVAR_DEFINE_DOUBLE(gtav_lod_scale, 1.0, "GTAV",
                      "Level-of-detail distance scale: detailed models and props kept this many times further "
                      "out (1: the Xbox's)");
REXCVAR_DEFINE_DOUBLE(gtav_shadow_cascade_scale, 1.0, "GTAV",
                      "Sun shadow cascades: their reach around the player scaled (1: the Xbox's)");
REXCVAR_DEFINE_DOUBLE(gtav_shadow_split_weight, -1.0, "GTAV",
                      "Sun shadow cascades: how their distances are spread, 0 even .. 1 bunched near the camera "
                      "(-1: the game's)");
REXCVAR_DEFINE_BOOL(gtav_debug_commands, false, "GTAV",
                    "Test hook: <exe>/logs/native_cmd is run on the script thread once per second "
                    "('kill' = SET_ENTITY_HEALTH(player, 0)) and deleted");

namespace {
bool g_drivelog = false;  // "drivelog" debug command
// "look <dx> <dy>": that much mouse look, spread over the next 30 checks (~1 s), for camera
// angles in scripted runs (a hidden window gets no mouse).
float g_look[2] = {};
int g_look_steps = 0;
// "key <hex virtual key> [checks]": that key held for ~0.1 s, or that many ~30 ms checks (e.g.
// "key 50": P, the pause menu; "key 57 600": W, driving forward for ~18 s).
uint16_t g_key = 0;
int g_key_steps = 0;
// "drivetest": 1 = teleported to the airport tarmac, waiting for the map + model; 2 = in the car.
int g_drivetest = 0;
std::chrono::steady_clock::time_point g_drivetest_at{};
bool g_drive_here = false;
float g_drive_pos[4] = {};  // x, y, z, heading of the car
// "sky": the player (or the vehicle they are in) held still high above the map (horizon checks).
uint32_t g_sky_entity = 0;
float g_sky_pos[3] = {}, g_sky_return[3] = {};
// "skymove <vx> <vy>": the held position moves at this many metres a second (a streaming benchmark:
// the city passing under the player as on a fast drive).
float g_sky_velocity[2] = {};
std::chrono::steady_clock::time_point g_sky_moved{};
constexpr float kDriveX = -1336.0f, kDriveY = -3044.0f, kDriveZ = 13.9f, kDriveHeading = 150.0f;

using rex::input::mnk::InputContext;

constexpr uint32_t Joaat(std::string_view s) {
  uint32_t h = 0;
  for (char c : s) {
    h += uint8_t(c >= 'A' && c <= 'Z' ? c + 32 : c);
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3;
  h ^= h >> 11;
  h += h << 15;
  return h;
}

uint32_t Load32(uint8_t* base, uint32_t a) {
  const uint8_t* p = base + a;
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
void Store32(uint8_t* base, uint32_t a, uint32_t v) {
  uint8_t* p = base + a;
  p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v);
}

// Calls a script command handler as the script VM does: r3 = {result*, argc, args*}, 4-byte
// arguments. Scratch space below the stack pointer, with the stack pointer moved past it.
using Handler = void (*)(PPCContext&, uint8_t*);
uint32_t Call(PPCContext& ctx, uint8_t* base, Handler fn, std::initializer_list<uint32_t> args) {
  const PPCContext saved = ctx;
  const uint32_t sp = (ctx.r1.u32 - 512) & ~15u;
  const uint32_t call = sp + 256, argv = sp + 288, result = sp + 352;
  Store32(base, call + 0, result);
  Store32(base, call + 4, uint32_t(args.size()));
  Store32(base, call + 8, argv);
  uint32_t i = 0;
  for (uint32_t a : args) Store32(base, argv + 4 * i++, a);
  Store32(base, result, 0);
  ctx.r1.u32 = sp;
  ctx.r3.u64 = call;
  fn(ctx, base);
  const uint32_t r = Load32(base, result);
  ctx = saved;
  return r;
}

// As Call, for commands that return a vector: its three floats (raw bits) into out.
void CallVector(PPCContext& ctx, uint8_t* base, Handler fn, std::initializer_list<uint32_t> args, uint32_t out[3]) {
  const PPCContext saved = ctx;
  const uint32_t sp = (ctx.r1.u32 - 512) & ~15u;
  const uint32_t call = sp + 256, argv = sp + 288, result = sp + 352;
  Store32(base, call + 0, result);
  Store32(base, call + 4, uint32_t(args.size()));
  Store32(base, call + 8, argv);
  uint32_t i = 0;
  for (uint32_t a : args) Store32(base, argv + 4 * i++, a);
  ctx.r1.u32 = sp;
  ctx.r3.u64 = call;
  fn(ctx, base);
  for (int k = 0; k < 3; ++k) out[k] = Load32(base, result + 4 * k);
  ctx = saved;
}

// A handler gtav_game doesn't export, by guest address: from the recompiled code's function
// table (after the image, 8 bytes per 4-byte instruction, as REX_LOOKUP_FUNC in gtav_pch.h).
Handler At(uint8_t* base, uint32_t address) {
  constexpr uint64_t kTable = 0x82000000ull + 0x1F50000ull, kCodeBase = 0x82210000ull;
  return *reinterpret_cast<Handler*>(base + kTable + (address - kCodeBase) * 2);
}
constexpr uint32_t kSetEntityVelocity = 0x82C9C2A0;    // SET_ENTITY_VELOCITY(entity, x, y, z)
constexpr uint32_t kSetEntityHasGravity = 0x82C9C2B0;  // SET_ENTITY_HAS_GRAVITY(entity, on)
constexpr uint32_t kSetEntityInvincible = 0x82C9C088;  // SET_ENTITY_INVINCIBLE(entity, on)
constexpr uint32_t kSetPedCanRagdoll = 0x82D0F398;     // SET_PED_CAN_RAGDOLL(ped, on)
constexpr uint32_t kSetClockTime = 0x82C77D10;         // SET_CLOCK_TIME(hour, minute, second)
constexpr uint32_t kPauseClock = 0x82C77D60;           // PAUSE_CLOCK(on)
// SET_WEATHER_TYPE_NOW_PERSIST(name): from the script command table (old-gen hash joaat of the
// lower-case name, 0xC869FE97).
constexpr uint32_t kSetWeatherTypeNowPersist = 0x82C871C0;
constexpr uint32_t kSetVehicleLights = 0x82D4F0F8;   // SET_VEHICLE_LIGHTS(vehicle, 0 normal 1 off 2 on)
constexpr uint32_t kTaskLeaveVehicle = 0x82D3CBB0;   // TASK_LEAVE_VEHICLE(ped, vehicle, flags)

// A script command by name, from the native table: nodes of [next][7 handlers][count][7 hashes],
// old-gen hash = joaat of the lower-case name. 0 when not found. Searched once per name.
uint32_t NativeByName(uint8_t* base, std::string_view name) {
  static std::unordered_map<uint32_t, uint32_t> cache;
  const uint32_t want = Joaat(name);
  if (const auto it = cache.find(want); it != cache.end()) return it->second;
  uint32_t found = 0;
  std::vector<uint8_t> chunk(1u << 20);
  for (uint64_t a = 0x40000000; a < 0x100000000ull && !found; a += chunk.size()) {
    if (a >= 0x80000000ull && a < 0x82000000ull) continue;
    if (!gtav::native::SafeReadMemory(chunk.data(), base + a, chunk.size())) continue;
    for (size_t o = 0; o + 4 <= chunk.size() && !found; o += 4) {
      const uint32_t v = uint32_t(chunk[o]) << 24 | uint32_t(chunk[o + 1]) << 16 | uint32_t(chunk[o + 2]) << 8 | chunk[o + 3];
      if (v != want) continue;
      const uint32_t at = uint32_t(a + o);
      for (uint32_t i = 0; i < 7 && !found; i++) {
        const uint32_t node = at - 0x24 - 4 * i, count = Load32(base, node + 0x20);
        const uint32_t handler = Load32(base, node + 4 + 4 * i);
        if (i < count && count <= 7 && handler >= 0x82210000 && handler < 0x83F50000) found = handler;
      }
    }
  }
  cache[want] = found;
  return found;
}

// A script name for the next Call: written into the same scratch area, past Call's own use.
uint32_t ScratchString(PPCContext& ctx, uint8_t* base, const std::string& text) {
  const uint32_t sp = (ctx.r1.u32 - 512) & ~15u;
  const uint32_t at = sp + 400;
  const size_t n = std::min<size_t>(text.size(), 100);
  std::memcpy(base + at, text.data(), n);
  base[at + n] = 0;
  return at;
}

std::string g_pending_stream;  // debug command "stream <name>": LOAD_STREAM until it loads, play 3 s
std::string g_chain_next;  // "streamchain A B": play A to its end (no STOP_STREAM), then LOAD_STREAM B as family3 does
std::string g_pending_model;  // debug command "model <name>": becomes the player model once loaded
std::string g_pending_mission;  // debug command "mission <script>": started once loaded
int g_mission_tries = 0;

// PC weapon categories (keys 1-9) in wheel order; the mouse wheel steps through them in this order.
// Hashes the game does not know just fail HAS_PED_GOT_WEAPON.
#define W(name) Joaat("WEAPON_" name)
constexpr uint32_t kUnarmed[] = {W("UNARMED")};
constexpr uint32_t kMelee[] = {W("KNIFE"),    W("NIGHTSTICK"), W("HAMMER"),  W("BAT"),        W("CROWBAR"),
                               W("GOLFCLUB"), W("BOTTLE"),     W("DAGGER"),  W("HATCHET"),    W("KNUCKLE"),
                               W("MACHETE"),  W("FLASHLIGHT"), W("SWITCHBLADE"), W("POOLCUE"), W("WRENCH"),
                               W("BATTLEAXE")};
constexpr uint32_t kShotgun[] = {W("PUMPSHOTGUN"), W("SAWNOFFSHOTGUN"), W("BULLPUPSHOTGUN"), W("ASSAULTSHOTGUN"),
                                 W("MUSKET"),      W("HEAVYSHOTGUN"),   W("DBSHOTGUN"),      W("AUTOSHOTGUN")};
constexpr uint32_t kHeavy[] = {W("GRENADELAUNCHER"), W("RPG"),         W("MINIGUN"),         W("FIREWORK"),
                               W("RAILGUN"),         W("HOMINGLAUNCHER"), W("GRENADELAUNCHER_SMOKE"),
                               W("COMPACTLAUNCHER")};
constexpr uint32_t kThrown[] = {W("GRENADE"),  W("STICKYBOMB"), W("SMOKEGRENADE"), W("BZGAS"),     W("MOLOTOV"),
                                W("FIREEXTINGUISHER"), W("PETROLCAN"), W("BALL"), W("FLARE"),     W("PROXMINE"),
                                W("SNOWBALL"), W("PIPEBOMB")};
constexpr uint32_t kPistol[] = {W("PISTOL"),      W("COMBATPISTOL"), W("APPISTOL"),       W("PISTOL50"),
                                W("SNSPISTOL"),   W("HEAVYPISTOL"),  W("VINTAGEPISTOL"),  W("MARKSMANPISTOL"),
                                W("REVOLVER"),    W("STUNGUN"),      W("FLAREGUN")};
constexpr uint32_t kSmg[] = {W("MICROSMG"), W("SMG"),     W("ASSAULTSMG"), W("COMBATPDW"), W("MACHINEPISTOL"),
                             W("MINISMG"),  W("MG"),      W("COMBATMG"),   W("GUSENBERG")};
constexpr uint32_t kRifle[] = {W("ASSAULTRIFLE"),   W("CARBINERIFLE"), W("ADVANCEDRIFLE"),
                               W("SPECIALCARBINE"), W("BULLPUPRIFLE"), W("COMPACTRIFLE")};
constexpr uint32_t kSniper[] = {W("SNIPERRIFLE"), W("HEAVYSNIPER"), W("MARKSMANRIFLE"), W("REMOTESNIPER")};
#undef W

struct Category {
  const uint32_t* weapons;
  size_t count;
};
// Index = PC key 1..9.
constexpr Category kCategories[10] = {
    {nullptr, 0},
    {kUnarmed, std::size(kUnarmed)}, {kMelee, std::size(kMelee)},   {kShotgun, std::size(kShotgun)},
    {kHeavy, std::size(kHeavy)},     {kThrown, std::size(kThrown)}, {kPistol, std::size(kPistol)},
    {kSmg, std::size(kSmg)},         {kRifle, std::size(kRifle)},   {kSniper, std::size(kSniper)},
};

std::atomic<bool> g_busy{false};
std::chrono::steady_clock::time_point g_next_check{};
InputContext g_context = InputContext::kOnFoot;

InputContext Classify(PPCContext& ctx, uint8_t* base, uint32_t ped) {
  if (Call(ctx, base, sub_82D0BF30, {ped, 0}) & 0xFF) {
    if (Call(ctx, base, sub_82D0C8E0, {ped}) & 0xFF) return InputContext::kAircraft;
    if (Call(ctx, base, sub_82D0C8A0, {ped}) & 0xFF) return InputContext::kAircraft;
    if (Call(ctx, base, sub_82D0C860, {ped}) & 0xFF) return InputContext::kSub;
    if (Call(ctx, base, sub_82D0C820, {ped}) & 0xFF) return InputContext::kBoat;
    if (Call(ctx, base, sub_82D0C7A0, {ped}) & 0xFF) {
      const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0});
      const uint32_t model = vehicle ? Call(ctx, base, sub_82CB2690, {vehicle}) : 0;
      return model && (Call(ctx, base, sub_82D32000, {model}) & 0xFF) ? InputContext::kBicycle
                                                                      : InputContext::kBike;
    }
    return InputContext::kCar;
  }
  // GET_PED_PARACHUTE_STATE: -1 none, 0 free fall, 1 deploying, 2 gliding, 3 landing.
  const int32_t para = int32_t(Call(ctx, base, sub_82D0CD48, {ped}));
  if (para >= 0 && para <= 2) return InputContext::kParachute;
  return InputContext::kOnFoot;
}

bool Has(PPCContext& ctx, uint8_t* base, uint32_t ped, uint32_t hash) {
  return hash == Joaat("WEAPON_UNARMED") || (Call(ctx, base, sub_82D5C080, {ped, hash, 0}) & 0xFF);
}

// PC: a category key selects that category's weapon, again the next one in it; the wheel steps
// through every weapon the player has, in wheel order.
void Select(PPCContext& ctx, uint8_t* base, uint32_t ped, int request) {
  const uint32_t current = Call(ctx, base, sub_82D57A40, {ped});
  uint32_t pick = 0;
  if (request >= 1 && request <= 9) {
    const Category& c = kCategories[request];
    size_t at = c.count;
    for (size_t i = 0; i < c.count; ++i)
      if (c.weapons[i] == current) at = i;
    for (size_t step = 1; step <= c.count && !pick; ++step) {
      const uint32_t w = c.weapons[(at == c.count ? step - 1 : at + step) % c.count];
      if (Has(ctx, base, ped, w)) pick = w;
    }
  } else {
    std::array<uint32_t, 96> owned{};
    size_t n = 0, at = 0;
    for (int k = 1; k <= 9; ++k)
      for (size_t i = 0; i < kCategories[k].count && n < owned.size(); ++i) {
        const uint32_t w = kCategories[k].weapons[i];
        if (w == current) at = n;
        if (w == current || Has(ctx, base, ped, w)) owned[n++] = w;
      }
    if (n > 1) pick = owned[(at + (request == rex::input::mnk::kWeaponNext ? 1 : n - 1)) % n];
  }
  if (pick && pick != current) Call(ctx, base, sub_82D5BFD0, {ped, pick, 0});
}

}  // namespace

// Draw distances (live): the level-of-detail scale and the sun's shadow cascades, applied every frame
// from the frame limiter's hook (the LOD override lasts a frame; scripts and cutscenes reset the
// cascades).
void ApplyDrawDistances(PPCContext& ctx, uint8_t* base) {
  const auto F = [](double v) { return std::bit_cast<uint32_t>(float(v)); };
  if (const double lod = REXCVAR_GET(gtav_lod_scale); lod != 1.0 && lod > 0.0) {
    static const uint32_t fn = NativeByName(base, "override_lodscale_this_frame");
    if (fn) Call(ctx, base, At(base, fn), {F(lod)});
  }
  if (const double bounds = REXCVAR_GET(gtav_shadow_cascade_scale); bounds != 1.0 && bounds > 0.0) {
    static const uint32_t fn = NativeByName(base, "cascade_shadows_set_cascade_bounds_scale");
    if (fn) Call(ctx, base, At(base, fn), {F(bounds)});
  }
  if (const double weight = REXCVAR_GET(gtav_shadow_split_weight); weight >= 0.0) {
    static const uint32_t fn = NativeByName(base, "cascade_shadows_set_split_z_exp_weight");
    if (fn) Call(ctx, base, At(base, fn), {F(weight)});
  }
}

REX_HOOK_RAW(sub_82CE9CA8) {
  const uint32_t call = ctx.r3.u32;
  __imp__sub_82CE9CA8(ctx, base);
  const auto now = std::chrono::steady_clock::now();
  int request = rex::input::mnk::TakeWeaponRequest();
  if (!request && now < g_next_check) return;
  if (g_busy.exchange(true)) return;
  g_next_check = now + std::chrono::milliseconds(30);
  const uint32_t ped = Load32(base, Load32(base, call));
  static bool logged = false;
  if (!logged) {
    logged = true;
    REXLOG_INFO("[controls] PC keyboard/mouse layout active (player ped {:08X})", ped);
  }
  if (ped) {
    const InputContext context = Classify(ctx, base, ped);
    if (context != g_context) {
      g_context = context;
      rex::input::mnk::SetInputContext(context);
      static const char* kNames[] = {"on foot", "car", "motorbike", "bicycle", "aircraft",
                                     "boat",    "submarine", "parachute", "pause menu"};
      REXLOG_INFO("[controls] {} layout", kNames[int(context)]);
    }
    if (g_key_steps > 0 && --g_key_steps == 0) rex::input::mnk::InjectKey(g_key, false);
    if (g_look_steps > 0) {
      g_look_steps--;
      rex::input::mnk::InjectMouseMotion(g_look[0], g_look[1]);
    }
    // The player's position for the renderer's captures and track log, twice a second.
    static auto next_pose = now;
    if (now >= next_pose) {
      next_pose = now + std::chrono::milliseconds(500);
      uint32_t xyz[3];
      CallVector(ctx, base, sub_82C9ADD8, {ped, 1}, xyz);
      const float heading = std::bit_cast<float>(Call(ctx, base, sub_82C9AF18, {ped}));
      gtav::native::SetPlayerPose(std::bit_cast<float>(xyz[0]), std::bit_cast<float>(xyz[1]),
                                  std::bit_cast<float>(xyz[2]), heading, int(context));
    }
    if (REXCVAR_GET(gtav_debug_commands)) {
      static auto next = now;
      if (now >= next) {
        next = now + std::chrono::seconds(1);
        const auto path = gtav::native::ExeDir() / "logs" / "native_cmd";
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
          std::string cmd, arg, rest;
          {
            std::ifstream in(path);
            in >> cmd >> arg;
            std::getline(in, rest);
            if (!rest.empty()) std::ofstream(path.string() + ".args") << rest;
          }
          std::filesystem::remove(path, ec);
          if (cmd == "mission") {
            g_pending_mission = arg;
            g_mission_tries = 0;
          }
          if (cmd == "stream") g_pending_stream = arg;  // e.g. FAMILY3_DECK_PULL_01_MASTER
          if (cmd == "streamchain") {
            g_pending_stream = arg;
            std::istringstream r(rest);
            r >> g_chain_next;
          }
          if (cmd == "model") g_pending_model = arg;  // e.g. player_zero (Michael), player_one, player_two
          if (cmd == "report") gtav::bug_report::Create("debug command");
          if (cmd == "thread") {  // "thread <id>": the scrThread object's first 64 words
            const uint32_t table = Load32(base, 0x83DDD928), count = Load32(base, 0x83DDD928 + 4) >> 16;
            for (uint32_t i = 0; i < count && i < 512; ++i) {
              const uint32_t t = Load32(base, table + 4 * i);
              if (!t || Load32(base, t + 4) != uint32_t(std::atoi(arg.c_str()))) continue;
              std::string words;
              for (uint32_t o = 0; o < 256; o += 4) words += fmt::format(" {:08X}", Load32(base, t + o));
              REXLOG_INFO("[controls] debug thread {} at {:08X}:{}", arg, t, words);
            }
          }
          if (cmd == "scripts") {  // every script thread: id, program hash, state, ip (stuck-script checks)
            const uint32_t table = Load32(base, 0x83DDD928), count = Load32(base, 0x83DDD928 + 4) >> 16;
            std::string line;
            for (uint32_t i = 0; i < count && i < 512; ++i) {
              const uint32_t t = Load32(base, table + 4 * i);
              if (!t || !Load32(base, t + 4)) continue;
              std::string name;  // the thread's script name (+0x68)
              for (uint32_t o = 0; o < 63 && base[t + 0x68 + o]; ++o) name += char(base[t + 0x68 + o]);
              line += fmt::format(" {}:{}/{}/{:X}", Load32(base, t + 4), name, Load32(base, t + 12), Load32(base, t + 16));
            }
            REXLOG_INFO("[controls] debug scripts (id:name/state/ip):{}", line);
          }
          if (cmd == "find") {  // "find <hex>": guest addresses holding that big-endian word
            const uint32_t want = uint32_t(std::strtoul(arg.c_str(), nullptr, 16));
            std::vector<uint8_t> chunk(1u << 20);
            std::string hits;
            int found = 0;
            for (uint64_t a = 0x40000000; a < 0x100000000ull && found < 64; a += chunk.size()) {
              if (a >= 0x80000000ull && a < 0x82000000ull) continue;
              if (!gtav::native::SafeReadMemory(chunk.data(), base + a, chunk.size())) continue;
              for (size_t o = 0; o + 4 <= chunk.size() && found < 64; o += 4) {
                const uint32_t v = uint32_t(chunk[o]) << 24 | uint32_t(chunk[o + 1]) << 16 |
                                   uint32_t(chunk[o + 2]) << 8 | chunk[o + 3];
                if (v == want) hits += fmt::format(" {:08X}", uint32_t(a + o)), found++;
              }
            }
            REXLOG_INFO("[controls] debug find {}: {}", arg, hits);
          }
          if (cmd == "words") {  // "words <hex address>": 64 words there
            const uint32_t at = uint32_t(std::strtoul(arg.c_str(), nullptr, 16));
            std::string words;
            for (uint32_t o = 0; o < 256; o += 4) words += fmt::format(" {:08X}", Load32(base, at + o));
            REXLOG_INFO("[controls] debug words {}:{}", arg, words);
          }
          if (cmd == "dumpscript") {  // "dumpscript <program>": its code, natives, statics, strings
            uint32_t prog = 0;  // by name: the scrProgram whose hash (+56) matches, vtable 820C98C0
            {
              const uint32_t want = Joaat(arg);
              std::vector<uint8_t> chunk(1u << 20);
              for (uint64_t a = 0xC0000000ull; a < 0x100000000ull && !prog; a += chunk.size()) {
                if (!gtav::native::SafeReadMemory(chunk.data(), base + a, chunk.size())) continue;
                for (size_t o = 56; o + 4 <= chunk.size(); o += 4) {
                  const uint32_t v = uint32_t(chunk[o]) << 24 | uint32_t(chunk[o + 1]) << 16 |
                                     uint32_t(chunk[o + 2]) << 8 | chunk[o + 3];
                  if (v == want && Load32(base, uint32_t(a + o - 56)) == 0x820C98C0) {
                    prog = uint32_t(a + o - 56);
                    break;
                  }
                }
              }
            }
            if (!prog) REXLOG_INFO("[controls] debug dumpscript {}: program not found", arg);
            if (prog) {
            const uint32_t code_pages = Load32(base, prog + 8), code_len = Load32(base, prog + 16);
            const uint32_t statics_count = Load32(base, prog + 24), natives_count = Load32(base, prog + 32);
            const uint32_t statics = Load32(base, prog + 36), natives = Load32(base, prog + 44);
            const uint32_t string_pages = Load32(base, prog + 68), strings_len = Load32(base, prog + 72);
            const auto out_path = gtav::native::ExeDir() / "logs" / fmt::format("script_{:08X}.bin", Load32(base, prog + 56));
            std::ofstream out(out_path, std::ios::binary);
            auto put = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
            put(code_len), put(natives_count), put(statics_count), put(strings_len);
            for (uint32_t off = 0; off < code_len; off += 0x4000) {
              const uint32_t page = Load32(base, code_pages + 4 * (off / 0x4000));
              out.write(reinterpret_cast<const char*>(base + page), std::min<uint32_t>(0x4000, code_len - off));
            }
            for (uint32_t i = 0; i < natives_count; ++i) put(Load32(base, natives + 4 * i));
            for (uint32_t i = 0; i < statics_count; ++i) put(Load32(base, statics + 4 * i));
            for (uint32_t off = 0; off < strings_len; off += 0x4000) {
              const uint32_t page = Load32(base, string_pages + 4 * (off / 0x4000));
              out.write(reinterpret_cast<const char*>(base + page), std::min<uint32_t>(0x4000, strings_len - off));
            }
            REXLOG_INFO("[controls] debug dumpscript {:08X}: code {} natives {} statics {} strings {} -> {}", prog,
                        code_len, natives_count, statics_count, strings_len, out_path.string());
            }
          }
          if (cmd == "static") {  // "static <thread id> <index> [value]": a script static (stack base)
            std::string rest;
            {
              std::ifstream in(path.string() + ".args");
              std::getline(in, rest);
            }
            std::istringstream args(arg + " " + rest);
            uint32_t tid = 0, index = 0;
            std::string value;
            args >> tid >> index >> value;
            const uint32_t table = Load32(base, 0x83DDD928), count = Load32(base, 0x83DDD928 + 4) >> 16;
            for (uint32_t i = 0; i < count && i < 512; ++i) {
              const uint32_t t = Load32(base, table + 4 * i);
              if (!t || Load32(base, t + 4) != tid) continue;
              const uint32_t at = Load32(base, t + 84) + 4 * index;
              if (!value.empty()) Store32(base, at, uint32_t(std::stoll(value)));
              REXLOG_INFO("[controls] debug static {}[{}] = {}", tid, index, int32_t(Load32(base, at)));
            }
          }
          if (cmd == "stacks") {  // the script stack pool (sub_83525480): size -> free/total
            const uint32_t table = Load32(base, 0x83DDDB38);
            const uint32_t count = Load32(base, 0x83DDDB38 + 4) >> 16;
            std::map<uint32_t, std::pair<int, int>> sizes;
            for (uint32_t i = 0; i < count && i < 4096; ++i) {
              const uint32_t e = table + 12 * i;
              auto& [free_count, total] = sizes[Load32(base, e + 4)];
              total++;
              if (!Load32(base, e)) free_count++;
            }
            std::string line;
            for (auto& [size, ft] : sizes) line += fmt::format(" {}:{}/{}", size, ft.first, ft.second);
            REXLOG_INFO("[controls] debug stacks ({} entries, size:free/total):{}", count, line);
          }
          if (cmd == "threads")  // "threads family3": how many threads run that script
            REXLOG_INFO("[controls] debug threads '{}': {}", arg,
                        Call(ctx, base, sub_82D1FEC8, {Joaat(arg)}));
          REXLOG_INFO("[controls] debug command '{}'", cmd);
          if (cmd == "kill") Call(ctx, base, sub_82C9C078, {ped, 0});
          if (cmd == "weapon") {  // "weapon": give a carbine rifle (9999 rounds) and equip a gun (audio tests)
            Call(ctx, base, sub_82D5C0C8, {ped, Joaat("WEAPON_CARBINERIFLE"), 9999, 0, 1});
            uint32_t equipped = 0;
            for (const char* w : {"WEAPON_CARBINERIFLE", "WEAPON_ASSAULTRIFLE", "WEAPON_ADVANCEDRIFLE",
                                  "WEAPON_SMG", "WEAPON_MICROSMG", "WEAPON_PISTOL", "WEAPON_COMBATPISTOL"}) {
              if (!Has(ctx, base, ped, Joaat(w))) continue;
              Call(ctx, base, sub_82D5BFD0, {ped, Joaat(w), 1});
              REXLOG_INFO("[controls] debug weapon: {}", w);
              equipped = 1;
              break;
            }
            if (!equipped) REXLOG_INFO("[controls] debug weapon: player has no gun");
          }

          if (cmd == "ammo")  // carbine rifle rounds left (did scripted firing shoot?)
            REXLOG_INFO("[controls] debug ammo: {}", Call(ctx, base, sub_82D574F8, {ped, Joaat("WEAPON_CARBINERIFLE")}));
          if (cmd == "pos") {  // the player's position (respawn checks: it jumps to a hospital)
            uint32_t xyz[3];
            CallVector(ctx, base, sub_82C9ADD8, {ped, 1}, xyz);
            REXLOG_INFO("[controls] debug pos: {:.1f} {:.1f} {:.1f}", std::bit_cast<float>(xyz[0]),
                        std::bit_cast<float>(xyz[1]), std::bit_cast<float>(xyz[2]));
          }
          // "drivelog": log the player vehicle's position and heading ~30 times a second, with the
          // game timer and frame time ("[drive]" lines): frame-rate dependence of the handling (#12).
          if (cmd == "drivelog") g_drivelog = !(arg == "off");
          if (cmd == "key") {  // "key <hex vk> [checks to hold, ~30 ms each]"
            g_key = uint16_t(std::strtoul(arg.c_str(), nullptr, 16));
            g_key_steps = rest.empty() ? 4 : std::max(1, std::atoi(rest.c_str()));
            rex::input::mnk::InjectFocus(true);
            rex::input::mnk::InjectKey(g_key, true);
          }
          // "clock <hour> [minute]": time of day, then held there (sun and lighting tests).
          if (cmd == "clock") {
            const uint32_t hour = uint32_t(std::atoi(arg.c_str())), minute = uint32_t(std::atoi(rest.c_str()));
            Call(ctx, base, At(base, kSetClockTime), {hour, minute, 0});
            Call(ctx, base, At(base, kPauseClock), {1});
            REXLOG_INFO("[controls] debug clock: {:02}:{:02}", hour, minute);
          }
          if (cmd == "lights") {  // "lights": the player's vehicle's headlights forced on, then out of it
            const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0});
            if (vehicle) {
              Call(ctx, base, At(base, kSetVehicleLights), {vehicle, 2});
              Call(ctx, base, At(base, kTaskLeaveVehicle), {ped, vehicle, 0});
            }
            REXLOG_INFO("[controls] debug lights: vehicle {:08X}", vehicle);
          }
          // "native NAME args...": any script command by name; args "ped", "veh", floats (with a
          // '.') or integers. "boom [count]": explosions 6-14 m around the player (made
          // invincible), cycling types: worst-case scenes for frame pacing tests.
          if (cmd == "native") {
            const uint32_t fn = NativeByName(base, arg);
            std::vector<uint32_t> args;
            std::istringstream words(rest);
            for (std::string w; words >> w;) {
              if (w == "ped") args.push_back(ped);
              else if (w == "veh") args.push_back(Call(ctx, base, sub_82D0C510, {ped, 0}));
              else if (w.find('.') != std::string::npos) args.push_back(std::bit_cast<uint32_t>(std::strtof(w.c_str(), nullptr)));
              else args.push_back(uint32_t(std::strtol(w.c_str(), nullptr, 0)));
            }
            uint32_t r = 0;
            if (fn) {
              const Handler h = At(base, fn);
              switch (args.size()) {
                case 0: r = Call(ctx, base, h, {}); break;
                case 1: r = Call(ctx, base, h, {args[0]}); break;
                case 2: r = Call(ctx, base, h, {args[0], args[1]}); break;
                case 3: r = Call(ctx, base, h, {args[0], args[1], args[2]}); break;
                case 4: r = Call(ctx, base, h, {args[0], args[1], args[2], args[3]}); break;
                default: r = Call(ctx, base, h, {args[0], args[1], args[2], args[3], args[4], args.size() > 5 ? args[5] : 0, args.size() > 6 ? args[6] : 0, args.size() > 7 ? args[7] : 0}); break;
              }
            }
            REXLOG_INFO("[controls] debug native {} at {:08X}: {} args -> {:08X}", arg, fn, args.size(), r);
          }
          if (cmd == "boom") {
            static const uint32_t fn = NativeByName(base, "add_explosion");
            static uint32_t seed = 1;
            const int count = std::max(1, std::atoi(arg.c_str()));
            uint32_t xyz[3];
            CallVector(ctx, base, sub_82C9ADD8, {ped, 1}, xyz);
            Call(ctx, base, At(base, kSetEntityInvincible), {ped, 1});
            if (const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0}))
              Call(ctx, base, At(base, kSetEntityInvincible), {vehicle, 1});
            const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
            for (int i = 0; fn && i < count; i++) {
              seed = seed * 1664525u + 1013904223u;
              const float angle = float(seed >> 8) * (6.2831853f / 16777216.0f), dist = 6.0f + float(seed & 7);
              const uint32_t type = (seed >> 4) % 8;  // grenade .. car explosions
              Call(ctx, base, At(base, fn), {F(std::bit_cast<float>(xyz[0]) + dist * std::cos(angle)),
                                             F(std::bit_cast<float>(xyz[1]) + dist * std::sin(angle)),
                                             F(std::bit_cast<float>(xyz[2])), type, F(1.0f), 1, 0, F(0.0f)});
            }
            REXLOG_INFO("[controls] debug boom: {} at {:08X}", count, fn);
          }
          if (cmd == "weather") {  // "weather RAIN" (EXTRASUNNY CLEAR CLOUDS SMOG OVERCAST RAIN THUNDER FOGGY ...)
            Call(ctx, base, At(base, kSetWeatherTypeNowPersist), {ScratchString(ctx, base, arg)});
            REXLOG_INFO("[controls] debug weather: {}", arg);
          }
          if (cmd == "poke") {  // "poke <hex address> <hex word>": a guest word (tests)
            Store32(base, uint32_t(std::strtoul(arg.c_str(), nullptr, 16)), uint32_t(std::strtoul(rest.c_str(), nullptr, 16)));
            REXLOG_INFO("[controls] debug poke {} = {}", arg, rest);
          }
          if (cmd == "pad") {  // "pad <hex XInput buttons> [ms]": held through the touch device (0x10 Start)
            gtav::native::touch::DebugPress(uint16_t(std::strtoul(arg.c_str(), nullptr, 16)),
                                            rest.empty() ? 200 : std::atoi(rest.c_str()));
            REXLOG_INFO("[controls] debug pad {}", arg);
          }
          if (cmd == "look") {
            g_look[0] = std::strtof(arg.c_str(), nullptr) / 30.0f;
            g_look[1] = std::strtof(rest.c_str(), nullptr) / 30.0f;
            g_look_steps = 30;
            rex::input::mnk::InjectFocus(true);
          }
          // "drivetest": the same car (a Blista), place and heading every run: teleport to the
          // airport tarmac, then (below) spawn it once the map and model are in, and log.
          if (cmd == "drivetest") {
            const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
            g_drive_here = arg == "here";  // "drivetest here": at the player's spot (city traffic)
            if (g_drive_here) {
              uint32_t xyz[3];
              CallVector(ctx, base, sub_82C9ADD8, {ped, 1}, xyz);
              g_drive_pos[0] = std::bit_cast<float>(xyz[0]);
              g_drive_pos[1] = std::bit_cast<float>(xyz[1]);
              g_drive_pos[2] = std::bit_cast<float>(xyz[2]);
              g_drive_pos[3] = std::bit_cast<float>(Call(ctx, base, sub_82C9AF18, {ped}));
            } else {
              g_drive_pos[0] = kDriveX, g_drive_pos[1] = kDriveY, g_drive_pos[2] = kDriveZ, g_drive_pos[3] = kDriveHeading;
              Call(ctx, base, sub_82C9C000, {ped, F(kDriveX), F(kDriveY + 20.0f), F(kDriveZ), 0, 0, 0});
            }
            Call(ctx, base, sub_82CF0CC0, {Joaat("BLISTA")});
            g_drivetest = 1;
            g_drivetest_at = now + std::chrono::seconds(8);
            REXLOG_INFO("[controls] drivetest: teleported, loading");
          }
          // "sky [height]": the player, or the vehicle they are in, held that high (default 750)
          // above where they are, gravity off and invincible. "sky off": back down where they were.
          if (cmd == "sky") {
            const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
            const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0});
            const uint32_t entity = g_sky_entity ? g_sky_entity : vehicle ? vehicle : ped;
            bool continue_sky = true;
            if (arg == "off") {
              if (g_sky_entity) {
                Call(ctx, base, At(base, kSetEntityHasGravity), {entity, 1});
                Call(ctx, base, sub_82C9C000, {entity, F(g_sky_return[0]), F(g_sky_return[1]), F(g_sky_return[2]), 0, 0, 0});
                Call(ctx, base, At(base, kSetEntityInvincible), {entity, 0});
                if (entity == ped) Call(ctx, base, At(base, kSetPedCanRagdoll), {ped, 1});
              }
              g_sky_entity = 0;
            } else {
              uint32_t xyz[3];
              CallVector(ctx, base, sub_82C9ADD8, {entity, 1}, xyz);
              if (!g_sky_entity && !xyz[0] && !xyz[1]) {  // still loading: no position yet (0, 0)
                REXLOG_INFO("[controls] debug sky: the player has no position yet");
                continue_sky = false;
              }
              if (continue_sky && !g_sky_entity)
                for (int k = 0; k < 3; ++k) g_sky_return[k] = std::bit_cast<float>(xyz[k]);
              if (continue_sky) {
                g_sky_pos[0] = g_sky_return[0], g_sky_pos[1] = g_sky_return[1];
                g_sky_pos[2] = arg.empty() ? 750.0f : std::strtof(arg.c_str(), nullptr);
                Call(ctx, base, At(base, kSetEntityInvincible), {entity, 1});
                Call(ctx, base, At(base, kSetEntityHasGravity), {entity, 0});
                if (entity == ped) Call(ctx, base, At(base, kSetPedCanRagdoll), {ped, 0});
                g_sky_entity = entity;
              }
            }
            REXLOG_INFO("[controls] debug sky: entity {:08X} at {:.1f} {:.1f} {:.1f}", g_sky_entity, g_sky_pos[0],
                        g_sky_pos[1], g_sky_entity ? g_sky_pos[2] : g_sky_return[2]);
          }
          if (cmd == "skymove") {
            g_sky_velocity[0] = std::strtof(arg.c_str(), nullptr);
            g_sky_velocity[1] = std::strtof(rest.c_str(), nullptr);
            REXLOG_INFO("[controls] debug skymove: {:.1f} {:.1f} m/s", g_sky_velocity[0], g_sky_velocity[1]);
          }
          // "tp <x> <y> <z>": the player, or the vehicle they are in, to that spot (water tests).
          if (cmd == "tp") {
            const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
            float x = 0, y = 0, z = 0;
            if (std::sscanf((arg + rest).c_str(), "%f %f %f", &x, &y, &z) == 3) {
              const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0});
              Call(ctx, base, sub_82C9C000, {vehicle ? vehicle : ped, F(x), F(y), F(z), 0, 0, 0});
              REXLOG_INFO("[controls] debug tp: {} to {:.1f} {:.1f} {:.1f}", vehicle ? "vehicle" : "player", x, y, z);
            }
          }
          if (cmd == "car") {  // the nearest vehicle, driver's seat
            uint32_t xyz[3];
            CallVector(ctx, base, sub_82C9ADD8, {ped, 1}, xyz);
            const uint32_t radius = std::bit_cast<uint32_t>(30.0f);
            uint32_t vehicle = 0;
            for (uint32_t flags : {70u, 71u, 127u, 0u}) {
              vehicle = Call(ctx, base, sub_82D5F218, {xyz[0], xyz[1], xyz[2], radius, 0, flags});
              if (vehicle) break;
            }
            REXLOG_INFO("[controls] debug car: vehicle {:08X}", vehicle);
            if (vehicle) Call(ctx, base, sub_82D0C3D8, {ped, vehicle, uint32_t(-1)});
          }
        }
      }
    }
    if (g_sky_entity) {  // placed again every call (at most 30 ms apart): it can't drift or fall
      const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
      if (g_sky_moved != std::chrono::steady_clock::time_point{}) {
        const float dt = std::min(0.1f, std::chrono::duration<float>(now - g_sky_moved).count());
        g_sky_pos[0] += g_sky_velocity[0] * dt, g_sky_pos[1] += g_sky_velocity[1] * dt;
      }
      g_sky_moved = now;
      Call(ctx, base, sub_82C9C000, {g_sky_entity, F(g_sky_pos[0]), F(g_sky_pos[1]), F(g_sky_pos[2]), 0, 0, 0});
      Call(ctx, base, At(base, kSetEntityVelocity), {g_sky_entity, 0, 0, 0});
    }
    if (g_drivetest == 1 && now >= g_drivetest_at) {
      const auto F = [](float f) { return std::bit_cast<uint32_t>(f); };
      if (Call(ctx, base, sub_82CF0A90, {Joaat("BLISTA")}) & 0xFF) {
        if (!g_drive_here) Call(ctx, base, sub_82CA4DB8, {F(kDriveX), F(kDriveY), F(kDriveZ), F(80.0f), 1, 0, 0, 0});
        const uint32_t vehicle = Call(ctx, base, sub_82D5CBC8, {Joaat("BLISTA"), F(g_drive_pos[0]), F(g_drive_pos[1]),
                                                                F(g_drive_pos[2] + 0.5f), F(g_drive_pos[3]), 1, 1});
        if (vehicle) {
          Call(ctx, base, sub_82D4E168, {vehicle});
          Call(ctx, base, sub_82D0C3D8, {ped, vehicle, uint32_t(-1)});
          g_drivelog = true;
          g_drivetest = 2;
        }
        REXLOG_INFO("[controls] drivetest: vehicle {:08X} (guest memory base {})", vehicle, static_cast<const void*>(base));
      } else {  // requested again every try, as the "model" command does
        Call(ctx, base, sub_82CF0CC0, {Joaat("BLISTA")});
        static int tries = 0;
        if (++tries % 10 == 0) REXLOG_INFO("[controls] drivetest: model not loaded after {} tries", tries);
        g_drivetest_at = now + std::chrono::milliseconds(200);
      }
    }
    if (g_drivelog) {
      if (const uint32_t vehicle = Call(ctx, base, sub_82D0C510, {ped, 0})) {
        uint32_t xyz[3];
        CallVector(ctx, base, sub_82C9ADD8, {vehicle, 1}, xyz);
        const float heading = std::bit_cast<float>(Call(ctx, base, sub_82C9AF18, {vehicle}));
        const uint32_t timer = Call(ctx, base, sub_82C87678, {});
        const float dt = std::bit_cast<float>(Call(ctx, base, sub_82C87690, {}));
        const float step = std::bit_cast<float>(Call(ctx, base, sub_83525A90, {}));
        REXLOG_INFO("[drive] t {} dt {:.4f} step {:.4f} pos {:.2f} {:.2f} {:.2f} heading {:.2f}", timer, dt, step,
                    std::bit_cast<float>(xyz[0]), std::bit_cast<float>(xyz[1]), std::bit_cast<float>(xyz[2]), heading);
      }
    }
    if (!g_pending_stream.empty()) {
      static auto next_try = now;
      static int tries = 0;
      static std::chrono::steady_clock::time_point stop_at{};
      if (stop_at != std::chrono::steady_clock::time_point{} && now >= stop_at) {
        Call(ctx, base, sub_82C67E90, {});
        REXLOG_INFO("[controls] debug stream {}: stopped", g_pending_stream);
        stop_at = {};
        tries = 0;
        g_pending_stream.clear();
      } else if (stop_at == std::chrono::steady_clock::time_point{} && now >= next_try) {
        next_try = now + std::chrono::milliseconds(500);
        const bool loaded = Call(ctx, base, sub_82C728A8, {ScratchString(ctx, base, g_pending_stream), 0}) & 0xFF;
        ++tries;
        if (loaded) {
          Call(ctx, base, sub_82C67E80, {});
          REXLOG_INFO("[controls] debug stream {}: loaded after {} tries, playing", g_pending_stream, tries);
          if (!g_chain_next.empty()) {  // let it play out, then load the next like the mission does
            g_pending_stream = g_chain_next;
            g_chain_next.clear();
            tries = 0;
            next_try = now + std::chrono::seconds(1);
          } else {
            stop_at = now + std::chrono::seconds(3);
          }
        } else if (tries % 10 == 0) {
          REXLOG_INFO("[controls] debug stream {}: not loaded after {} tries", g_pending_stream, tries);
          if (tries >= 240) {
            g_pending_stream.clear();
            tries = 0;
          }
        }
      }
    }
    if (!g_pending_model.empty()) {
      const uint32_t hash = Joaat(g_pending_model);
      Call(ctx, base, sub_82CF0CC0, {hash});
      if (Call(ctx, base, sub_82CF0A90, {hash}) & 0xFF) {
        Call(ctx, base, sub_82CE8710, {Call(ctx, base, sub_82CE9A20, {}), hash});
        Call(ctx, base, sub_82CF0AE0, {hash});
        REXLOG_INFO("[controls] debug model: player is now {}", g_pending_model);
        g_pending_model.clear();
      }
    }
    if (!g_pending_mission.empty()) {  // load, then start (GTA V mission stacks come in pools)
      static auto next_try = now;
      if (now >= next_try) {
        next_try = now + std::chrono::milliseconds(500);
        const std::string name = g_pending_mission;
        Call(ctx, base, sub_82D28BB8, {ScratchString(ctx, base, name)});
        if (Call(ctx, base, sub_82D28BD8, {ScratchString(ctx, base, name)}) & 0xFF) {
          uint32_t id = 0, used = 0;
          for (uint32_t stack : {15000u, 21000u, 9300u, 8032u, 6304u, 5000u, 4600u, 4592u}) {
            id = Call(ctx, base, sub_83527850, {ScratchString(ctx, base, name), stack});
            if (id) {
              used = stack;
              break;
            }
          }
          Call(ctx, base, sub_82D28BC8, {ScratchString(ctx, base, name)});
          REXLOG_INFO("[controls] debug mission '{}': thread {} (stack {})", name, id, used);
          g_pending_mission.clear();
        } else if (++g_mission_tries > 60) {
          REXLOG_INFO("[controls] debug mission '{}': script never loaded", name);
          g_pending_mission.clear();
        }
      }
    }
    for (; request; request = rex::input::mnk::TakeWeaponRequest())
      if (context == InputContext::kOnFoot && request <= rex::input::mnk::kWeaponPrevious) Select(ctx, base, ped, request);
  }
  g_busy = false;
}

namespace gtav {
// Scripts stop while the game is paused, so the pause menu is read from memory instead: the two
// flags IS_PAUSE_MENU_ACTIVE (sub_82C835F0 -> sub_82265E60) tests first, bytes 0x839F64F1 and
// 0x839F64DB.
void StartVehicleContextPoll() {
  std::thread([] {
    bool last = false;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(REXCVAR_GET(gtav_trace_cutscene_audio) ? 10 : 30));
      auto* memory = REX_KERNEL_MEMORY();
      if (!memory) continue;
      auto* base = memory->TranslateVirtual<uint8_t*>(0);
      uint8_t a = 0, b = 0;
#ifdef _WIN32
      MEMORY_BASIC_INFORMATION info{};
      if (!VirtualQuery(base + 0x839F64DB, &info, sizeof(info)) || info.State != MEM_COMMIT) continue;
      a = base[0x839F64F1], b = base[0x839F64DB];
#else
      if (!gtav::native::SafeReadMemory(&a, base + 0x839F64F1, 1) ||
          !gtav::native::SafeReadMemory(&b, base + 0x839F64DB, 1))
        continue;
#endif
      if (REXCVAR_GET(gtav_trace_cutscene_audio)) {
        static std::string last_line;
        static auto next = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() >= next) {
          next = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
          auto rd = [&](uint32_t addr) -> uint32_t {
            uint8_t v[4] = {};
#ifdef _WIN32
            std::memcpy(v, base + addr, 4);
#else
            if (!gtav::native::SafeReadMemory(v, base + addr, 4)) return 0xDEADDEAD;
#endif
            return uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | v[3];
          };
          constexpr uint32_t kAudio = 0x83A320F8, kSlots = 0x83A320C0 + 10296;
          const uint32_t state = rd(kAudio + 5068), flag = rd(kAudio + 5072) >> 24;
          const int32_t sa = int32_t(rd(kAudio + 5044)), sb = int32_t(rd(kAudio + 5048));
          std::string line = fmt::format("state {} flag {} slots {} {}", state, flag, sa, sb);
          for (int i = 0; i < 2; ++i) {
            const uint32_t st = rd(kSlots + 4 * i);
            line += fmt::format(" | slot{} {:08X}", i, st);
            if (st >= 0xC0000000 && st < 0xE0000000)
            {
              line += fmt::format(" pos {} end {} |", rd(st + 124), rd(st + 136));
              for (uint32_t o = 0; o < 256; o += 4) line += fmt::format(" {:08X}", rd(st + o));
            }
          }
          if (line != last_line) {
            last_line = line;
            REXLOG_INFO("[cuts] {}", line);
          }
        }
      }
      const bool paused = a || b;
      if (paused != last) {
        last = paused;
        rex::input::mnk::SetFrontendActive(paused);
        REXLOG_INFO("[controls] {} layout", paused ? "pause menu" : "gameplay");
      }
    }
  }).detach();
}
}  // namespace gtav
