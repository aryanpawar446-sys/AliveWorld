#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>

MYMOD(aryanx.gtasa.aliveworld, AliveWorld, 1.2.0-Phase1, AryanX)

// =========================================================
// GTA SA Android 2.00 (ARMv7a) Structures & Offsets
// =========================================================
struct CVector {
    float x, y, z;
};

struct CSimpleTransform {
    CVector pos;
    float heading;
};

struct CMatrix {
    CVector right; uint32_t flags;
    CVector up;    uint32_t pad1;
    CVector at;    uint32_t pad2;
    CVector pos;   uint32_t pad3;
};

struct CAnimBlock {
    char     szName[16];
    bool     bLoaded;
    char     pad;
    uint16_t usRefs;
    int32_t  startAnimation;
    int32_t  animationCount;
    int32_t  animGroup;
};

struct CPedPool {
    uint8_t* m_pObjects;
    uint8_t* m_byteMap;
    int32_t  m_nSize;
    int32_t  m_nFirstFree;
};

// GTA SA CAnimBlendAssociation Flags
enum eAnimFlags {
    ANIM_RUNNING          = 0x01,
    ANIM_LOOP             = 0x02,
    ANIM_DELETE_FADED_OUT = 0x04,
    ANIM_FADEOUT_WHENDONE = 0x08,
    ANIM_PARTIAL          = 0x10,
    ANIM_MOVEMENT         = 0x20
};

// =========================================================
// Engine Symbols (Resolved via AML)
// =========================================================
static uintptr_t pGTASA = 0;
static void*     hGTASA = nullptr;

static uint32_t*  pTimeMs = nullptr;
static CPedPool** ppPedPool = nullptr;

static void* (*FindPlayerPed)(int playerId) = nullptr;
static void* (*GetModelInfoByName)(const char* name, int* outIndex) = nullptr;
static CAnimBlock* (*GetAnimBlock)(const char* name) = nullptr;
static int (*GetAnimBlockIndex)(const char* name) = nullptr;
static void* (*GetAnimation)(const char* animName, const CAnimBlock* block) = nullptr;
static void* (*BlendAnimHier)(void* clump, void* hier, int flags, float delta) = nullptr;
static void (*AddAnimBlockRef)(int blockIdx) = nullptr;
static void (*RemoveAnimBlockRef)(int blockIdx) = nullptr;
static void (*RequestModel)(int modelId, int flags) = nullptr;
static void (*SetModelIsDeletable)(int modelId) = nullptr;

// =========================================================
// Configuration (AliveWorld.ini)
// =========================================================
static Config* cfg = nullptr;
static FILE*   gLogFile = nullptr;

struct ModSettings {
    bool  enabled              = true;
    bool  enableLogging        = true;
    int   globalCooldownMinSec = 15;
    int   globalCooldownMaxSec = 30;
    int   comboCooldownSec     = 45;
    float minSpawnDist         = 10.0f;
    float maxSpawnDist         = 42.0f;
    float cleanupDist          = 65.0f;
    bool  requireWalkingPed    = true;
    bool  enableSpectators     = true;
    int   maxSpectators        = 2;
    float spectatorRadius      = 9.0f;

    bool  useModelWhitelist    = true;
    char  whitelistFile[128]   = "alive_peds.txt";

    int   ifpBaseId            = 25575;
    int   pedStride            = 0x7A4; // 1956 bytes
} gCfg;

static void LogMsg(const char* fmt, ...) {
    if (!gCfg.enableLogging || !gLogFile) return;
    va_list args;
    va_start(args, fmt);
    vfprintf(gLogFile, fmt, args);
    fprintf(gLogFile, "\n");
    fflush(gLogFile);
    va_end(args);
}

// =========================================================
// Model Whitelist (Prevents Corrupt Ped Crashes)
// =========================================================
static int  gAllowedModels[512];
static int  gAllowedModelCount = 0;
static bool gWhitelistLoaded = false;

