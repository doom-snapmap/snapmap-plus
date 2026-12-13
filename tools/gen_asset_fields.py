"""Regenerate the offline compiler's typed gameplay asset fields from the 2016 reflection export."""
import argparse
import json
import re
from collections import defaultdict
from pathlib import Path

BACKEND = Path(__file__).resolve().parents[1] / "src/backend"

# Additional inline helper structures not reached through value fields alone.
INLINE = {
    "entityDef": """idAnimatedEntity idEntityFx idEntityFxRandom idAIBehaviors idAIEditable_idAIDeath
        idAI2_idAIConstant idOutlineModel idEntityDamageComponent idGoreComponent idAnimator_AF idClipModelInfo
        trackingParmsStringPair_t idSpeaker idSyncGroup idSyncAttack idLootDropComponent idProp2 idProjectile""",
    "breakable": "idBreakableExplosion idBreakableTrail idBreakableDecal",
    "fx": "idFXSingleAction",
    "goreGraph": "idDeclGoreNode",
    "weapon": "idDeclInventory",
}

# Concrete C++ declaration classes whose names differ from generated/decls/<folder>/.
DECL_ALIASES = {
    "idMaterial": "material",
    "idSoundShader": "sound",
    "idDeclAF": "articulatedFigure",
    "idDeclAdvancedViewShake": "advancedScreenViewShake",
    "idDeclViewShake": "screenViewShake",
    "idDeclCodexEntry": "codex",
    "idDeclGoreWound": "gorewounds",
    "idDeclOutlineModel": "outlines",
    "idDeclMD6": "md6Def",
    "idDeclSyncInteraction": "syncInteractions",
    "idDeclElectricBolt": "ebolt",
    "idDeclBot": "botDef",
    "idDeclBotSkill": "botSkillDef",
    "idDeclCommodity": "commodities",
    "idDeclCommToInvTable": "commodityconversion",
    "idDeclWallet": "commodityWallet",
    "idDeclDevMenuList": "devMenuOption",
    "idDeclImpactSound": "impactSounds",
    "idDeclInventory": "inventoryItem",
    "idDeclArmorLoadout": "loadoutArmor",
    "idDeclPerk": "perks",
    "idDeclPerkGroup": "perkGroups",
    "idDeclSimpleHealthComponent": "simpleHealthComponents",
    "idDeclSnapEditorEntity": "snapEditorEntityDef",
    "idDeclSnapPropertyInspector_WeaponFilterList": "snapPropertyInspector_WeaponFilter",
    "idDeclSnapMapList": "snapTutorialMapList",
    "idDeclArmorUnlock": "unlockArmor",
    "idDeclInventoryUnlock": "unlockInventory",
    "idDeclModel": "unlockModel",
    "idDeclSnapTileUnlock": "unlockSnapTile",
    "idDeclVanityUnlock": "unlockVanity",
    "idDecl_DesignSystems_Upgrade": "designSystem_upgrades",
    "idDecl_DesignSystems_Beacon_Upgrade": "designSystem_upgrades",
    "idDecl_DesignSystems_Turret_Upgrade": "designSystem_turret_upgrades",
    "idDeclProp_PhysicsAttribs": "propAttribs",
    "idDeclProp_ArcadeModeComponent": "propArcadeMode",
    "idDeclProp_BecomeDemonComponent": "propBecomeDemon",
    "idDeclProp_BecomeDemonThinkComponent": "propBecomeDemonThink",
    "idDeclProp_Billboard": "propBillboard",
    "idDeclProp_BreakableComponent": "propBreakable",
    "idDeclProp_CoopAmmoComponent": "propCoopAmmo",
    "idDeclProp_CoopBackpackComponent": "propCoopBackpack",
    "idDeclProp_CoopRotateBobComponent": "propCoopRotateBob",
    "idDeclProp_DamageComponent": "propDamage",
    "idDeclProp_HealthComponent": "propHealth",
    "idDeclProp_IncomingDemonComponent": "propIncomingDemon",
    "idDeclProp_ItemPickupComponent": "propItem",
    "idDeclProp_MovementComponent": "propMoveable",
    "idDeclProp_StatusEffectComponent": "propStatusEffect",
    "idDeclProp_ThinkFreezeTagComponent": "propThinkFreezeTag",
    "idDeclProp_ThinkSoulDropComponent": "propThinkSoulDrop",
    "idDeclProp_UniversalAmmoComponent": "propUniversalAmmo",
    "idDeclProp_UseFreezeTagComponent": "propUseFreezeTag",
    "idDeclProp_UseSoulDropComponent": "propUseSoulDrop",
    "idDeclWeapon_ArcCannonData": "weaponDataArcCannon",
    "idDeclWeapon_ChaingunData": "weaponDataChainGun",
    "idDeclWeapon_ChainsawData": "weaponDataChainsaw",
    "idDeclWeapon_ChainsawSliceData": "weaponDataChainsawSlice",
    "idDeclWeapon_ChargeablePistolData": "weaponDataChargeablePistol",
    "idDeclWeapon_ChargeballData": "weaponDataChargeball",
    "idDeclWeapon_DoubleBarrelShotgun": "weaponDataDoubleBarrelShotgun",
    "idDeclWeapon_LightningGunData": "weaponDataLightningGun",
    "idDeclWeapon_MancubusGland": "weaponDataMancubusGland",
    "idDeclWeapon_PlasmaRifleData": "weaponDataPlasmaRifle",
    "idDeclWeapon_RailGunData": "weaponDataRailGun",
    "idDeclWeapon_SalvoCannonData": "weaponDataSalvoCannon",
    "idDeclWeapon_StaticCannonData": "weaponDataStaticCannon",
}

