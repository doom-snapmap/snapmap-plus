/* Reviewed client bindings. Each row records module, name, function,
 * form, receiver, realm and upvalue. Keep this independent of generation.
 * Only add reads, presentation, VM-local operations or tested protocols. */

/* ai */
"script_api_ai.gen.h move_done l_move_done SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h enemy l_enemy SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h can_see l_can_see SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h angle_to l_angle_to SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h aware l_aware SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h awareness l_awareness SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h path_length l_path_length SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h can_reach l_can_reach SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h find_position l_find_position SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h trigger_pulled l_trigger_pulled SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h turn_done l_turn_done SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h weapon_ready l_weapon_ready SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h animation_fits l_anim_valid SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h firing_position l_firing_position SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h path_points l_path_points SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h spline_clear l_spline_clear SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h clear_walk_line l_clear_walk_line SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h is_on_ground l_on_ground SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h flight_traversal l_flight_traversal SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h level_flight l_level_flight SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h flight_bank l_flight_bank SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h flight_traversals_ahead l_flight_traversals_ahead SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h charge_destination l_charge_destination SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h flight_area l_flight_area SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h monster_type l_monster_type SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h muzzle_on_target l_muzzle_on_target SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h wound_hides l_wound_hides SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h wound_effect l_wound_effect SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h held l_held SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h relations l_relations SH_SCRIPT_API_METHOD SH_API_KIND_AI SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_ai.gen.h off_limits l_off_limits SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* ai body */
"script_api_ai_body.gen.h wounds_open l_wounds_open SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* ai combat */
"script_api_ai_combat.gen.h pain l_pain SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* anim body */
"script_api_anim_body.gen.h sync_partner l_sync_partner SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_body.gen.h break_constraint l_break_constraint SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_body.gen.h ragdoll_constraints l_ragdoll_constraints SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* anim combat */
"script_api_anim_combat.gen.h tag l_tag SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_combat.gen.h tag_frame l_tag_frame SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* anim channel */
"script_api_anim_channel.gen.h clip_info l_clip_info SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* anim model */
"script_api_anim_model.gen.h joints l_joints SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h joint_transform l_joint_transform SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h surfaces l_surfaces SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h is_surface_visible l_is_surface_visible SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h set_surface_visible l_set_surface_visible SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h surface_material l_surface_material SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h set_surface_material l_set_surface_material SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h damage_skin l_damage_skin SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_model.gen.h set_damage_skin l_set_damage_skin SH_SCRIPT_API_METHOD SH_API_KIND_ANIMATED SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* anim pose */
"script_api_anim_pose.gen.h joint_snapshot l_joint_snapshot SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_pose.gen.h animation_snapshot l_animation_snapshot SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_pose.gen.h pose_program l_program SH_SCRIPT_API_FIELD SH_API_NS_ANIM SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_pose.gen.h bind_pose l_bind SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_pose.gen.h unbind_pose l_unbind SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_anim_pose.gen.h is_pose_bound l_is_pose_bound SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* audio */
"script_api_audio.gen.h id l_audio_id SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h post_event l_audio_post_event SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h stop_playing l_audio_stop_playing SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h stop_all l_audio_stop_all SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_rtpc l_audio_set_rtpc SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_state l_audio_set_state SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_switch l_audio_set_switch SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h register_obj l_audio_register_obj SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h unregister_obj l_audio_unregister_obj SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_position l_audio_set_position SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h pcm_available l_audio_pcm_available SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h play_wav l_audio_play_wav SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h play_speech l_audio_play_speech SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h speak l_audio_speak SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h stop_voice l_audio_stop_voice SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h stop_all_voices l_audio_stop_all_voices SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_voice_volume l_audio_set_voice_volume SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h set_voice_pitch l_audio_set_voice_pitch SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_audio.gen.h is_voice_playing l_audio_is_voice_playing SH_SCRIPT_API_FIELD SH_API_NS_AUDIO SH_API_REALM_CLIENT SH_API_NO_UPVALUE",

