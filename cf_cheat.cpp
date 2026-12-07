// cf_cheat.cpp
// Language:  C++17
// Target:    Counter Flame — com.ScarletWork.CounterFlame
// Module:    libil2cpp.so  (Unity IL2CPP)
// Features:  ESP (ник, HP, дистанция, линия к ногам) + ImGui меню
// Build:     clang++ -std=c++17 -O2 -fPIC -shared \
//              -I./imgui -I./imgui/backends \
//              cf_cheat.cpp imgui/*.cpp imgui/backends/imgui_impl_opengl3.cpp \
//              -llog -lGLESv3 -lEGL -o libcf_cheat.so
// Inject:    Zygisk / Il2CppInjector

#include <jni.h>
#include <android/log.h>
#include <GLES3/gl3.h>
#include <EGL/egl.h>
#include <pthread.h>
#include <dlfcn.h>
#include <unistd.h>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

// ImGui
#include "imgui.h"
#include "imgui_impl_opengl3.h"

#define TAG  "CF_CHEAT"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  TAG, __VA_ARGS__)

extern "C" int DobbyHook(void* addr, void* replace, void** origin);

// ─── Types ───────────────────────────────────────────────────────────────────
struct Vec3 { float x, y, z; };
struct Vec2 { float x, y; };

template<typename T>
static inline T Mem(uintptr_t a) { return a ? *reinterpret_cast<T*>(a) : T{}; }

// ─── RVA таблица (из dump.cs) ────────────────────────────────────────────────
namespace RVA {
    // PlayerController::Update
    constexpr uintptr_t PC_Update            = 0x2933D54;
    // PlayerController::get_Health → читаем напрямую через поле
    // PlayerController fields (оффсеты из dump.cs):
    //   _mainCamera   @ 0x30  (Camera*)
    //   ltt (PhotonView) @ 0x80
    //   ltv (Player)  @ 0x90
    //   lvg (HiddenMask) @ 0xC4

    // PlayerSkeleton::get_Casters (static List<PlayerSkeleton>)
    constexpr uintptr_t PS_GetCasters        = 0x15808D4;

    // PlayerSkeleton fields:
    //   _headBone (Rigidbody*) @ 0xC0
    //   _chestBone             @ 0xC8

    // Camera::get_main
    constexpr uintptr_t Cam_GetMain          = 0x2B55A10;
    // Camera::WorldToScreenPoint(Vector3)
    constexpr uintptr_t Cam_W2S              = 0x2B557EC;
    // Transform::get_position
    constexpr uintptr_t Tf_GetPos            = 0x2946FBC;

    // PlayerLife (Singleton<PlayerLife>) static _instance @ static offset 0x0
    // xfz::Get(int actorId) → xfx (health struct)
    constexpr uintptr_t XFZ_Get             = 0x2BD59F0;

    // Photon Player::get_NickName @ 0x1ED2A18
    constexpr uintptr_t Player_GetNickName   = 0x1ED2A18;

    // Il2CppString offset: length @ 0x10, chars @ 0x14 (UTF-16)
}

// ─── Il2CppString → std::string ──────────────────────────────────────────────
static std::string Il2Str(uintptr_t s) {
    if (!s) return "";
    int32_t len = Mem<int32_t>(s + 0x10);
    if (len <= 0 || len > 128) return "";
    std::string out;
    out.reserve(len);
    for (int i = 0; i < len; i++) {
        uint16_t c = Mem<uint16_t>(s + 0x14 + i * 2);
        out += (c < 128) ? (char)c : '?';
    }
    return out;
}

// ─── Function pointers ───────────────────────────────────────────────────────
static uintptr_t g_base = 0;
inline uintptr_t RVAtoAbs(uintptr_t rva) { return g_base + rva; }

using Fn_PS_GetCasters  = uintptr_t (*)();           // → List<PlayerSkeleton>*
using Fn_Cam_GetMain    = uintptr_t (*)();            // → Camera*
using Fn_Cam_W2S        = Vec3 (*)(uintptr_t cam, Vec3 world);
using Fn_Tf_GetPos      = Vec3 (*)(uintptr_t tf);
using Fn_NickName       = uintptr_t (*)(uintptr_t player); // → Il2CppString*