static void LoadModelWhitelistOnce() {
    if (gWhitelistLoaded) return;
    gWhitelistLoaded = true;
    gAllowedModelCount = 0;

    if (!gCfg.useModelWhitelist) {
        LogMsg("[WHITELIST] Disabled in INI (all peds allowed).");
        return;
    }
    if (!GetModelInfoByName) {
        LogMsg("[WHITELIST] ERROR: CModelInfo::GetModelInfo symbol missing!");
        return;
    }

    char fullPath[320];
    if (gCfg.whitelistFile[0] == '/')
        snprintf(fullPath, sizeof(fullPath), "%s", gCfg.whitelistFile);
    else
        snprintf(fullPath, sizeof(fullPath), "%s/%s", aml->GetConfigPath(), gCfg.whitelistFile);

    FILE* fp = fopen(fullPath, "r");
    if (!fp) {
        LogMsg("[WHITELIST] File not found: %s (paused for safety)", fullPath);
        return;
    }

    char line[128];
    int skipped = 0;
    while (fgets(line, sizeof(line), fp) && gAllowedModelCount < 512) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\r' || *p == '\n' || *p == '#' || *p == ';') continue;

        char name[64] = {0};
        int len = 0;
        while (p[len] && p[len] != ' ' && p[len] != '\t' && p[len] != '\r' && p[len] != '\n' && p[len] != '#' && p[len] != ';' && len < 63) {
            name[len] = p[len];
            len++;
        }
        name[len] = '\0';
        if (len == 0) continue;

        int modelId = -1;
        void* info = GetModelInfoByName(name, &modelId);
        if (info && modelId >= 0) {
            gAllowedModels[gAllowedModelCount++] = modelId;
        } else {
            skipped++;
            LogMsg("[WHITELIST] Model not found: %s", name);
        }
    }
    fclose(fp);
    LogMsg("[WHITELIST] Loaded %d valid models from %s (skipped=%d)", gAllowedModelCount, fullPath, skipped);
}

static bool IsModelAllowed(uint16_t modelId) {
    if (!gCfg.useModelWhitelist) return true;
    for (int i = 0; i < gAllowedModelCount; ++i) {
        if (gAllowedModels[i] == (int)modelId) return true;
    }
    return false;
}

// =========================================================
// Entity / Ped Helpers
// =========================================================
static inline uint16_t GetEntityModelId(void* entity) {
    return *(uint16_t*)((uintptr_t)entity + 0x22);
}

static inline CVector GetEntityPos(void* entity) {
    CMatrix* mat = *(CMatrix**)((uintptr_t)entity + 0x14);
    if (mat) return mat->pos;
    CSimpleTransform* tr = (CSimpleTransform*)((uintptr_t)entity + 0x04);
    return tr->pos;
}

static inline float GetEntityHeading(void* entity) {
    CMatrix* mat = *(CMatrix**)((uintptr_t)entity + 0x14);
    if (mat) return atan2f(-mat->up.x, mat->up.y);
    CSimpleTransform* tr = (CSimpleTransform*)((uintptr_t)entity + 0x04);
    return tr->heading;
}

static inline void SetEntityHeading(void* entity, float headingRad) {
    CSimpleTransform* tr = (CSimpleTransform*)((uintptr_t)entity + 0x04);
    tr->heading = headingRad;
    CMatrix* mat = *(CMatrix**)((uintptr_t)entity + 0x14);
    if (mat) {
        float s = sinf(headingRad);
        float c = cosf(headingRad);
        mat->right.x =  c; mat->right.y = s; mat->right.z = 0.0f;
        mat->up.x    = -s; mat->up.y    = c; mat->up.z    = 0.0f;
        mat->at.x    = 0.0f; mat->at.y  = 0.0f; mat->at.z  = 1.0f;
    }
    // Also set ped current & aiming rotation fields in CPed
    *(float*)((uintptr_t)entity + 0x564) = headingRad;
    *(float*)((uintptr_t)entity + 0x568) = headingRad;
}

static inline void* GetEntityClump(void* entity) {
    return *(void**)((uintptr_t)entity + 0x18);
}

static inline CVector* GetEntityVelocity(void* entity) {
    return (CVector*)((uintptr_t)entity + 0x48);
}

static inline float GetPedHealth(void* ped) {
    return *(float*)((uintptr_t)ped + 0x544);
}