# Non-decl resource pointer and value-string targets.
RESOURCE_ALIASES = {
    "idmaterial2": "material",
    "identitydefref": "entityDef",
    "idrendermodel": "anyModel",
    "idstrrendermodel": "anyModel",
    "idstrrendermodel_preview": "anyModel",
    "idstrclipmodel": "cm",
    "idrendermodeldiscrete": "discreteAnimation",
    "idstaticparticlemodeldata": "staticParticleModel",
    "idswf": "swf",
    "idimage": "image",
}

POLY_NAMES = {
    "idDeclInventory": "inventory",
    "idDeclProp_UseComponent": "propUseComponent",
    "idDeclProp_ThinkComponent": "propThinkComponent",
    "idDeclProp_DamageComponent": "propDamageComponent",
    "idDeclProp_Component": "propComponent",
    "idDeclWeapon_Data": "weaponData",
    "idDecl_DesignSystems_Upgrade": "designSystemsUpgrade",
    "idDeclAIComponent": "aiComponent",
    "idDeclSnapPropertyInspector": "snapPropertyInspector",
    "idDeclSnapPropertyInspector_Bool": "snapPropertyInspectorBool",
    "idDeclSnapPropertyInspector_Color": "snapPropertyInspectorColor",
    "idDeclSnapPropertyInspector_Enum": "snapPropertyInspectorEnum",
    "idDeclSnapPropertyInspector_Float": "snapPropertyInspectorFloat",
    "idDeclSnapPropertyInspector_Int": "snapPropertyInspectorInt",
    "idDeclUnlock": "unlockDecl",
}

# Contextual fields resolved by their containing record or clip-model mode in modbundle_scan.c.
CONTEXTUAL = {"decl", "componentDecl", "animWebs", "clipModelName"}

STOP_SUPERS = {
    "idClass", "idEventReceiver", "idManagedClass", "idResource",
    "idDecl", "idDeclTypeInfo", "idGameDeclTypeInfo", "idDeclTypeInfoGraph",
}

VALUE_REF_RE = re.compile(
    r"\b(id\w+)\s*(?=\*)|\b(idEntityDefRef|idStrRenderModel_Preview|idStrRenderModel|idStrClipModel)\b"
)


def archive_decl_types():
    raw = (BACKEND / "modbundle_scan.c").read_text(encoding="utf8").split("MB_DECL_TYPES[] = {", 1)[1].split("};", 1)[0]
    return dict(re.findall(r'\{"([^"]+)","([^"]+)"\}', raw))