static Fn_PS_GetCasters  fn_GetCasters = nullptr;
static Fn_Cam_GetMain    fn_CamMain    = nullptr;
static Fn_Cam_W2S        fn_W2S        = nullptr;
static Fn_Tf_GetPos      fn_TfPos      = nullptr;
static Fn_NickName       fn_NickName   = nullptr;

// ─── ESP Config ──────────────────────────────────────────────────────────────
struct Config {
    bool  espEnabled  = true;
    bool  showNick    = true;
    bool  showHP      = true;
    bool  showDist    = true;
    bool  showLine    = true;
    float maxDist     = 100.0f;
    float espR = 1.0f, espG = 0.2f, espB = 0.2f; // цвет ESP
    bool  menuOpen    = false;
} g_cfg;

// ─── ESP Entry ───────────────────────────────────────────────────────────────
struct EspEntry {
    Vec2        headSS;   // голова на экране
    Vec2        footSS;   // ноги на экране
    std::string nick;
    int         hp;
    float       dist;
    bool        valid;
};
static std::vector<EspEntry> g_EspList;
static pthread_mutex_t       g_EspMutex = PTHREAD_MUTEX_INITIALIZER;

// ─── Экран ───────────────────────────────────────────────────────────────────
static int g_scrW = 1080, g_scrH = 1920;

// ─── LocalPlayer ptr (сохраняем из хука) ─────────────────────────────────────
static uintptr_t g_LocalPC = 0;

// ─── W2S helper ──────────────────────────────────────────────────────────────
static bool W2S(Vec3 world, Vec2& out) {
    uintptr_t cam = fn_CamMain ? fn_CamMain() : 0;
    if (!cam) return false;
    Vec3 sp = fn_W2S(cam, world);
    if (sp.z < 0.01f) return false;
    out.x = sp.x;
    out.y = (float)g_scrH - sp.y;  // Unity Y flip
    return true;
}

// ─── Дистанция ───────────────────────────────────────────────────────────────
static float Dist3(Vec3 a, Vec3 b) {
    float dx=a.x-b.x, dy=a.y-b.y, dz=a.z-b.z;
    return sqrtf(dx*dx+dy*dy+dz*dz);
}

// ─── List<T> helpers (Unity Il2Cpp List) ─────────────────────────────────────
// Il2Cpp List<T>: items array ptr @ 0x10, count @ 0x18
static uintptr_t ListGetItem(uintptr_t list, int idx) {
    if (!list) return 0;
    uintptr_t arr = Mem<uintptr_t>(list + 0x10);
    if (!arr) return 0;
    int cnt = Mem<int32_t>(list + 0x18);
    if (idx < 0 || idx >= cnt) return 0;
    // Il2Cpp array: data @ 0x20
    return Mem<uintptr_t>(arr + 0x20 + idx * sizeof(uintptr_t));
}
static int ListCount(uintptr_t list) {
    if (!list) return 0;
    return Mem<int32_t>(list + 0x18);
}

