// Surface-aware footsteps (content.json "Footsteps" action).
//
//   { "Action": "Footsteps",
//     "Sounds":   { "stone": "Stone", "grass": "grass", "wood": "wood" },   // folder per type (all .ogg in it)
//     "Surfaces": { "stone": ["stone", "rock", "cobble"], "wood": ["wood", "plank"] }, // keywords, first match wins
//     "Default": "grass",          // type when no keyword matches
//     "Volume": 0.8,               // 0..1
//     "StepDistance": 130,         // units walked per step
//     "MuteGameFootsteps": true }  // silence the game's own generic footstep sound
//
// Every step the loader traces straight down from the local player and builds a "ground" text
// from the physical material, the material, the 3D model (mesh) and the component / actor it hits:
//   "physmat=DefaultPhysicalMaterial material=M_Stone_Path mesh=Stone_Stairs component=... actor=..."
// "Buildings" match the actor (Blueprint buildings: Pumpkin_Bar_C_0) or the mesh (houses placed as
// plain models: House_Country_1). Stairs are found by name ("StairWords" in mesh/actor/component)
// or, inside a building with "has_stairs", by movement: walking up or down steeply (building floors
// are flat, so any climb inside one is its stairs; their collision is often a smooth ramp).
// A mod can add ground the game's own traces must not see: a component named "PL_Ground_<text>"
// that blocks the Camera channel is found first (PumpkinExpanded's greenhouse floor uses this).
// The first type whose keyword appears in that text (case-insensitive) is used. A random sound of
// that type plays, never the same file twice in a row. New ground texts are logged once, so the
// keyword lists can be tuned; the console command `ground` shows the current one.
// Steps are counted from the distance walked (not from animations), so they also work in first
// person. Sounds play through XAudio2 for the local player only.
#include "footsteps.h"

#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include <PumpkinLoader/PLHelpers.hpp>

#include "api.h"
#include "log.h"

#pragma warning(push)
#pragma warning(disable : 4244 4245 4456 4457 4701 4100 4505 4189 4127 4996)
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb/stb_vorbis.c"
#pragma warning(pop)

#pragma comment(lib, "xaudio2.lib")