def field_rows_and_polys(schema):
    archive = archive_decl_types()
    structs = schema["structs"]
    by_lower = {k.lower(): k for k in structs}

    concrete_decl = {}
    for folder, typ in archive.items():
        cls = by_lower.get("iddecl" + folder)
        if cls:
            concrete_decl[cls] = typ
    for cls, typ in DECL_ALIASES.items():
        if cls in structs:
            concrete_decl[cls] = typ

    children = defaultdict(list)
    for name, st in structs.items():
        sup = st.get("super")
        if sup:
            children[sup].append(name)

    def descendants(root):
        out = set()
        stack = [root]
        while stack:
            cur = stack.pop()
            if cur in out:
                continue
            out.add(cur)
            stack.extend(children.get(cur, ()))
        return out

    def ancestors(node):
        out = []
        cur = node
        while cur and cur in structs:
            out.append(cur)
            cur = structs[cur].get("super")
        return out

    decl_set = descendants("idDecl")
    entity_set = descendants("idEntity")
    poly_table = {}

    def resolve_target(token):
        low = token.lower()
        if low in RESOURCE_ALIASES:
            return RESOURCE_ALIASES[low]
        real = by_lower.get(low)
        if not real:
            return (low.startswith("iddecl") and archive.get(low[6:])) or None
        if real in STOP_SUPERS:
            return None
        if real in decl_set:
            tset = sorted({concrete_decl[d] for d in descendants(real) if d in concrete_decl})
            if len(tset) == 1:
                return tset[0]
            if len(tset) > 1:
                pname = POLY_NAMES.get(real, "poly_" + real)
                poly_table[pname] = tset
                return pname
        return None

    owner_roots = defaultdict(set)
    owner_roots["entityDef"].update(entity_set)
    for owner, words in INLINE.items():
        for w in words.split():
            if w in structs:
                owner_roots[owner].add(w)
    for s in structs:
        if s.startswith("idDeclWeapon_"):
            owner_roots["weapon"].add(s)

    for cls, typ in concrete_decl.items():
        if typ == "entityDef":
            continue
        for anc in ancestors(cls):
            owner_roots[typ].add(anc)
            m = re.match(r"^idDeclTypeInfoGraphSingleType_(id\w+)_(id\w+)_(id\w+)_$", anc)
            if m:
                for gcls in m.groups():
                    if gcls in structs:
                        owner_roots[typ].update(descendants(gcls))
        if cls == "idDeclBotBehaviorTreeManager" and "idBotBehaviorTreeNode" in structs:
            owner_roots[typ].update(descendants("idBotBehaviorTreeNode"))

    def expand_owner_structs(roots):
        visited = set()
        queue = list(roots)
        while queue:
            cur = queue.pop()
            if cur in visited or cur not in structs:
                continue
            visited.add(cur)
            sup = structs[cur].get("super")
            if sup and sup in structs and sup not in STOP_SUPERS and sup not in visited:
                queue.append(sup)
            prefix = cur + "_"
            for s in structs:
                if s.startswith(prefix) and s not in visited and s not in decl_set and s not in entity_set:
                    queue.append(s)
            for f in structs[cur]["fields"]:
                ft = f["type"].replace("::", "_")
                for tok in re.findall(r"\b(id\w+|\w+_t)\b(?!\s*\*)", ft):
                    real = by_lower.get(tok.lower())
                    if real and real not in visited and real not in decl_set and real not in entity_set:
                        queue.append(real)
        return visited

    fields = defaultdict(set)
    for owner, roots in owner_roots.items():
        for s in expand_owner_structs(roots):
            for field in structs[s]["fields"]:
                key, typ = field["name"], field["type"]
                if key in CONTEXTUAL or (owner == "entityDef" and key == "inventoryDecl") or not re.fullmatch(r"\w+", key):
                    continue
                for ref in VALUE_REF_RE.findall(typ):
                    dest = resolve_target(ref[0] or ref[1])
                    if dest:
                        is_list = "<" in typ or "[" in typ
                        fields[owner, key, is_list].add(dest)

    used_polys = set()
    rows = []
    for (owner, key, is_list), dests in fields.items():
        d = set(dests)
        if "anyModel" in d:
            d.discard("md6Def")
            d.discard("discreteAnimation")
        expanded = {x: set(poly_table[x]) if x in poly_table else {x} for x in d}
        keep = set(d)
        for a in list(d):
            for b in list(d):
                if a != b and expanded[a] < expanded[b]:
                    keep.discard(a)
        for dst in sorted(keep):
            rows.append((owner, key, is_list, dst))
            if dst in poly_table:
                used_polys.add(dst)

    rows.sort(key=lambda row: (row[0], row[1].lower(), row[2], row[3]))
    polys = [(name, poly_table[name]) for name in sorted(used_polys)]
    return rows, polys


