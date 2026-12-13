/* ai_gore.h -- null-goreGraph guards and AI_MONSTER_GENERIC gore initialization across
 * single-player and Co-op host/joiner Play.
 *
 * Build 13954591 root causes (Vulkan and OpenGL):
 * 1. idAI2::GetGoreComponent (vtable +0x6E0, VK 0x1404252E0 / GL 0x140424340) returns the embedded
 *    subobject &ai->goreComponent (ai + 0x2B3D8), which is never NULL even when goreComponent.goreGraph
 *    (+0x630) is NULL. While idGoreComponent::Serialize (VK 0x140901660 / GL 0x140900690) guards
 *    goreGraph != NULL before calling idDeclGoreContainer::GetSubGraphIndex (VK 0x141690E00 /
 *    GL 0x141691D00), idClientGameMsg_AIKilled::Serialize (VK 0x140B3C210 / GL 0x140B3B820) tests only
 *    gore != NULL and passes gore->goreGraph (NULL) into GetSubGraphIndex on both the Co-op host
 *    (write) and the Co-op joiner (read, before reading msg + 0x6B0 from the bitstream), faulting at
 *    0x0000000000000070. Two sibling paths -- idDeclGoreContainer::FindGoreNode (VK 0x1416909E0 /
 *    GL 0x1416918E0, called by idGoreComponent::FindWoundForNode) and
 *    idGoreComponent::SpawnRandomBloodPool (VK 0x1408F9FD0 / GL 0x1408F9000) -- likewise dereference
 *    a NULL goreGraph (+0x70 and +0x120).
 * 2. idAI2::Spawn (VK 0x14042A0A0 / GL 0x1404292F0) skips idGoreComponent::Init whenever
 *    behaviorDecl->monsterType == AI_MONSTER_GENERIC (1). Initializing goreComponent at the end of
 *    idAI2::Spawn whenever a generic demon carries a non-NULL goreGraph gives custom demons working
 *    living wounds and full-body gibs across Co-op host, Co-op joiner, and non-scripted enemy mods. */
#ifndef SNAPMAP_PLUS_AI_GORE_H
#define SNAPMAP_PLUS_AI_GORE_H

#include <stddef.h>
#include <stdint.h>
#include "signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Build 13954591 struct and instruction offsets verified on Vulkan and OpenGL. */
#define SH_AG_AI_DAMAGE_OFF         0x4E08u
#define SH_AG_AI_BEHAVIOR_OFF       0xC120u
#define SH_AG_AI_GORE_OFF           0x2B3D8u
#define SH_AG_BEHAVIOR_MONSTER_OFF  0x120u
#define SH_AG_MONSTER_GENERIC       1
#define SH_AG_GORE_OWNER_OFF        0x610u
#define SH_AG_GORE_GRAPH_OFF        0x630u

/* Detour windows on Vulkan and OpenGL:
 *   GoreSubGraphIndex: 14 bytes (MOVSXD RAX,[RCX+70h]; XOR R9D,R9D; MOV R10,RCX; TEST EAX,EAX; JLE +2Eh)
 *   GoreFindNode:      15 bytes (three 5-byte register saves to [RSP+8..18h])
 *   GoreSpawnBloodPool:19 bytes (MOV [RSP+10h],RDX; PUSH RBX; SUB RSP,60h; MOV qword [RSP+20h],-2)
 *   AiSpawn:           19 bytes (MOV RAX,RSP; PUSH RBP; PUSH R12..R15; LEA RBP,[RAX-0F8h]) */
#define SH_AG_SUBGRAPH_STOLEN       14
#define SH_AG_SUBGRAPH_JCC_OFF      12
#define SH_AG_FIND_NODE_STOLEN      15
#define SH_AG_BLOOD_POOL_STOLEN     19
#define SH_AG_AI_SPAWN_STOLEN       19

/* Offsets inside AiGoreInitSite (idAI2::Spawn's stock idGoreComponent::Init call site). */
#define SH_AG_SITE_CVAR             9u
#define SH_AG_SITE_DAMAGE           37u
#define SH_AG_SITE_COMP             44u
#define SH_AG_SITE_CALL             72u

enum sh_ai_gore_sig {
    SH_AG_SIG_SUBGRAPH_INDEX = 0,
    SH_AG_SIG_FIND_NODE,
    SH_AG_SIG_BLOOD_POOL,
    SH_AG_SIG_AI_SPAWN,
    SH_AG_SIG_GORE_INIT_SITE,
    SH_AG_SIG_COUNT
};

extern const sig_entry SH_AI_GORE_SIGNATURES[];  /* enum order, NULL-terminated */

/* Pure rules (ai_gore_rule.c). */
int sh_ai_gore_has_graph(const void *gore_graph);
int sh_ai_gore_subgraph_fallback(void);
int sh_ai_gore_should_init(const void *behavior_decl, int monster_type,
                           const void *gore_graph, const void *gore_owner, int gore_cvar);

/* Boot: resolve signatures and prepare detours without committing. */
int  sh_ai_gore_install(const uint8_t *module_base);
/* Play gate (modserve_engine.c, main thread): commits detours when a Play serves mods. */
void sh_ai_gore_play_begin(void);
/* Map-load gate (main thread): disarms spawn hook and logs telemetry until the next modded Play. */
void sh_ai_gore_map_end(void);
/* Telemetry counters for the current Play. */
long sh_ai_gore_guarded_count(void);
long sh_ai_gore_inited_count(void);

#ifdef __cplusplus
}
#endif
#endif /* SNAPMAP_PLUS_AI_GORE_H */