static inline void* GetPedVehicle(void* ped) {
    return *(void**)((uintptr_t)ped + 0x590);
}

static inline float Dist2D(const CVector& a, const CVector& b) {
    float dx = a.x - b.x;
    float dy = a.y - b.y;
    return sqrtf(dx * dx + dy * dy);
}

static inline float Speed2D(void* entity) {
    CVector* v = GetEntityVelocity(entity);
    return sqrtf(v->x * v->x + v->y * v->y);
}

static inline int RandRange(int mn, int mx) {
    if (mx <= mn) return mn;
    return mn + (rand() % (mx - mn + 1));
}

// =========================================================
// Exact Keyframe-Timed Parkour Chains (From parkour_ifp_timings.txt)
// Bone-count matched (37-bone with 37-bone, 22-bone with 22-bone)
// =========================================================
struct AnimStep {
    const char* animName;
    uint32_t    durationMs;
    float       forwardPush; // Gentle forward velocity during airborne/roll clips
};

struct ParkourCombo {
    const char* name;
    int         stepCount;
    AnimStep    steps[3];
};

static const ParkourCombo kCombos[] = {
    // 1. 37-bone B-Twist Combo (900ms + 700ms + 467ms = 2067ms)
    {
        "BTwist_Combo", 3,
        {
            {"start_b-twist",  900, 0.04f},
            {"b-twist",        700, 0.06f},
            {"finish_b-twist", 467, 0.03f}
        }
    },
    // 2. 37-bone Accuracy Flip Combo (1000ms + 733ms + 733ms = 2466ms)
    {
        "Accuracy_Combo", 3,
        {
            {"start_accuracy",  1000, 0.04f},
            {"accuracy",         733, 0.07f},
            {"finish_accuracy",  733, 0.02f}
        }
    },
    // 3. 37-bone Backflip -> Roll Exit (1533ms + 933ms + 1367ms = 3833ms)
    {
        "Backflip360_Roll", 3,
        {
            {"start_backflips", 1533, 0.00f},
            {"backflip360",      933, -0.05f},
            {"roll",            1367, 0.06f}
        }
    },
    // 4. 37-bone Frontflip -> Roll Exit (800ms + 633ms + 1367ms = 2800ms)
    {
        "Frontflip_Roll", 3,
        {
            {"start_frontflips", 800, 0.06f},
            {"frontflip",        633, 0.08f},
            {"roll",            1367, 0.06f}
        }
    },
    // 5. 22-bone Handstand Showoff (3167ms + 3333ms + 1667ms = 8167ms)
    {
        "OneHandstand_Show", 3,
        {
            {"start_handstand",  3167, 0.00f},
            {"one_handstand",    3333, 0.00f},
            {"finish_handstand", 1667, 0.00f}
        }
    },
    // 6. 37-bone Standing Round-Backflip720 (3167ms self-contained)
    {
        "Round_Backflip720", 1,
        {
            {"round_backflip720", 3167, 0.02f},
            {nullptr, 0, 0.0f},
            {nullptr, 0, 0.0f}
        }
    }
};

static const int kComboCount = sizeof(kCombos) / sizeof(ParkourCombo);
static uint32_t gComboLastUsed[6] = {0};
static int      gLastComboIdx = -1;

// =========================================================
// Active Parkour & Spectator State
// =========================================================
struct SpectatorSlot {
    void* ped = nullptr;
    int   blockIdx = -1;
};

struct ParkourShow {
    bool          active = false;
    void*         performer = nullptr;
    int           comboIdx = 0;
    int           currentStep = 0;
    uint32_t      stepStartMs = 0;
    int           parkourBlockIdx = -1;
    SpectatorSlot spectators[3];
    int           spectatorCount = 0;
};

static ParkourShow gShow;
static uint32_t    gNextGlobalTime = 0;