namespace pl::footsteps {
namespace fs = std::filesystem;

namespace {
struct Clip {
    std::vector<short> pcm;  // interleaved 16-bit
    int channels = 1, rate = 44100;
    std::string file;
};
struct SoundType {
    std::vector<std::shared_ptr<Clip>> clips;
    int last = -1;
};
struct Building {
    std::string name;
    std::vector<std::string> match;  // text inside the actor or mesh name (lower case)
    std::string floor;               // sound type for the floor
    bool carpet = true;              // rugs / carpets inside play the carpet sound
    bool hasStairs = false;          // stairs inside are found by movement
    std::string stair;               // sound type on its stairs ("" = floor)
};
struct Config {
    std::string owner;
    std::vector<Building> buildings;  // checked first, in file order
    std::vector<std::string> carpetWords{"rug", "carpet"};
    std::string carpetType = "cloth";
    std::vector<std::string> stairWords{"stair"};
    std::string stairType;  // "" = from the stairs' material (Surfaces), else Default
    std::map<std::string, SoundType> types;
    std::vector<std::pair<std::string, std::vector<std::string>>> surfaces;  // ordered
    std::string def;
    float volume = 0.8f, stepDistance = 130.0f;
    bool muteGame = true;
};
std::unique_ptr<Config> g_cfg;
std::mt19937 g_rng{std::random_device{}()};

// ---- audio ----
IXAudio2* g_xa = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
struct Playing {
    IXAudio2SourceVoice* voice;
    std::shared_ptr<Clip> clip;  // keeps the PCM alive while it plays
};
std::vector<Playing> g_playing;

bool AudioInit() {
    if (g_xa) return true;
    static bool failed = false;
    if (failed) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(XAudio2Create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) ||
        FAILED(g_xa->CreateMasteringVoice(&g_master))) {
        Log("Footsteps: could not start XAudio2 - no step sounds");
        if (g_xa) g_xa->Release();
        g_xa = nullptr;
        failed = true;
        return false;
    }
    return true;
}

void ReapVoices() {
    for (size_t i = 0; i < g_playing.size();) {
        XAUDIO2_VOICE_STATE st;
        g_playing[i].voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (st.BuffersQueued == 0) {
            g_playing[i].voice->DestroyVoice();
            g_playing[i] = g_playing.back();
            g_playing.pop_back();
        } else {
            ++i;
        }
    }
}

void Play(const std::shared_ptr<Clip>& clip, float volume, float pitch) {
    if (!AudioInit() || clip->pcm.empty()) return;
    ReapVoices();
    if (g_playing.size() > 16) return;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = static_cast<WORD>(clip->channels);
    wf.nSamplesPerSec = static_cast<DWORD>(clip->rate);
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = static_cast<WORD>(wf.nChannels * 2);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    IXAudio2SourceVoice* v = nullptr;
    if (FAILED(g_xa->CreateSourceVoice(&v, &wf))) return;
    XAUDIO2_BUFFER b{};
    b.AudioBytes = static_cast<UINT32>(clip->pcm.size() * sizeof(short));
    b.pAudioData = reinterpret_cast<const BYTE*>(clip->pcm.data());
    b.Flags = XAUDIO2_END_OF_STREAM;
    v->SubmitSourceBuffer(&b);
    v->SetVolume(volume);
    v->SetFrequencyRatio(pitch);
    v->Start();
    g_playing.push_back({v, clip});
}

std::shared_ptr<Clip> LoadOgg(const fs::path& file) {
    int ch = 0, rate = 0;
    short* data = nullptr;
    const std::string utf8 = file.string();
    // stb_vorbis wants a narrow path: read the file ourselves to support any characters
    FILE* f = _wfopen(file.c_str(), L"rb");
    if (!f) return nullptr;
    std::vector<unsigned char> bytes;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) {
        bytes.resize(static_cast<size_t>(n));
        fread(bytes.data(), 1, bytes.size(), f);
    }
    fclose(f);
    const int frames = stb_vorbis_decode_memory(bytes.data(), static_cast<int>(bytes.size()), &ch, &rate, &data);
    if (frames <= 0 || !data) return nullptr;
    auto clip = std::make_shared<Clip>();
    clip->pcm.assign(data, data + static_cast<size_t>(frames) * ch);
    clip->channels = ch;
    clip->rate = rate;
    clip->file = file.filename().string();
    free(data);
    return clip;
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}

std::string NameOf(PL_Object* o) {
    if (!o) return "none";
    char buf[256];
    return pl::Api()->GetName(o, buf, sizeof buf) > 0 ? std::string(buf) : std::string("?");
}

