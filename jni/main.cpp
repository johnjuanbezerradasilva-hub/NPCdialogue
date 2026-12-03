#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>
#include <math.h>

MYMODCFG(local.npcdialogue, NpcDialogue, 1.0, user)

#define TALK_DIST     4.5f
#define TRUCE_MS      60000
#define DIALOG_TOUT   18000

struct CVector { float x, y, z; };
typedef uint8_t (*Bool1_t)(void*);
typedef uint8_t (*Bool2_t)(void*, uint8_t);
typedef void*   (*GetPad_t)(int);
typedef int     (*GetRef_t)(void*);
typedef void*   (*GetPedH_t)(int);
typedef void    (*AddMsgQ_t)(const char*, uint16_t*, uint32_t, uint16_t, bool);
typedef void    (*Help_t)(const char*, uint16_t*, bool, bool, bool, unsigned);
typedef void*   (*FindTask_t)(void*, int);
typedef void*   (*TaskNew_t)(unsigned);
typedef void*   (*TurnFace_t)(void*, void*, float, float);
typedef void*   (*KillPed_t)(void*, void*, int, uint32_t, uint32_t, uint32_t, int);
typedef void*   (*Flee_t)(void*, void*, bool, float, int, int, float);
typedef void    (*SetTask_t)(void*, void*, int, bool);
typedef void    (*EndConv_t)();

static Bool1_t IsAlive, SprintDown, YesDown, NoDown;
static Bool2_t GetTarget;
static GetPad_t GetPad; static GetRef_t GetPedRef; static GetPedH_t GetPedH;
static AddMsgQ_t AddMsgQ; static Help_t SetHelp; static FindTask_t FindActiveTask;
static TaskNew_t TaskNew; static TurnFace_t TurnFaceC; static KillPed_t KillPedC; static Flee_t FleeC;
static SetTask_t SetTask;
static EndConv_t EndP2PConv = nullptr;
static uint32_t *g_timeMs = nullptr, g_vtHate = 0, g_vtDislike = 0;
static uint8_t** g_pedPool = nullptr;
static void** g_p2pPed = nullptr;
static int* g_p2pState = nullptr;
static uint32_t* g_p2pStart = nullptr;

static void* g_lastPlayer = nullptr;
static uint32_t g_prevT = 0, g_lastHint = 0;

static int g_dlgNpcRef = 0, g_dlgPers = 0, g_dlgStage = 0;
static uint32_t g_dlgMs = 0;
static int g_truceType = -1;
static uint32_t g_truceUntil = 0;
static bool g_previewConv = false;

static void ToW(const char* s, uint16_t* w, int mx) {
    int i = 0; for(; s[i] && i < mx - 1; ++i) w[i] = (uint16_t)(uint8_t)s[i]; w[i] = 0;
}
static void Sub(const char* txt, uint32_t ms = 3800) {
    uint16_t w[140]; ToW(txt, w, 140); AddMsgQ(nullptr, w, ms, 0, false);
}
static void Say(const char* txt, uint32_t ms = 4500) {
    uint16_t w[140]; ToW(txt, w, 140); SetHelp("NPCDLG", w, true, false, false, ms);
}
static void GetPos(void* e, CVector* o) {
    uint8_t* m = *(uint8_t**)((uint8_t*)e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)((uint8_t*)e + 4);
    o->x = p[0]; o->y = p[1]; o->z = p[2];
}
static inline int PedType(void* p) { return *(int*)((uint8_t*)p + 0x59C); }
static inline uint8_t* Veh(void* p) { return *(uint8_t**)((uint8_t*)p + 0x590); }
static void GivePrimary(void* p, void* t) {
    uint8_t* in = *(uint8_t**)((uint8_t*)p + 0x440);
    if(in && t) SetTask(in + 4, t, 3, false);
}

static void CloseDialog() {
    g_dlgNpcRef = 0; g_previewConv = false;
    if(EndP2PConv) EndP2PConv();
}

static int GetPersonality(void* npc) {
    int pt = PedType(npc);
    if(pt == 8) return 0;
    if(pt == 7 || (pt >= 9 && pt <= 16)) return 4;
    if(pt == 19 || pt == 20 || pt == 21) return 3;
    int r = GetPedRef(npc) % 3;
    return (r == 0) ? 1 : (r == 1 ? 2 : 3);
}