// =========================================================
// Safe Animation Loader & One-Shot Auto-Exit Player
// =========================================================
static bool EnsureBlockLoaded(const char* ifpName, int* outBlockIdx = nullptr) {
    if (!GetAnimBlock) return false;
    CAnimBlock* block = GetAnimBlock(ifpName);
    if (!block) return false;

    int idx = GetAnimBlockIndex ? GetAnimBlockIndex(ifpName) : -1;
    if (!block->bLoaded) {
        if (gCfg.ifpBaseId > 0 && idx > 0 && RequestModel) {
            RequestModel(gCfg.ifpBaseId + idx, 0);
        }
        return false;
    }
    if (idx > 0 && AddAnimBlockRef && outBlockIdx && *outBlockIdx < 0) {
        AddAnimBlockRef(idx);
        *outBlockIdx = idx;
    }
    return true;
}

static bool PlaySmoothOneShot(void* ped, const char* ifpName, const char* animName, float blendDelta, int* outBlockIdx = nullptr) {
    if (!ped || !GetAnimation || !BlendAnimHier) return false;
    void* clump = GetEntityClump(ped);
    if (!clump) return false;

    if (!EnsureBlockLoaded(ifpName, outBlockIdx)) return false;

    CAnimBlock* block = GetAnimBlock(ifpName);
    void* hier = GetAnimation(animName, block);
    if (!hier) return false;

    // ANIM_DELETE_FADED_OUT (0x04) | ANIM_FADEOUT_WHENDONE (0x08) = 0x0C
    // Ensures NO loop and automatic smooth return to normal walking task on completion!
    int flags = ANIM_DELETE_FADED_OUT | ANIM_FADEOUT_WHENDONE;
    BlendAnimHier(clump, hier, flags, blendDelta);
    return true;
}

static void ReleaseBlockRef(int& blockIdx) {
    if (blockIdx > 0 && RemoveAnimBlockRef) {
        RemoveAnimBlockRef(blockIdx);
        if (gCfg.ifpBaseId > 0 && SetModelIsDeletable) {
            SetModelIsDeletable(gCfg.ifpBaseId + blockIdx);
        }
    }
    blockIdx = -1;
}

static void EndParkourShow(const char* reason) {
    if (!gShow.active) return;
    LogMsg("[SHOW END] %s | Reason=%s", kCombos[gShow.comboIdx].name, reason);

    // Release spectators cleanly so they resume walking
    for (int i = 0; i < gShow.spectatorCount; ++i) {
        ReleaseBlockRef(gShow.spectators[i].blockIdx);
        gShow.spectators[i].ped = nullptr;
    }
    gShow.spectatorCount = 0;

    ReleaseBlockRef(gShow.parkourBlockIdx);
    gShow.performer = nullptr;
    gShow.active = false;
}

// =========================================================
// Ped Search (Walking Performer + Nearby Spectators)
// =========================================================
static void* FindWalkingPerformer(void* player, const CVector& playerPos) {
    if (!ppPedPool || !*ppPedPool) return nullptr;
    CPedPool* pool = *ppPedPool;
    if (!pool->m_pObjects || !pool->m_byteMap || pool->m_nSize <= 0 || pool->m_nSize > 300) return nullptr;

    void* candidates[20];
    int count = 0;

    for (int i = 0; i < pool->m_nSize && count < 20; ++i) {
        if (pool->m_byteMap[i] & 0x80) continue;
        void* ped = pool->m_pObjects + (i * gCfg.pedStride);
        if (ped == player) continue;
        if (!IsModelAllowed(GetEntityModelId(ped))) continue;
        if (GetPedHealth(ped) <= 20.0f) continue;
        if (GetPedVehicle(ped) != nullptr) continue;
        if (!GetEntityClump(ped)) continue;

        CVector pos = GetEntityPos(ped);
        float dist = Dist2D(pos, playerPos);
        if (dist < gCfg.minSpawnDist || dist > gCfg.maxSpawnDist) continue;

        // Require ped to be actively walking on foot so approach looks natural
        if (gCfg.requireWalkingPed && Speed2D(ped) < 0.012f) continue;

        candidates[count++] = ped;
    }

    if (count == 0) return nullptr;
    return candidates[rand() % count];
}