// ---- ground detection ----
std::string GroundText(PL_Object* ch, bool* hitSomething, float* normalZ = nullptr) {
    *hitSomething = false;
    if (normalZ) *normalZ = 1.0f;
    PL_Object* trace = pl::Fn("/Script/Engine.KismetSystemLibrary:LineTraceSingle_NEW");
    PL_Object* lib = pl::Fn("/Script/Engine.Default__KismetSystemLibrary");
    PL_Object* brk = pl::Fn("/Script/Engine.GameplayStatics:BreakHitResult");
    PL_Object* statics = pl::Fn("/Script/Engine.Default__GameplayStatics");
    PL_Object* getLoc = pl::Fn("/Script/Engine.Actor:K2_GetActorLocation");
    if (!trace || !lib || !brk || !statics || !getLoc) return "";
    if (pl::Api()->GetParamsSize(trace) > 480 || pl::Api()->GetParamsSize(brk) > 480) return "";

    pl::Call loc(getLoc);
    const pl::Vec3 p = loc.Run(ch).Get<pl::Vec3>("ReturnValue");
    float half = 90.0f;
    if (PL_Object* capsule = pl::ObjField(ch, "CapsuleComponent"))
        if (float* h = pl::Field<float>(capsule, "CapsuleHalfHeight")) half = *h;

    PL_PropertyInfo hitInfo;
    if (pl::Api()->GetPropertyInfo(trace, "OutHit", &hitInfo) != 0) return "";
    const int brkHit = pl::Api()->GetParamOffset(brk, "Hit");
    if (brkHit < 0) return "";
    // Mods can add walkable ground the game's own traces must not see (their Visibility traces
    // find crops and plots): a component named "PL_Ground_<text>" that blocks the Camera channel.
    // Such a ground wins; otherwise the Visibility trace tells what is underfoot.
    auto run = [&](uint8_t channel, pl::Call& b) {
        pl::Call t(trace);
        t.Set<PL_Object*>("WorldContextObject", ch)
            .Set<pl::Vec3>("Start", p)
            .Set<pl::Vec3>("End", pl::Vec3{p.x, p.y, p.z - half - 60.0f})
            .Set<uint8_t>("TraceChannel", channel)
            .Set<bool>("bTraceComplex", false)
            .Set<uint8_t>("DrawDebugType", 0)
            .Set<bool>("bIgnoreSelf", true)
            .Run(lib);
        if (!t.Get<bool>("ReturnValue")) return false;
        memcpy(b.buf + brkHit, t.buf + hitInfo.offset, static_cast<size_t>(hitInfo.elementSize));
        b.Run(statics);
        return true;
    };
    pl::Call b(brk);
    bool hit = run(1, b) && NameOf(b.Get<PL_Object*>("HitComponent")).rfind("PL_Ground_", 0) == 0;  // Camera
    if (!hit) {
        b = pl::Call(brk);
        hit = run(0, b);  // Visibility
    }
    if (!hit) return "";
    *hitSomething = true;
    PL_Object* physMat = b.Get<PL_Object*>("PhysMat");
    PL_Object* comp = b.Get<PL_Object*>("HitComponent");
    PL_Object* actor = b.Get<PL_Object*>("HitActor");
    if (normalZ) *normalZ = b.Get<pl::Vec3>("ImpactNormal").z;
    PL_Object* material = nullptr;
    PL_Object* mesh = nullptr;
    if (comp) {
        pl::Call gm(pl::Fn("/Script/Engine.PrimitiveComponent:GetMaterial"));
        material = gm.Set<int32_t>("ElementIndex", 0).Run(comp).Get<PL_Object*>("ReturnValue");
        mesh = pl::ObjField(comp, "StaticMesh");  // only StaticMeshComponents have it
    }
    return "physmat=" + NameOf(physMat) + " material=" + NameOf(material) + " mesh=" + NameOf(mesh) +
           " component=" + NameOf(comp) + " actor=" + NameOf(actor);
}