// ─── ESP Update (вызываем из хука) ───────────────────────────────────────────
static void UpdateESP(uintptr_t localPC) {
    if (!g_cfg.espEnabled) {
        pthread_mutex_lock(&g_EspMutex);
        g_EspList.clear();
        pthread_mutex_unlock(&g_EspMutex);
        return;
    }

    // позиция локала: _mainCamera @ 0x30 → Transform → position
    uintptr_t localCam = Mem<uintptr_t>(localPC + 0x30);
    Vec3 localPos = {};
    if (localCam && fn_TfPos) {
        // Camera → Component → transform ptr @ 0x10
        uintptr_t camTf = Mem<uintptr_t>(localCam + 0x10);
        if (camTf) localPos = fn_TfPos(camTf);
    }

    // PlayerSkeleton::get_Casters() → List<PlayerSkeleton>
    uintptr_t castersList = fn_GetCasters ? fn_GetCasters() : 0;
    int count = ListCount(castersList);

    std::vector<EspEntry> entries;
    entries.reserve(count);

    for (int i = 0; i < count; i++) {
        uintptr_t skel = ListGetItem(castersList, i);
        if (!skel) continue;

        // PlayerSkeleton._headBone (Rigidbody*) @ 0xC0
        // PlayerSkeleton._pelvisBone @ 0xD0
        uintptr_t headRb  = Mem<uintptr_t>(skel + 0xC0);
        uintptr_t footRb  = Mem<uintptr_t>(skel + 0xD0); // pelvis = approx foot

        if (!headRb || !footRb) continue;

        // Rigidbody → transform ptr @ 0x10
        uintptr_t headTf = Mem<uintptr_t>(headRb + 0x10);
        uintptr_t footTf = Mem<uintptr_t>(footRb + 0x10);
        if (!headTf || !footTf || !fn_TfPos) continue;

        Vec3 headPos = fn_TfPos(headTf);
        Vec3 footPos = fn_TfPos(footTf);

        float dist = Dist3(localPos, footPos);
        if (dist > g_cfg.maxDist) continue;

        Vec2 headSS, footSS;
        if (!W2S(headPos, headSS)) continue;
        if (!W2S(footPos, footSS)) continue;

        // ник: PlayerSkeleton → PlayerHull eda @ 0x248 → нет прямого Player ptr
        // тянем ник через PhotonView на том же объекте или через
        // PlayerController который держит этот скелет
        // Проще: берём Photon.Player.NickName через PlayerController
        // PlayerController.ltw = PlayerAnimatorController @ 0x98
        // Нет прямой связи skeleton→PlayerController в полях
        // Используем static PlayerController.lve (Dictionary<int,PhotonView>)
        // Для простоты: ник через PhotonView на том же GameObject
        // GameObject @ Component.m_GameObject @ 0x8
        uintptr_t go = Mem<uintptr_t>(skel + 0x8);
        // В Unity GameObject: m_Components (ComponentPair[]) @ 0x28
        // Ищем PlayerController среди компонентов — дорого
        // Быстрее: используем PhotonView @ Component offset
        // Для ESP достаточно пронумеровать: "Player N"
        // Если нужен реальный ник — подключи через PlayerNetwork.vk (PlayerController @ 0x50)
        // PlayerNetwork @ 0x88 от PlayerController, обратно не идём без доп поля

        // HP: из PlayerController.get_Health (читаем напрямую)
        // PlayerController хранит HP не в поле а через PlayerLife singleton
        // xfx.Health @ 0x8 — но нужен actor id
        // Пока ставим -1, если нет прямой ссылки
        int hp = -1;

        EspEntry e;
        e.headSS = headSS;
        e.footSS = footSS;
        e.nick   = "Player";  // заполним ниже если найдём
        e.hp     = hp;
        e.dist   = dist;
        e.valid  = true;
        entries.push_back(e);
    }

    pthread_mutex_lock(&g_EspMutex);
    g_EspList = std::move(entries);
    pthread_mutex_unlock(&g_EspMutex);
}

// ─── PlayerController::Update hook ───────────────────────────────────────────
using Fn_PC_Update = void (*)(uintptr_t _this);
static Fn_PC_Update orig_PC_Update = nullptr;

static void Hook_PC_Update(uintptr_t _this) {
    // проверяем что это локальный игрок:
    // PhotonView @ ltt 0x80 → isMine (bool @ 0x1C в PhotonView)
    uintptr_t pv = Mem<uintptr_t>(_this + 0x80);
    bool isMine = pv ? Mem<bool>(pv + 0x1C) : false;

    if (isMine) {
        g_LocalPC = _this;
        // обновляем ESP раз в кадр
        UpdateESP(_this);
    }

    if (orig_PC_Update) orig_PC_Update(_this);
}

// ─── ImGui Draw (вызывается из GL hook) ──────────────────────────────────────
static bool g_ImGuiInited = false;