static void GatherSpectators(void* player, void* performer, const CVector& perfPos) {
    if (!gCfg.enableSpectators || !ppPedPool || !*ppPedPool) return;
    CPedPool* pool = *ppPedPool;
    if (!pool->m_pObjects || !pool->m_byteMap) return;

    gShow.spectatorCount = 0;
    int maxSpec = gCfg.maxSpectators;
    if (maxSpec > 3) maxSpec = 3;

    for (int i = 0; i < pool->m_nSize && gShow.spectatorCount < maxSpec; ++i) {
        if (pool->m_byteMap[i] & 0x80) continue;
        void* ped = pool->m_pObjects + (i * gCfg.pedStride);
        if (ped == player || ped == performer) continue;
        if (!IsModelAllowed(GetEntityModelId(ped))) continue;
        if (GetPedHealth(ped) <= 20.0f) continue;
        if (GetPedVehicle(ped) != nullptr) continue;
        if (!GetEntityClump(ped)) continue;

        CVector sPos = GetEntityPos(ped);
        float d = Dist2D(sPos, perfPos);
        if (d < 2.2f || d > gCfg.spectatorRadius) continue;

        // Stop spectator & turn their face toward performer
        CVector* vel = GetEntityVelocity(ped);
        vel->x = 0.0f;
        vel->y = 0.0f;

        float dx = perfPos.x - sPos.x;
        float dy = perfPos.y - sPos.y;
        float lookHeading = atan2f(-dx, dy);
        SetEntityHeading(ped, lookHeading);

        // Play cheering/clapping reaction (auto-fades out when done)
        SpectatorSlot& slot = gShow.spectators[gShow.spectatorCount];
        slot.ped = ped;
        slot.blockIdx = -1;

        bool reacted = false;
        if (rand() % 2 == 0)
            reacted = PlaySmoothOneShot(ped, "dancing", "bd_clap", 4.0f, &slot.blockIdx);
        if (!reacted)
            reacted = PlaySmoothOneShot(ped, "on_lookers", "wave_loop", 4.0f, &slot.blockIdx);
        if (!reacted)
            reacted = PlaySmoothOneShot(ped, "ped", "IDLE_chat", 4.0f, &slot.blockIdx);

        if (reacted) {
            gShow.spectatorCount++;
        }
    }
}

// =========================================================
// Start & Update Parkour Chain
// =========================================================
static bool StartParkourShow(void* player, void* performer, uint32_t now) {
    // Pick eligible combo (not repeated immediately)
    int eligible[8];
    int eligCount = 0;
    for (int i = 0; i < kComboCount; ++i) {
        if (i == gLastComboIdx && kComboCount > 1) continue;
        if (gComboLastUsed[i] != 0 && (now - gComboLastUsed[i]) < (uint32_t)(gCfg.comboCooldownSec * 1000))
            continue;
        eligible[eligCount++] = i;
    }
    if (eligCount == 0) return false;

    int chosenIdx = eligible[rand() % eligCount];
    const ParkourCombo& combo = kCombos[chosenIdx];

    gShow.active = true;
    gShow.performer = performer;
    gShow.comboIdx = chosenIdx;
    gShow.currentStep = 0;
    gShow.stepStartMs = now;
    gShow.parkourBlockIdx = -1;
    gShow.spectatorCount = 0;

    // Blend smoothly from normal walk (blendDelta = 6.0f) into step 0
    if (!PlaySmoothOneShot(performer, "parkour", combo.steps[0].animName, 6.0f, &gShow.parkourBlockIdx)) {
        gShow.active = false;
        gShow.performer = nullptr;
        return false;
    }

    gLastComboIdx = chosenIdx;
    gComboLastUsed[chosenIdx] = now;

    CVector perfPos = GetEntityPos(performer);
    GatherSpectators(player, performer, perfPos);

    LogMsg("[SHOW START] %s | Step 1/%d: %s (%ums) | ModelID=%u | Spectators=%d",
           combo.name, combo.stepCount, combo.steps[0].animName, combo.steps[0].durationMs,
           (unsigned)GetEntityModelId(performer), gShow.spectatorCount);
    return true;
}