// "physmat=A material=B mesh=C component=D actor=E" -> value of one part (lower case)
std::string Part(const std::string& low, const std::string& key) {
    static const char* order[] = {"physmat=", "material=", "mesh=", "component=", "actor="};
    size_t start = low.find(key);
    if (start == std::string::npos) return "";
    start += key.size();
    size_t end = std::string::npos;
    for (int i = 0; i < 4; ++i)
        if (key == order[i]) end = low.find(std::string(" ") + order[i + 1], start);
    return low.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

const Building* BuildingFor(const std::string& low) {
    const std::string actor = Part(low, "actor="), mesh = Part(low, "mesh=");
    for (const auto& b : g_cfg->buildings)
        for (const auto& m : b.match)
            if (!m.empty() && (actor.find(m) != std::string::npos || mesh.find(m) != std::string::npos)) return &b;
    return nullptr;
}

bool StairsByName(const std::string& low) {
    const std::string what = Part(low, "mesh=") + " " + Part(low, "actor=") + " " + Part(low, "component=");
    for (const auto& w : g_cfg->stairWords)
        if (!w.empty() && what.find(w) != std::string::npos) return true;
    return false;
}

// ---- stairs by movement: steep height change over the last ~120 units walked on a flat floor ----
struct Sample { float walked, z; };
std::vector<Sample> g_track;
float g_trackWalked = 0.0f;
bool g_stepsGeom = false;  // last step looked like stairs

constexpr float kStairSlope = 0.2f;  // height per distance walked; stairs are ~0.5-0.7, floors 0
float RecentSlope() {
    if (g_track.size() < 2) return 0.0f;
    const Sample& a = g_track.front();
    const Sample& b = g_track.back();
    const float dist = b.walked - a.walked;
    return dist > 50.0f ? std::fabs(b.z - a.z) / dist : 0.0f;
}

bool IsCarpet(const std::string& low) {
    const std::string what = Part(low, "material=") + " " + Part(low, "component=");
    for (const auto& w : g_cfg->carpetWords)
        if (!w.empty() && what.find(w) != std::string::npos) return true;
    return false;
}

std::string SurfaceType(const std::string& text) {
    for (const auto& [type, words] : g_cfg->surfaces)
        for (const auto& w : words)
            if (!w.empty() && text.find(w) != std::string::npos) return type;
    return "";
}

// stairsGeom = the movement looks like stairs (see RecentSlope)
std::string TypeFor(const std::string& ground, bool stairsGeom) {
    const std::string low = Lower(ground);
    const bool stairsName = StairsByName(low);
    if (const Building* b = BuildingFor(low)) {
        if (IsCarpet(low)) return b->carpet ? g_cfg->carpetType : b->floor;
        if (b->hasStairs && (stairsName || stairsGeom) && !b->stair.empty()) return b->stair;
        return b->floor;
    }
    if (stairsName) {  // outdoor stairs: their material decides (Stairs_Large_Clay -> clay -> stone)
        if (!g_cfg->stairType.empty()) return g_cfg->stairType;
        std::string t = SurfaceType(Part(low, "material=") + " " + Part(low, "physmat="));
        if (!t.empty()) return t;
    }
    // what the ground is made of decides before what it is called: a stone bridge whose mesh is
    // "Bridge_01" sounds like its stone material, not like the word "bridge"
    for (const char* key : {"physmat=", "material=", "mesh=", "component=", "actor="}) {
        std::string t = SurfaceType(Part(low, key));
        if (!t.empty()) return t;
    }
    return g_cfg->def;
}

// ---- muting the game's own footsteps ----
std::vector<std::string> g_mutePaths = {
    "/Game/Sounds/Sound_Effects/Footsteps.Footsteps",
    "/Game/Sounds/Sound_Effects/Footsteps_Multiple.Footsteps_Multiple",
};
std::set<PL_Object*> g_muted;

void MuteGameSounds() {
    for (const auto& path : g_mutePaths) {
        PL_Object* s = pl::Api()->FindObject(path.c_str());
        if (!s || g_muted.count(s)) continue;
        bool done = false;
        if (float* v = pl::Field<float>(s, "Volume")) { *v = 0.0f; done = true; }               // SoundWave
        if (float* v = pl::Field<float>(s, "VolumeMultiplier")) { *v = 0.0f; done = true; }     // SoundCue
        if (done) {
            g_muted.insert(s);
            Log("Footsteps: muted the game's %s", path.c_str());
        }
    }
}

// ---- step state ----
PL_Object* g_char = nullptr;
pl::Vec3 g_lastPos{};
float g_walked = 0.0f;
uint8_t g_lastMode = 0;
std::string g_lastGround, g_lastType;
std::set<std::string> g_seenGrounds;
ULONGLONG g_nextMute = 0;

void Step(PL_Object* ch, float volumeScale) {
    bool hit = false;
    float normalZ = 1.0f;
    const std::string ground = GroundText(ch, &hit, &normalZ);
    if (!hit) return;
    g_stepsGeom = RecentSlope() > kStairSlope;
    const std::string type = TypeFor(ground, g_stepsGeom);
    const std::string key = ground.substr(0, ground.find(" component=")) + (g_stepsGeom ? " stairs" : "");
    if (g_seenGrounds.insert(key).second)
    {
        const std::string low = Lower(ground);
        const Building* b = BuildingFor(low);
        const bool stairs = g_stepsGeom || StairsByName(low);
        Log("Footsteps: ground \"%s\" -> %s%s%s%s", ground.c_str(), type.empty() ? "(no type)" : type.c_str(),
            b ? "  (building " : "", b ? (b->name + ")").c_str() : "", stairs ? "  (stairs)" : "");
    }
    g_lastGround = ground;
    g_lastType = type;
    auto it = g_cfg->types.find(type);
    if (it == g_cfg->types.end() || it->second.clips.empty()) return;
    SoundType& st = it->second;
    int n = static_cast<int>(st.clips.size());
    int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n));
    if (n > 1 && pick == st.last) pick = (pick + 1 + static_cast<int>(g_rng() % static_cast<unsigned>(n - 1))) % n;
    st.last = pick;
    std::uniform_real_distribution<float> pitch(0.94f, 1.06f);
    Play(st.clips[static_cast<size_t>(pick)], g_cfg->volume * volumeScale, pitch(g_rng));
}
}  // namespace