static uint8_t* FindTalkTarget(void* self) {
    uint8_t* pp = g_pedPool ? *g_pedPool : nullptr; if(!pp) return nullptr;
    uint8_t *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
    if(!obj || !flg || sz <= 0) return nullptr; if(sz > 140) sz = 140;

    CVector me; GetPos(self, &me);
    uint8_t* m = *(uint8_t**)((uint8_t*)self + 0x14);
    const float* fwd = m ? (const float*)(m + 0x10) : nullptr;
    uint8_t* best = nullptr; float bd2 = TALK_DIST * TALK_DIST;

    for(int i = 0; i < sz; ++i) {
        if(flg[i] & 0x80) continue;
        uint8_t* p = obj + (size_t)i * 0x7CC;
        if(p == self || Veh(p) || !IsAlive(p)) continue;
        CVector q; GetPos(p, &q);
        float dx = q.x-me.x, dy = q.y-me.y, dz = q.z-me.z, d2 = dx*dx+dy*dy+dz*dz;
        if(d2 > bd2) continue;
        if(fwd && d2 > 1.0f && (dx*fwd[0] + dy*fwd[1]) <= 0.1f * sqrtf(d2)) continue;
        bd2 = d2; best = p;
    }
    return best;
}

static void StartDialog(void* self, uint8_t* npc, uint32_t now) {
    g_dlgNpcRef = GetPedRef(npc);
    g_dlgPers = GetPersonality(npc);
    g_dlgStage = 1;
    g_dlgMs = now;
    g_previewConv = false;

    if(g_p2pPed && g_p2pState && g_p2pStart) {
        *g_p2pPed = npc; *g_p2pState = 2; *g_p2pStart = now;
    }

    void* t = TaskNew(0x80);
    if(t) { TurnFaceC(t, self, 4.0f, 0.2f); GivePrimary(npc, t); }

    if(g_dlgPers == 0)      Sub("PARCEIRO GROVE: E ai CJ! Tudo firme na quebrada?");
    else if(g_dlgPers == 1) Sub("MORADOR: Ola! Tudo tranquilo por aqui hoje?");
    else if(g_dlgPers == 2) Sub("NPC NERVOSO: Ei... nao chega muito perto, cara!");
    else if(g_dlgPers == 3) Sub("FOLGADO: Ta olhando o que, otario? Perdeu alguma coisa?");
    else                    Sub("GANGUE RIVAL: Voce ta na area errada, Grove! Fala logo!");

    Say("[POLEGAR] Amigavel  |  [CORRER] Neutro/Tregua  |  [DEDO] Rude", 6000);
}