static void UpdateParkourShow(const CVector& playerPos, uint32_t now) {
    if (!gShow.active) return;

    if (!gShow.performer || GetPedHealth(gShow.performer) <= 10.0f) {
        EndParkourShow("Performer invalid/dead");
        return;
    }

    CVector perfPos = GetEntityPos(gShow.performer);
    if (Dist2D(perfPos, playerPos) > gCfg.cleanupDist) {
        EndParkourShow("Player moved away");
        return;
    }

    const ParkourCombo& combo = kCombos[gShow.comboIdx];
    const AnimStep& cur = combo.steps[gShow.currentStep];
    uint32_t elapsed = now - gShow.stepStartMs;

    // Apply gentle forward momentum for airborne flips/rolls so ped doesn't flip in place
    if (cur.forwardPush != 0.0f) {
        float h = GetEntityHeading(gShow.performer);
        CVector* vel = GetEntityVelocity(gShow.performer);
        vel->x = -sinf(h) * cur.forwardPush;
        vel->y =  cosf(h) * cur.forwardPush;
    }

    // Keep spectators facing performer while watching
    for (int i = 0; i < gShow.spectatorCount; ++i) {
        void* sp = gShow.spectators[i].ped;
        if (!sp || GetPedHealth(sp) <= 10.0f) continue;
        CVector sPos = GetEntityPos(sp);
        CVector* sVel = GetEntityVelocity(sp);
        sVel->x = 0.0f;
        sVel->y = 0.0f;
        SetEntityHeading(sp, atan2f(-(perfPos.x - sPos.x), (perfPos.y - sPos.y)));
    }

    // Transition to next step slightly before clip end (60ms overlap) for seamless keyframe blend
    uint32_t triggerMs = (cur.durationMs > 80) ? (cur.durationMs - 60) : cur.durationMs;
    if (elapsed >= triggerMs) {
        int nextStep = gShow.currentStep + 1;
        if (nextStep < combo.stepCount && combo.steps[nextStep].animName != nullptr) {
            gShow.currentStep = nextStep;
            gShow.stepStartMs = now;
            PlaySmoothOneShot(gShow.performer, "parkour", combo.steps[nextStep].animName, 8.0f, &gShow.parkourBlockIdx);
            LogMsg("[SHOW STEP] %s -> Step %d/%d: %s (%ums)",
                   combo.name, nextStep + 1, combo.stepCount,
                   combo.steps[nextStep].animName, combo.steps[nextStep].durationMs);
        } else {
            // Final step finished -> ANIM_FADEOUT_WHENDONE (0x0C) hands control back to normal walk!
            EndParkourShow("Completed naturally -> Resumed walk");
        }
    }
}

// =========================================================
// Main Loop Hook (CGame::Process)
// =========================================================
static uint32_t gLastTickMs = 0;

DECL_HOOKv(GameProcess) {
    GameProcess();

    if (!gCfg.enabled || !pTimeMs || !FindPlayerPed) return;
    uint32_t now = *pTimeMs;
    if (now < 8000) return;

    if (!gWhitelistLoaded) {
        LoadModelWhitelistOnce();
    }

    // Update at ~20Hz (every 50ms) so exact millisecond step transitions never miss a frame
    if (now - gLastTickMs < 50) return;
    gLastTickMs = now;

    void* player = FindPlayerPed(-1);
    if (!player) return;
    CVector playerPos = GetEntityPos(player);

    // Pre-stream parkour.ifp silently in background so first stunt is instant
    EnsureBlockLoaded("parkour", nullptr);

    if (gShow.active) {
        UpdateParkourShow(playerPos, now);
        return;
    }

    if (now < gNextGlobalTime) return;

    void* performer = FindWalkingPerformer(player, playerPos);
    if (!performer) return;

    if (StartParkourShow(player, performer, now)) {
        int gapSec = RandRange(gCfg.globalCooldownMinSec, gCfg.globalCooldownMaxSec);
        gNextGlobalTime = now + (uint32_t)(gapSec * 1000);
    }
}