bool Register(const std::string& modName, const std::wstring& modDir, const nlohmann::ordered_json& c) {
    pl::Init(GetApi());
    auto cfg = std::make_unique<Config>();
    cfg->owner = modName;
    cfg->def = Lower(c.value("Default", std::string()));
    cfg->volume = std::clamp(c.value("Volume", 0.8f), 0.0f, 1.0f);
    cfg->stepDistance = std::max(30.0f, c.value("StepDistance", 130.0f));
    cfg->muteGame = c.value("MuteGameFootsteps", true);
    const fs::path dir(modDir);
    int clips = 0;
    if (c.contains("Sounds") && c["Sounds"].is_object()) {
        for (const auto& [type, folderJ] : c["Sounds"].items()) {
            if (!folderJ.is_string()) continue;
            const std::string folder = folderJ.get<std::string>();
            const fs::path sub = dir / fs::path(std::u8string(folder.begin(), folder.end()));
            SoundType st;
            std::error_code ec;
            std::vector<fs::path> files;
            for (const auto& e : fs::directory_iterator(sub, ec))
                if (e.is_regular_file() && Lower(e.path().extension().string()) == ".ogg") files.push_back(e.path());
            std::sort(files.begin(), files.end());
            for (const auto& f : files) {
                if (auto clip = LoadOgg(f)) st.clips.push_back(clip);
                else Log("  %s: Footsteps: could not decode %s", modName.c_str(), f.string().c_str());
            }
            Log("  %s: Footsteps: %s = %zu sounds", modName.c_str(), Lower(type).c_str(), st.clips.size());
            clips += static_cast<int>(st.clips.size());
            cfg->types[Lower(type)] = std::move(st);
        }
    }
    if (c.contains("Buildings") && c["Buildings"].is_object()) {
        for (const auto& [name, b] : c["Buildings"].items()) {
            if (!b.is_object()) continue;
            Building bd;
            bd.name = name;
            if (b.contains("Match") && b["Match"].is_array()) {
                for (const auto& m : b["Match"])
                    if (m.is_string()) bd.match.push_back(Lower(m.get<std::string>()));
            } else {
                bd.match.push_back(Lower(b.value("Match", name)));
            }
            bd.floor = Lower(b.value("Floor", cfg->def));
            bd.carpet = b.value("Carpet", true);
            for (const char* k : {"has_stairs", "HasStairs"})
                if (b.contains(k) && b[k].is_boolean()) bd.hasStairs = b[k].get<bool>();
            for (const char* k : {"stair", "Stair", "Stairs", "stair_type", "StairType"})
                if (b.contains(k) && b[k].is_string()) bd.stair = Lower(b[k].get<std::string>());
            if (bd.stair.empty()) bd.stair = bd.floor;
            cfg->buildings.push_back(bd);
        }
        Log("  %s: Footsteps: %zu buildings", modName.c_str(), cfg->buildings.size());
    }
    if (c.contains("CarpetWords") && c["CarpetWords"].is_array()) {
        cfg->carpetWords.clear();
        for (const auto& w : c["CarpetWords"])
            if (w.is_string()) cfg->carpetWords.push_back(Lower(w.get<std::string>()));
    }
    cfg->carpetType = Lower(c.value("CarpetSound", cfg->carpetType));
    if (c.contains("StairWords") && c["StairWords"].is_array()) {
        cfg->stairWords.clear();
        for (const auto& w : c["StairWords"])
            if (w.is_string()) cfg->stairWords.push_back(Lower(w.get<std::string>()));
    }
    cfg->stairType = Lower(c.value("StairSound", std::string()));
    if (c.contains("Surfaces") && c["Surfaces"].is_object()) {
        for (const auto& [type, words] : c["Surfaces"].items()) {
            std::vector<std::string> list;
            if (words.is_array())
                for (const auto& w : words)
                    if (w.is_string()) list.push_back(Lower(w.get<std::string>()));
            cfg->surfaces.emplace_back(Lower(type), std::move(list));
        }
    }
    if (clips == 0) {
        Log("  %s: Footsteps: no .ogg sounds found - skipped", modName.c_str());
        return false;
    }
    if (g_cfg) Log("  %s: Footsteps replaces the footsteps of %s", modName.c_str(), g_cfg->owner.c_str());
    g_cfg = std::move(cfg);
    return true;
}