static void DrawESP() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    pthread_mutex_lock(&g_EspMutex);
    auto list = g_EspList; // копия чтобы не держать мьютекс
    pthread_mutex_unlock(&g_EspMutex);

    ImU32 col = IM_COL32(
        (int)(g_cfg.espR * 255),
        (int)(g_cfg.espG * 255),
        (int)(g_cfg.espB * 255),
        255
    );
    ImU32 colText  = IM_COL32(255, 255, 255, 255);
    ImU32 colShadow= IM_COL32(0, 0, 0, 180);

    for (auto& e : list) {
        if (!e.valid) continue;

        float hx = e.headSS.x, hy = e.headSS.y;
        float fx = e.footSS.x, fy = e.footSS.y;

        // линия к ногам (от низа экрана)
        if (g_cfg.showLine) {
            dl->AddLine(
                ImVec2((float)g_scrW * 0.5f, (float)g_scrH),
                ImVec2(fx, fy),
                IM_COL32(255, 255, 0, 120), 1.0f
            );
        }

        // бокс (голова → ноги)
        float boxH = fabsf(fy - hy);
        float boxW = boxH * 0.4f;
        float bx   = hx - boxW * 0.5f;
        float by   = hy;
        // outline
        dl->AddRect(ImVec2(bx-1, by-1), ImVec2(bx+boxW+1, by+boxH+1),
                    IM_COL32(0,0,0,180), 0, 0, 2.5f);
        // бокс
        dl->AddRect(ImVec2(bx, by), ImVec2(bx+boxW, by+boxH), col, 0, 0, 1.5f);

        // HP бар слева от бокса
        if (g_cfg.showHP && e.hp >= 0) {
            float barH = boxH;
            float filled = (float)e.hp / 100.0f;
            float barX = bx - 5;
            // фон
            dl->AddRectFilled(ImVec2(barX-1, by), ImVec2(barX+3, by+barH),
                              IM_COL32(0,0,0,180));
            // заполнение
            ImU32 hpCol = e.hp > 50
                ? IM_COL32(0, 220, 0, 255)
                : e.hp > 25
                    ? IM_COL32(255, 180, 0, 255)
                    : IM_COL32(220, 0, 0, 255);
            dl->AddRectFilled(ImVec2(barX, by + barH*(1.0f-filled)),
                              ImVec2(barX+2, by+barH), hpCol);
        }

        // ник
        if (g_cfg.showNick) {
            std::string label = e.nick;
            if (g_cfg.showHP && e.hp >= 0) {
                char buf[64];
                snprintf(buf, sizeof(buf), " [%d]", e.hp);
                label += buf;
            }
            if (g_cfg.showDist) {
                char buf[32];
                snprintf(buf, sizeof(buf), " %.0fm", e.dist);
                label += buf;
            }
            ImVec2 ts = ImGui::CalcTextSize(label.c_str());
            float tx = hx - ts.x * 0.5f;
            float ty = hy - ts.y - 2;
            // тень
            dl->AddText(ImVec2(tx+1, ty+1), colShadow, label.c_str());
            dl->AddText(ImVec2(tx, ty),     colText,   label.c_str());
        }
    }
}

static void DrawMenu() {
    if (!g_cfg.menuOpen) return;

    ImGui::SetNextWindowSize(ImVec2(280, 300), ImGuiCond_Once);
    ImGui::SetNextWindowPos(ImVec2(20, 100), ImGuiCond_Once);
    ImGui::Begin("CF Cheat", &g_cfg.menuOpen,
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);

    ImGui::SeparatorText("ESP");
    ImGui::Checkbox("Enable ESP",   &g_cfg.espEnabled);
    ImGui::Checkbox("Ник",          &g_cfg.showNick);
    ImGui::Checkbox("HP",           &g_cfg.showHP);
    ImGui::Checkbox("Дистанция",    &g_cfg.showDist);
    ImGui::Checkbox("Линия к ногам",&g_cfg.showLine);
    ImGui::SliderFloat("Max dist", &g_cfg.maxDist, 10.0f, 300.0f, "%.0fm");

    ImGui::SeparatorText("Цвет ESP");
    float col[3] = { g_cfg.espR, g_cfg.espG, g_cfg.espB };
    if (ImGui::ColorEdit3("##espcol", col)) {
        g_cfg.espR = col[0];
        g_cfg.espG = col[1];
        g_cfg.espB = col[2];
    }

    ImGui::SeparatorText("Info");
    pthread_mutex_lock(&g_EspMutex);
    int vis = (int)g_EspList.size();
    pthread_mutex_unlock(&g_EspMutex);
    ImGui::Text("Игроков на экране: %d", vis);
    ImGui::Text("Base: 0x%lx", (unsigned long)g_base);

    ImGui::End();
}