/* core base */
"script_api_core_base.gen.h now sb_now SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h native sb_native SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h uses sb_uses SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h owns sb_owns SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h after sb_after SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h every sb_every SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h run sb_run SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h wait sb_wait SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_base.gen.h cancel timer_cancel SH_SCRIPT_API_FIELD SH_API_NS_TIMER SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* core event bus */
"script_api_core_event_bus.gen.h event l_on_event SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_event_bus.gen.h before_event l_on_before_event SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* core game */
"script_api_core_game.gen.h info l_event_args SH_SCRIPT_API_FIELD SH_API_NS_EVENTS SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h decl l_decl SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h get d_get SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h fields d_fields SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h name d_name SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h type d_type SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h exists d_exists SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h class d_class SH_SCRIPT_API_FIELD SH_API_NS_DECL SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_game.gen.h get l_console_get SH_SCRIPT_API_FIELD SH_API_NS_CONSOLE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_game.gen.h set l_console_set SH_SCRIPT_API_FIELD SH_API_NS_CONSOLE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_game.gen.h command l_console_command SH_SCRIPT_API_FIELD SH_API_NS_CONSOLE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_game.gen.h run l_console_run SH_SCRIPT_API_FIELD SH_API_NS_CONSOLE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_game.gen.h create_decl l_create_decl SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* core reflect */
"script_api_core_reflect.gen.h get l_get SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h get l_get SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h get l_get SH_SCRIPT_API_METHOD SH_API_KIND_VIEW SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h fields l_fields SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h fields l_fields SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h fields l_fields SH_SCRIPT_API_METHOD SH_API_KIND_VIEW SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h class l_class SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h class l_class SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h class l_class SH_SCRIPT_API_METHOD SH_API_KIND_VIEW SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h bounds l_bounds SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_reflect.gen.h enum l_enum SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* core runtime */
"script_api_core_runtime.gen.h map_start on_map_start SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h map_end on_map_end SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h add on_hook_add SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h unhook on_hook_unhook SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h list on_list SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h exists sh_script_handle_exists SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h exists sh_script_handle_exists SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h exists sh_script_handle_exists SH_SCRIPT_API_METHOD SH_API_KIND_VIEW SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_runtime.gen.h data ent_data SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* core store */
"script_api_core_store.gen.h get l_store_get SH_SCRIPT_API_FIELD SH_API_NS_STORE_SCOPE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_store.gen.h set l_store_set SH_SCRIPT_API_FIELD SH_API_NS_STORE_SCOPE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_store.gen.h remove l_store_remove SH_SCRIPT_API_FIELD SH_API_NS_STORE_SCOPE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_store.gen.h keys l_store_keys SH_SCRIPT_API_FIELD SH_API_NS_STORE_SCOPE SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_core_store.gen.h usage l_store_usage SH_SCRIPT_API_FIELD SH_API_NS_STORE_SCOPE SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* entity */
"script_api_entity.gen.h show_text l_show_text SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_entity.gen.h players l_players SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h local_player l_local_player SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_entity.gen.h position l_pos SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h yaw l_yaw SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h axis l_axis SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h velocity l_velocity SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h health l_health SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h max_health l_max_health SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h alive l_alive SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h definition l_def SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h distance l_distance SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h is_player l_is_player SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h view_angle_to l_view_angle_to SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h animation_finished l_anim_finished SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h current_animation l_anim_current SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h animation_event l_anim_event SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_entity.gen.h entities l_entities SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* game rules */
"script_api_game_rules.gen.h difficulty l_difficulty SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* net */
"script_api_net.gen.h realm l_net_realm SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h is_client l_net_is_client SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h is_host l_net_is_host SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h is_multiplayer l_net_is_multiplayer SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h peer_count l_net_peer_count SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h local_peer l_net_local_peer SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h player_peer l_net_player_peer SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_net.gen.h send l_net_send SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h on l_net_on SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h var l_net_map_var SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h on_var l_net_on_var SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h remove l_net_hook_remove SH_SCRIPT_API_FIELD SH_API_NS_NET_HOOK SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h limits l_net_limits SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h net_var l_net_var SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net.gen.h net_var l_on_net_var SH_SCRIPT_API_FIELD SH_API_NS_ON SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* net peer */
"script_api_net_peer.gen.h peers l_net_peers SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h peer l_net_peer SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h slot_player l_net_slot_player SH_SCRIPT_API_FIELD SH_API_NS_NET SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h slot l_player_slot SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h player l_peer_player SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h name l_peer_name SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h is_host l_peer_is_host SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_net_peer.gen.h index l_peer_index SH_SCRIPT_API_METHOD SH_API_KIND_PEER SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* physics bind */
"script_api_physics_bind.gen.h parent l_parent SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_bind.gen.h children l_children SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* physics world */
"script_api_physics_world.gen.h entities_near l_entities_near SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h overlap_box l_overlap_box SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h overlap_sphere l_overlap_sphere SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h sweep_capsule l_sweep_capsule SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h trace l_trace SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h sweep_body l_sweep_body SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h ground_below l_nav_ground SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h noting l_noting SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_physics_world.gen.h note l_note SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",