void Tick() {
    if (!g_cfg) return;
    if (g_cfg->muteGame && GetTickCount64() >= g_nextMute) {
        g_nextMute = GetTickCount64() + 1000;
        MuteGameSounds();
    }
    PL_Object* ch = pl::LocalCharacter();
    if (!ch) {
        g_char = nullptr;
        return;
    }
    PL_Object* move = pl::ObjField(ch, "CharacterMovement");
    uint8_t* modeP = pl::Field<uint8_t>(move, "MovementMode");
    if (!modeP) return;
    const uint8_t mode = *modeP;
    pl::Call loc(pl::Fn("/Script/Engine.Actor:K2_GetActorLocation"));
    const pl::Vec3 p = loc.Run(ch).Get<pl::Vec3>("ReturnValue");
    if (ch != g_char) {
        g_char = ch;
        g_lastPos = p;
        g_walked = 0.0f;
        g_lastMode = mode;
        return;
    }
    const bool onGround = mode == 1 || mode == 2;  // Walking, NavWalking
    const float dx = p.x - g_lastPos.x, dy = p.y - g_lastPos.y;
    const float d = std::sqrt(dx * dx + dy * dy);
    g_lastPos = p;
    if (onGround && (g_lastMode == 3)) {  // landed after falling / jumping
        Step(ch, 1.0f);
        g_walked = 0.0f;
    } else if (onGround && d < 400.0f) {  // bigger jumps are teleports
        if (d > 0.5f) {  // track height against distance walked, for stairs
            g_trackWalked += d;
            g_track.push_back({g_trackWalked, p.z});
            while (g_track.size() > 2 && g_trackWalked - g_track[1].walked > 100.0f) g_track.erase(g_track.begin());
        }
        g_walked += d;
        if (g_walked >= g_cfg->stepDistance) {
            g_walked = 0.0f;
            Step(ch, 0.85f);
        }
    } else if (!onGround) {
        g_walked = g_cfg->stepDistance * 0.6f;  // first step comes soon after landing / starting
        g_track.clear();
    }
    if (d >= 400.0f) g_track.clear();
    g_lastMode = mode;
}

std::string DescribeGround() {
    if (!g_cfg) return "no footsteps mod installed";
    PL_Object* ch = pl::LocalCharacter();
    if (!ch) return "no character (load a save first)";
    bool hit = false;
    float normalZ = 1.0f;
    std::string ground = GroundText(ch, &hit, &normalZ);
    if (!hit) return "nothing under the player";
    const bool geom = RecentSlope() > kStairSlope;
    char extra[96];
    snprintf(extra, sizeof extra, "  (floor flatness %.2f, climb %.2f%s)", normalZ, RecentSlope(), geom ? ", stairs" : "");
    return ground + "  ->  " + TypeFor(ground, geom) + extra;
}
}  // namespace pl::footsteps