// =========================================================
// Config & Entry Point
// =========================================================
static void LoadConfig() {
    cfg = new Config("AliveWorld");
    gCfg.enabled              = cfg->GetBool("General", "Enabled", true);
    gCfg.enableLogging        = cfg->GetBool("General", "EnableLogging", true);

    gCfg.useModelWhitelist    = cfg->GetBool("Whitelist", "UseModelWhitelist", true);
    const char* wf            = cfg->GetString("Whitelist", "ModelWhitelistFile", "alive_peds.txt");
    if (wf && wf[0]) {
        snprintf(gCfg.whitelistFile, sizeof(gCfg.whitelistFile), "%s", wf);
    }

    gCfg.globalCooldownMinSec = cfg->GetInt("ParkourTest", "GlobalCooldownMinSec", 15);
    gCfg.globalCooldownMaxSec = cfg->GetInt("ParkourTest", "GlobalCooldownMaxSec", 30);
    gCfg.comboCooldownSec     = cfg->GetInt("ParkourTest", "SameComboCooldownSec", 45);
    gCfg.requireWalkingPed    = cfg->GetBool("ParkourTest", "RequireWalkingPed", true);
    gCfg.enableSpectators     = cfg->GetBool("ParkourTest", "EnableSpectators", true);
    gCfg.maxSpectators        = cfg->GetInt("ParkourTest", "MaxSpectators", 2);

    gCfg.ifpBaseId            = cfg->GetInt("Advanced", "IfpBaseId", 25575);
    gCfg.pedStride            = cfg->GetInt("Advanced", "PedStride", 0x7A4);
    cfg->Save();
}

extern "C" void OnModLoad() {
    srand((unsigned int)time(nullptr));
    LoadConfig();

    char logPath[256];
    snprintf(logPath, sizeof(logPath), "%s/AliveWorld.log", aml->GetConfigPath());
    gLogFile = fopen(logPath, "w");
    LogMsg("=== AliveWorld v1.2.0-Phase1 (Parkour + Spectators Test) ===");

    pGTASA = aml->GetLib("libGTASA.so");
    hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!pGTASA || !hGTASA) {
        LogMsg("[ERROR] libGTASA.so not found!");
        return;
    }

    SET_TO(pTimeMs,            aml->GetSym(hGTASA, "_ZN6CTimer22m_snTimeInMillisecondsE"));
    SET_TO(ppPedPool,          aml->GetSym(hGTASA, "_ZN6CPools11ms_pPedPoolE"));
    SET_TO(FindPlayerPed,      aml->GetSym(hGTASA, "_Z13FindPlayerPedi"));
    SET_TO(GetModelInfoByName, aml->GetSym(hGTASA, "_ZN10CModelInfo12GetModelInfoEPKcPi"));
    SET_TO(GetAnimBlock,       aml->GetSym(hGTASA, "_ZN12CAnimManager17GetAnimationBlockEPKc"));
    SET_TO(GetAnimBlockIndex,  aml->GetSym(hGTASA, "_ZN12CAnimManager22GetAnimationBlockIndexEPKc"));
    SET_TO(GetAnimation,       aml->GetSym(hGTASA, "_ZN12CAnimManager12GetAnimationEPKcPK10CAnimBlock"));
    SET_TO(BlendAnimHier,      aml->GetSym(hGTASA, "_ZN12CAnimManager14BlendAnimationEP7RpClumpP19CAnimBlendHierarchyif"));
    SET_TO(AddAnimBlockRef,    aml->GetSym(hGTASA, "_ZN12CAnimManager15AddAnimBlockRefEi"));
    SET_TO(RemoveAnimBlockRef, aml->GetSym(hGTASA, "_ZN12CAnimManager18RemoveAnimBlockRefEi"));
    SET_TO(RequestModel,       aml->GetSym(hGTASA, "_ZN10CStreaming12RequestModelEii"));
    SET_TO(SetModelIsDeletable,aml->GetSym(hGTASA, "_ZN10CStreaming19SetModelIsDeletableEi"));

    void* symGameProcess = aml->GetSym(hGTASA, "_ZN5CGame7ProcessEv");
    if (symGameProcess) {
        HOOK(GameProcess, symGameProcess);
        LogMsg("[OK] Hooked CGame::Process | Ready for Parkour Phase-1 Test");
    } else {
        LogMsg("[ERROR] Could not resolve _ZN5CGame7ProcessEv");
    }
}