static void HandleChoice(void* self, uint8_t* npc, int choice, uint32_t now) {
    if(g_dlgPers == 0) {
        if(choice == 1)      Sub("PARCEIRO GROVE: Isso ai mano! Grove Street pra sempre!");
        else if(choice == 2) Sub("PARCEIRO GROVE: Pode deixar, tamo de olho nos Ballas!");
        else                 Sub("PARCEIRO GROVE: Calma CJ, ta estressado hoje hein!");
        CloseDialog(); return;
    }
    if(g_dlgPers == 1) {
        if(choice == 1)      Sub("MORADOR: Valeu! Tenha um otimo dia pela cidade.");
        else if(choice == 2) Sub("MORADOR: Tudo certo, vou seguir meu caminho.");
        else {
            Sub("MORADOR: Que grosseria! To saindo fora!");
            void* t = TaskNew(0x80); if(t) { FleeC(t, self, true, 50.0f, 10000, 0, 0.0f); GivePrimary(npc, t); }
        }
        CloseDialog(); return;
    }
    if(g_dlgPers == 2) {
        if(choice == 1)      Sub("NPC NERVOSO: Ufa... achei que ia me assaltar. Valeu.");
        else if(choice == 2) Sub("NPC NERVOSO: Ta bom, ta bom, vou ficar na minha.");
        else {
            Sub("NPC NERVOSO: Socorro! Sai de perto de mim!");
            void* t = TaskNew(0x80); if(t) { FleeC(t, self, true, 60.0f, 12000, 0, 0.0f); GivePrimary(npc, t); }
        }
        CloseDialog(); return;
    }
    if(g_dlgPers == 3) {
        if(choice == 2) {
            g_truceType = PedType(npc); g_truceUntil = now + TRUCE_MS;
            Sub("FOLGADO: Hum... voce tem postura. Fica de boa ai.");
            Say("Tregua temporaria fechada (60s)!");
        } else if(choice == 1) {
            Sub("FOLGADO: Ta querendo ser simpatico? Sai andando entao.");
        } else {
            Sub("FOLGADO: Agora voce pediu, seu merda!");
            void* t = TaskNew(0x90); if(t) { KillPedC(t, self, -1, 0, 0, 0, 1); GivePrimary(npc, t); }
        }
        CloseDialog(); return;
    }

    if(g_dlgStage == 1) {
        if(choice == 2) {
            g_dlgStage = 2; g_dlgMs = now;
            Sub("GANGUE RIVAL: Tregua? Por que eu confiaria num Grove?");
            Say("[POLEGAR] Sem tiroteio hoje  |  [CORRER] Negocios primeiro  |  [DEDO] Esquece");
            return;
        }
        Sub("GANGUE RIVAL: Nao queremos papo com voce! Pega ele!");
        void* t = TaskNew(0x90); if(t) { KillPedC(t, self, -1, 0, 0, 0, 1); GivePrimary(npc, t); }
        CloseDialog(); return;
    }
    if(choice == 1 || choice == 2) {
        g_truceType = PedType(npc); g_truceUntil = now + TRUCE_MS;
        Sub("GANGUE RIVAL: Fechado. 60 segundos de paz, depois e bala.");
        Say("Tregua de paz com a gangue ativa por 60s!");
    } else {
        Sub("GANGUE RIVAL: Entao vai morrer aqui mesmo!");
        void* t = TaskNew(0x90); if(t) { KillPedC(t, self, -1, 0, 0, 0, 1); GivePrimary(npc, t); }
    }
    CloseDialog();
}

DECL_HOOK(uint8_t, AcqEvent_AffectsPed, void* self, void* ped)
{
    if(g_lastPlayer && ped && ped != g_lastPlayer && g_truceType != -1 && *g_timeMs < g_truceUntil) {
        uint32_t vt = *(uint32_t*)self;
        if((vt == g_vtHate || vt == g_vtDislike) && PedType(ped) == g_truceType) {
            if(*(void**)((uint8_t*)self + 0x0C) == g_lastPlayer) return 0;
        }
    }
    return AcqEvent_AffectsPed(self, ped);
}

DECL_HOOKv(PlayerPed_ProcessControl, void* self)
{
    PlayerPed_ProcessControl(self);
    uint32_t now = *g_timeMs;
    if(self != g_lastPlayer || now < g_prevT) {
        g_lastPlayer = self; g_prevT = now; CloseDialog(); g_truceType = -1; g_truceUntil = 0;
        return;
    }
    g_prevT = now;

    if(g_truceType != -1 && now >= g_truceUntil) {
        g_truceType = -1;
        Say("A tregua de paz terminou!");
    }

    if(g_truceType != -1 && g_pedPool && *g_pedPool) {
        uint8_t *pp = *g_pedPool, *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
        if(obj && flg && sz > 0) {
            if(sz > 140) sz = 140;
            for(int i = 0; i < sz; ++i) {
                if(flg[i] & 0x80) continue;
                uint8_t* p = obj + (size_t)i * 0x7CC;
                if(p != self && IsAlive(p) && PedType(p) == g_truceType) {
                    uint8_t* in = *(uint8_t**)(p + 0x440);
                    uint8_t* kt = in ? (uint8_t*)FindActiveTask(in + 4, 1000) : nullptr;
                    if(kt && *(void**)(kt + 0x10) == self) SetTask(in + 4, nullptr, 3, false);
                }
            }
        }
    }

    if(Veh(self)) { CloseDialog(); return; }
    void* pad = GetPad(0); if(!pad) return;

    if(g_dlgNpcRef) {
        uint8_t* npc = (uint8_t*)GetPedH(g_dlgNpcRef);
        if(!npc || !IsAlive(npc) || (now - g_dlgMs > DIALOG_TOUT)) { CloseDialog(); return; }
        CVector a, b; GetPos(self, &a); GetPos(npc, &b);
        float dx = a.x-b.x, dy = a.y-b.y;
        if(dx*dx + dy*dy > 64.0f) { CloseDialog(); return; }

        if(g_p2pPed && g_p2pState) { *g_p2pPed = npc; *g_p2pState = 2; }

        int ch = 0;
        if(YesDown(pad)) ch = 1;
        else if(SprintDown(pad)) ch = 2;
        else if(NoDown(pad)) ch = 3;
        if(ch) HandleChoice(self, npc, ch, now);
        return;
    }

    if(GetTarget(pad, false)) {
        uint8_t* npc = FindTalkTarget(self);
        if(npc) {
            if(g_p2pPed && g_p2pState && g_p2pStart) {
                *g_p2pPed = npc; *g_p2pState = 2; *g_p2pStart = now; g_previewConv = true;
            }
            if(YesDown(pad)) StartDialog(self, npc, now);
            else if(now - g_lastHint > 3500) { Say("Aperte o POLEGAR PRA CIMA para conversar."); g_lastHint = now; }
        } else if(g_previewConv) { CloseDialog(); }
    } else if(g_previewConv) {
        CloseDialog();
    }
}