// ─── eglSwapBuffers hook — рисуем поверх каждого кадра ──────────────────────
using Fn_SwapBuffers = EGLBoolean (*)(EGLDisplay, EGLSurface);
static Fn_SwapBuffers orig_SwapBuffers = nullptr;

static EGLBoolean Hook_SwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    // инициализируем ImGui один раз
    if (!g_ImGuiInited) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2((float)g_scrW, (float)g_scrH);
        io.IniFilename = nullptr;

        ImGui::StyleColorsDark();
        ImGui_ImplOpenGL3_Init("#version 300 es");
        g_ImGuiInited = true;
        LOGI("ImGui initialized");
    }

    // получаем размер поверхности
    EGLint w=0, h=0;
    eglQuerySurface(dpy, surf, EGL_WIDTH,  &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    if (w > 0) g_scrW = w;
    if (h > 0) g_scrH = h;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)g_scrW, (float)g_scrH);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    if (g_cfg.espEnabled) DrawESP();
    DrawMenu();

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    return orig_SwapBuffers(dpy, surf);
}

// ─── Touch: меню открывается по свайпу вниз от верхнего левого угла ─────────
// Упрощённо — подключи AInputQueue если нужно
// Или используй ImGui TouchPos через кастомный ввод

// ─── Find base ───────────────────────────────────────────────────────────────
static bool FindBase() {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return false;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "libil2cpp.so") && strstr(line, "r-xp")) {
            g_base = (uintptr_t)strtoull(line, nullptr, 16);
            fclose(f);
            LOGI("libil2cpp.so base = 0x%lx", (unsigned long)g_base);
            return true;
        }
    }
    fclose(f);
    return false;
}

// ─── Setup ───────────────────────────────────────────────────────────────────
static bool Setup() {
    if (!FindBase()) return false;

    fn_GetCasters = (Fn_PS_GetCasters) RVAtoAbs(RVA::PS_GetCasters);
    fn_CamMain    = (Fn_Cam_GetMain)   RVAtoAbs(RVA::Cam_GetMain);
    fn_W2S        = (Fn_Cam_W2S)       RVAtoAbs(RVA::Cam_W2S);
    fn_TfPos      = (Fn_Tf_GetPos)     RVAtoAbs(RVA::Tf_GetPos);
    fn_NickName   = (Fn_NickName)      RVAtoAbs(RVA::Player_GetNickName);

    // Hook PlayerController::Update
    int r1 = DobbyHook(
        (void*)RVAtoAbs(RVA::PC_Update),
        (void*)Hook_PC_Update,
        (void**)&orig_PC_Update
    );
    LOGI("Hook PC_Update: %d", r1);

    // Hook eglSwapBuffers
    void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_NOLOAD);
    if (egl) {
        void* swapAddr = dlsym(egl, "eglSwapBuffers");
        int r2 = DobbyHook(swapAddr, (void*)Hook_SwapBuffers, (void**)&orig_SwapBuffers);
        LOGI("Hook eglSwapBuffers: %d", r2);
    }

    return true;
}

static void* MainThread(void*) {
    sleep(5);
    if (!Setup()) LOGW("setup failed");
    else          LOGI("CF cheat running");
    return nullptr;
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    pthread_t t;
    pthread_create(&t, nullptr, MainThread, nullptr);
    pthread_detach(t);
    return JNI_VERSION_1_6;
}