def component_types(enum):
    raw = (BACKEND / "modbundle_scan.c").read_text(encoding="utf8").split("MB_DECL_TYPES[] = {", 1)[1].split("};", 1)[0]
    decls = {name.lower().replace("_", ""): name for name in re.findall(r'\{"aicomponent_[^"]+","([^"]+)"\}', raw)}
    slots = [None] * enum["constants"]["AICOMPONENT_MAX"]["value"]
    for k, val in enum["constants"].items():
        index = val["value"]
        if k.startswith("AICOMPONENT_") and 0 <= index < len(slots):
            slots[index] = decls.get(k.lower().replace("_", ""))
    return slots


def render_polys(polys):
    lines = ["/* Polymorphic base declaration families from the DOOM 2016 reflection export. See tools/gen_asset_fields.py. */"]
    for name, targets in polys:
        for t in targets:
            lines.append(f'    {{"{name}", "{t}"}},')
    return "\n".join(lines) + "\n"


def migration_families(polys):
    lines = ["// Declaration families used by earlier mod migration. See tools/gen_asset_fields.py.",
             "package main", "", "var earlierDeclFamilies = map[string][]string{"]
    for name, targets in polys:
        if name in {"propUseComponent", "inventory", "snapPropertyInspector"}:
            lines.append(f'\t"{name.lower()}": {{')
            lines.extend(f'\t\t"{target.lower()}",' for target in targets)
            lines.append("\t},")
    return "\n".join(lines + ["}", ""])


def spawner_prop_bindings(schema):
    structs = schema["structs"]

    def fields(name):
        result = {}
        while name in structs:
            record = structs[name]
            for field in record["fields"]:
                result.setdefault(field["name"], field["type"])
            name = record.get("super")
        return result

    spawner = fields("idSnapMapGameEntity_Spawner")
    prop = fields("idProp2")
    rows = ["/* Spawner bindings with different storage on idProp2. See tools/gen_asset_fields.py. */"]
    for name, kind in sorted(spawner.items()):
        if prop.get(name) == kind:
            continue
        rows.append(f'    {{"{name}", NULL}},')
        for leaf, value_type in sorted(fields(kind.replace("::", "_")).items()):
            if prop.get(leaf) == value_type:
                rows.append(f'    {{"{name}.{leaf}", "{leaf}"}},')
    return "\n".join(rows) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("schema", type=Path, help="snaphak-re/reference/idlib_schema.json")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    schema = json.loads(args.schema.read_bytes())
    rows, polys = field_rows_and_polys(schema)
    lines = ["/* Typed gameplay fields from the DOOM 2016 reflection export. See tools/gen_asset_fields.py. */"]
    lines += [f'    {{"{owner}", "{key}", "{dest}", {int(array)}}},' for owner, key, array, dest in rows]
    data = "\n".join(lines) + "\n"
    enum = json.loads(args.schema.with_name("enumvals_schema.json").read_bytes())
    slots = component_types(enum)
    ids = "/* aiComponentId_t, in native array order. See tools/gen_asset_fields.py. */\n"
    ids += "".join(f'    "{slot}",\n' if slot else "    NULL,\n" for slot in slots)
    outputs = {
        BACKEND / "mod_asset_fields.inc": data,
        BACKEND / "mod_spawner_prop_fields.inc": spawner_prop_bindings(schema),
        BACKEND / "mod_ai_component_types.inc": ids,
        BACKEND / "mod_poly_decls.inc": render_polys(polys),
        BACKEND.parents[1] / "installer/earlier_decl_families.go": migration_families(polys),
    }
    if args.check:
        return int(any(not path.exists() or path.read_text(encoding="utf8") != body for path, body in outputs.items()))
    for path, body in outputs.items():
        path.write_text(body, encoding="utf8", newline="\n" if path.suffix == ".go" else None)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