#define SYM(v, t, n) if(!(v = (t)aml->GetSym(h, n))) return
extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so"); if(!h) return;
    SYM(IsAlive, Bool1_t, "_ZNK4CPed7IsAliveEv");
    SYM(GetPad, GetPad_t, "_ZN4CPad6GetPadEi");
    SYM(GetTarget, Bool2_t, "_ZN4CPad9GetTargetEb");
    SYM(SprintDown, Bool1_t, "_ZN4CPad14SprintJustDownEv");
    SYM(YesDown, Bool1_t, "_ZN4CPad23ConversationYesJustDownEv");
    SYM(NoDown, Bool1_t, "_ZN4CPad22ConversationNoJustDownEv");
    SYM(GetPedRef, GetRef_t, "_ZN6CPools9GetPedRefEP4CPed");
    SYM(GetPedH, GetPedH_t, "_ZN6CPools6GetPedEi");
    SYM(AddMsgQ, AddMsgQ_t, "_ZN9CMessages15AddMessageJumpQEPKcPtjtb");
    SYM(SetHelp, Help_t, "_ZN4CHud14SetHelpMessageEPKcPtbbbj");
    SYM(FindActiveTask, FindTask_t, "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SYM(TaskNew, TaskNew_t, "_ZN5CTasknwEj");
    SYM(TurnFaceC, TurnFace_t, "_ZN35CTaskComplexTurnToFaceEntityOrCoordC1EP7CEntityff");
    SYM(KillPedC, KillPed_t, "_ZN25CTaskComplexKillPedOnFootC1EP4CPedijjji");
    SYM(FleeC, Flee_t, "_ZN27CTaskComplexSmartFleeEntityC1EP7CEntitybfiif");
    SYM(SetTask, SetTask_t, "_ZN12CTaskManager7SetTaskEP5CTaskib");
    SYM(EndP2PConv, EndConv_t, "_ZN25CPedToPlayerConversations15EndConversationEv");
    SYM(g_timeMs, uint32_t*, "_ZN6CTimer22m_snTimeInMillisecondsE");
    SYM(g_pedPool, uint8_t**, "_ZN6CPools11ms_pPedPoolE");
    SYM(g_p2pPed, void**, "_ZN25CPedToPlayerConversations6m_pPedE");
    SYM(g_p2pState, int*, "_ZN25CPedToPlayerConversations7m_StateE");
    SYM(g_p2pStart, uint32_t*, "_ZN25CPedToPlayerConversations11m_StartTimeE");
    uint32_t vtH = (uint32_t)aml->GetSym(h, "_ZTV25CEventAcquaintancePedHate");
    uint32_t vtD = (uint32_t)aml->GetSym(h, "_ZTV28CEventAcquaintancePedDislike");
    if(!vtH || !vtD) return; g_vtHate = vtH + 8; g_vtDislike = vtD + 8;

    HOOKSYM(AcqEvent_AffectsPed, h, "_ZNK21CEventAcquaintancePed10AffectsPedEP4CPed");
    HOOKSYM(PlayerPed_ProcessControl, h, "_ZN10CPlayerPed14ProcessControlEv");
    }