/* player */
"script_api_player.gen.h water_level l_water_level SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h move_type l_move_type SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h is_crouching l_is_crouching SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h is_on_ground l_is_on_ground SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h view_angles l_view_angles SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h view_kick l_view_kick SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h set_view_kick l_set_view_kick SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h third_person_anim_state l_third_person_anim_state SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h held cmd_held SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h pressed cmd_pressed SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h released cmd_released SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h set_button cmd_set_button SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h clear_button cmd_clear_button SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h clear_move cmd_clear_move SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_player.gen.h key_held cmd_key_held SH_SCRIPT_API_FIELD SH_API_NS_CMD SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* player camera */
"script_api_player_camera.gen.h third_person_body l_third_person_body SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_player_camera.gen.h set_fp_hands l_set_fp_hands SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_player_camera.gen.h set_camera l_set_camera SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_player_camera.gen.h release_camera l_release_camera SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_player_camera.gen.h fade_screen l_fade_screen SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_player_camera.gen.h fade_letterbox l_fade_letterbox SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",

/* render bind */
"script_api_render_bind.gen.h set_opacity l_set_opacity SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_render_bind.gen.h set_render_parm l_set_render_parm SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_render_bind.gen.h mirror_parent_looks l_mirror_parent_looks SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* render combat */
"script_api_render_combat.gen.h draw_beam l_draw_beam SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_render_combat.gen.h project_decal l_project_decal SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_render_combat.gen.h remove_decal l_remove_decal SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_render_combat.gen.h draw_ribbon l_draw_ribbon SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_render_combat.gen.h draw_ribbon_strip l_draw_ribbon_strip SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_render_combat.gen.h can_see_from l_can_see_from SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* snapmap */
"script_api_snapmap.gen.h timeline_elapsed l_tl_elapsed SH_SCRIPT_API_METHOD SH_API_KIND_TIMELINE SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_snapmap.gen.h map_setting l_map_setting SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* snapmap node */
"script_api_snapmap_node.gen.h node sh_script_node_lua_node SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_snapmap_node.gen.h get sh_script_node_lua_vars_get SH_SCRIPT_API_FIELD SH_API_NS_VARS SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_snapmap_node.gen.h node_props l_node_props SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",

/* ui hud */
"script_api_ui_hud.gen.h rect l_hud_rect SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h outline l_hud_outline SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h bar l_hud_bar SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h image l_hud_image SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h image_rot l_hud_image_rot SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h line l_hud_line SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h circle l_hud_circle SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h arc l_hud_arc SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h text l_hud_text SH_SCRIPT_API_FIELD SH_API_NS_HUD SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h measure_text l_hud_measure_text SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h world_to_screen l_hud_world_to_screen SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h set_stock_mask l_hud_set_stock_mask SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h hide_widget l_hud_hide_widget SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h stock_mask l_hud_stock_mask SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h set_cursor l_hud_set_cursor SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h cursor l_hud_cursor SH_SCRIPT_API_FIELD SH_API_NS_UI SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h line l_draw3d_line SH_SCRIPT_API_FIELD SH_API_NS_DRAW3D SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h box l_draw3d_box SH_SCRIPT_API_FIELD SH_API_NS_DRAW3D SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h sphere l_draw3d_sphere SH_SCRIPT_API_FIELD SH_API_NS_DRAW3D SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_ui_hud.gen.h arrow l_draw3d_arrow SH_SCRIPT_API_FIELD SH_API_NS_DRAW3D SH_API_REALM_CLIENT SH_API_NO_UPVALUE",

/* weapon */
"script_api_weapon.gen.h set_first_person_weapon_tracers l_set_first_person_weapon_tracers SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_weapon.gen.h set_weapon_spread_response l_set_weapon_spread_response SH_SCRIPT_API_GLOBAL 0 SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_weapon.gen.h active_weapon l_active_weapon SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h has_weapon l_has_weapon SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapons l_weapons SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h has_perk l_has_perk SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h perk_active l_perk_active SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h hands_play_action l_hands_play_action SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_weapon.gen.h hands_state l_hands_state SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_set_submesh l_weapon_set_submesh SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_ammo l_weapon_ammo SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_magazine l_weapon_magazine SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h retime_weapon_zoom l_retime_weapon_zoom SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_muzzle_pos l_weapon_muzzle_pos SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_state l_weapon_state SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SHARED SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_prop l_weapon_prop SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_props l_weapon_props SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_spin_impulse l_weapon_spin_impulse SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_SERVER SH_API_NO_UPVALUE",
"script_api_weapon.gen.h weapon_set_render_parm l_weapon_set_render_parm SH_SCRIPT_API_METHOD SH_API_KIND_PLAYER SH_API_REALM_CLIENT SH_API_NO_UPVALUE",

/* weapon combat */
"script_api_weapon_combat.gen.h incoming_projectiles l_incoming SH_SCRIPT_API_METHOD SH_API_KIND_ENTITY SH_API_REALM_SERVER SH_API_NO_UPVALUE",
