/* Non-server hook contracts, reviewed independently of the generated table.
 * The SnapMap action filter and wire, variable, save, restore and node input notifications are server-only.
 * Keyed input filters run on both sides. View and HUD work is local. */
{ "engine", "before_entity_sound", SH_API_REALM_CLIENT },
{ "engine", "before_weapon_sound", SH_API_REALM_SHARED },
{ "engine", "before_player_input", SH_API_REALM_SHARED },
{ "engine", "hud_paint", SH_API_REALM_CLIENT },
{ "engine", "hud_event", SH_API_REALM_CLIENT },
{ "engine", "hud_collect", SH_API_REALM_CLIENT },
{ "engine", "player_hud_changed", SH_API_REALM_CLIENT },
{ "engine", "camera", SH_API_REALM_CLIENT },
{ "engine", "player_anim", SH_API_REALM_CLIENT },
{ "engine", "before_input_event", SH_API_REALM_CLIENT },
{ "engine", "pre_tick", SH_API_REALM_SHARED },
{ "engine", "tick", SH_API_REALM_SHARED },
{ "engine", "peer_join", SH_API_REALM_SHARED },
{ "engine", "peer_leave", SH_API_REALM_SHARED },
{ "engine", "chat", SH_API_REALM_SHARED },
