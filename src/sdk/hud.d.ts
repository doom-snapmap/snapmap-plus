// HUD values from src/sdk/api/schema.json. Run tools/gen_script_api.js to update.

/** Current local Player HUD selection. */
export interface HudConfig {
  theme: string;
  theme_key: string;
  theme_salt: string;
  crosshair: string;
  crosshair_key: string;
  crosshair_salt: string;
  crosshair_material: string;
  crosshair_size: number;
  font: string;
  font_key: string;
  font_salt: string;
}

/** Local HUD powerup. */
export interface HudPowerup {
  decl: string;
  name: string;
  icon?: string;
  is_powerup: boolean;
  remaining_ms: number;
  duration_ms: number;
  fraction: number;
  indefinite: boolean;
  paused: boolean;
}

/** Local HUD keys by color. */
export interface HudKeysByColor {
  red: number;
  green: number;
  blue: number;
  yellow: number;
  gray: number;
}

/** Local HUD security. */
export interface HudSecurity {
  blue: boolean;
  red: boolean;
  yellow: boolean;
  automap: boolean;
  show: boolean;
}

/** Local HUD keys. */
export interface HudKeys {
  cards: HudKeysByColor;
  skulls: HudKeysByColor;
  classic_flags: number;
  security: HudSecurity;
}

/** Local HUD equipment. */
export interface HudEquipment {
  available: boolean;
  decl?: string;
  name?: string;
  icon?: string;
  quick_icon?: string;
  charges: number;
  max_charges: number;
  progress: number;
  ready: boolean;
}

/** Local HUD channel. */
export interface HudChannel {
  warning: number;
  damage: number;
}

/** Local HUD channels. */
export interface HudChannels {
  fire: HudChannel;
  radiation: HudChannel;
  lava: HudChannel;
  bio: HudChannel;
  xenon: HudChannel;
}

/** Local HUD hazards. */
export interface HudHazards {
  active: boolean;
  active_type?: string;
  warning: number;
  damage: number;
  channels: HudChannels;
}

/** Local HUD damage. */
export interface HudDamage {
  seq: number;
  hp_loss: number;
  armor_loss: number;
  ouch: boolean;
  blocked: boolean;
  self_damage: boolean;
  has_yaw: boolean;
  yaw_deg: number;
  age_ms: number;
  alpha: number;
}

/** Local HUD hit confirm. */
export interface HudHitConfirm {
  active: boolean;
  critical: boolean;
  weakspot: boolean;
  headshot: boolean;
  age_ms: number;
  alpha: number;
}

/** Local HUD vitals. */
export interface HudVitals {
  health: number;
  max_health: number;
  armor: number;
  max_armor: number;
  alive: boolean;
  sprinting: boolean;
  stamina: number;
  stamina_recharging: boolean;
  jumping: boolean;
  jump_count: number;
  max_jumps: number;
  gliding: boolean;
  glide_frac: number;
  invulnerable: boolean;
  invulnerable_ms: number;
  god_mode: boolean;
  infinite_health: boolean;
  attack_held_s: number;
  powerups: HudPowerup[];
  keys: HudKeys;
  equipment: HudEquipment;
  hazards: HudHazards;
  damage_indicators: HudDamage[];
  hit_confirm: HudHitConfirm;
}

/** Local HUD slot. */
export interface HudSlot {
  slot: number;
  decl?: string;
  icon?: string;
  count: number;
  uses_ammo: boolean;
  low: boolean;
  empty: boolean;
  owned: boolean;
  equipped: boolean;
}

/** Local HUD wedge. */
export interface HudWedge {
  index: number;
  decl?: string;
  icon?: string;
  ammo: number;
  owned: boolean;
  active: boolean;
  selected: boolean;
}

/** Local HUD wheel. */
export interface HudWheel {
  open: boolean;
  page: number;
  hovered_index: number;
  hovered_decl?: string;
  wedges: HudWedge[];
}

/** Local HUD pool. */
export interface HudPool {
  count: number;
  max: number;
  owned: boolean;
}

/** Local HUD ammo. */
export interface HudAmmo {
  decl: string;
  label?: string;
  count: number;
  max: number;
}

/** Local HUD ammo pools. */
export interface HudAmmoPools {
  bullets: HudPool;
  shells: HudPool;
  rockets: HudPool;
  cells: HudPool;
  bfg: HudPool;
  fuel: HudPool;
  list: HudAmmo[];
}

/** Native weapon data before the kit merges published values. */
export interface HudWeapon {
  decl?: string;
  title?: string;
  icon?: string;
  count: number;
  max: number;
  low: boolean;
  uses_ammo: boolean;
  insufficient: boolean;
  empty: boolean;
  no_reserve: boolean;
  infinite: boolean;
  reloading: boolean;
  zoom: number;
  spread: number;
  hostile_target: boolean;
  lock_target: boolean;
  lock_frac: number;
  heat: number;
  cooling_frac: number;
  charge_frac: number;
  gauge_count: number;
  gauge_max: number;
  special_mask: number;
  mod_decl?: string;
  mod_name?: string;
  mod_icon?: string;
  slots: HudSlot[];
  wheel: HudWheel;
  ammo_pools: HudAmmoPools;
}

/** Local HUD corner. */
export interface HudCorner {
  active: boolean;
  kind: number;
  kind_name: string;
  label: string;
  value: string;
  numeric?: number;
  color: number[];
}

/** Local HUD corners. */
export interface HudCorners {
  top_left: HudCorner;
  top_right: HudCorner;
  bottom: HudCorner;
}

/** Local HUD countdown. */
export interface HudCountdown {
  active: boolean;
  kind?: string;
  remaining_ms: number;
}

/** Local HUD match. */
export interface HudMatch {
  state?: string;
  play_time_ms: number;
  par_time_ms: number;
  waiting: boolean;
  over_par: boolean;
  corners: HudCorners;
  countdown: HudCountdown;
}

/** Local HUD objective. */
export interface HudObjective {
  id: number;
  mode: string;
  text: string;
  sub_text: string;
  icon: number;
  icon_material?: string;
  color: number[];
  has_bar: boolean;
  progress: number;
  current?: number;
  goal?: number;
  remaining_ms?: number;
  formatted_value?: string;
  center_bar: boolean;
}

/** Local HUD main. */
export interface HudMain {
  active: boolean;
  id: number;
  title: string;
  sub_text: string;
  sub_count: number;
}

/** Local HUD sub. */
export interface HudSub {
  id: number;
  text: string;
  current: number;
  goal: number;
  progress: number;
  completed: boolean;
}

/** Local HUD capture. */
export interface HudCapture {
  active: boolean;
  contested: boolean;
  progress: number;
  owner_team: number;
  capturing_team: number;
}

/** Local HUD objectives. */
export interface HudObjectives {
  items: HudObjective[];
  main: HudMain;
  subs: HudSub[];
  capture: HudCapture;
}

/** Local HUD poi. */
export interface HudPoi {
  id: number;
  x: number;
  y: number;
  z: number;
  icon: number;
  icon_material?: string;
  label: string;
  color: number[];
  distance_m: number;
  show_distance: boolean;
  show_offscreen: boolean;
  visible_only: boolean;
  show_compass: boolean;
  occluded?: boolean;
  alpha: number;
}

/** Local HUD speaker. */
export interface HudSpeaker {
  entity_index: number;
  kind: string;
  label: string;
  emblem?: string;
  sound?: string;
  subtitle?: string;
  is_global: boolean;
  elapsed_ms: number;
}

/** Local HUD voice comm. */
export interface HudVoiceComm {
  active: boolean;
  speaker?: string;
  face: number;
  sound?: string;
}

/** Local HUD popup. */
export interface HudPopup {
  active: boolean;
  message: string;
  elapsed_ms: number;
  remaining_ms: number;
  duration_ms: number;
}

/** Local HUD transmission. */
export interface HudTransmission {
  active: boolean;
  speaker: string;
  face: number;
  face_name: string;
  message: string;
  incoming_intro: boolean;
  encrypted: boolean;
  decryption_mode: string;
  elapsed_ms: number;
  remaining_ms: number;
  duration_ms: number;
}

/** Local HUD codex banner. */
export interface HudCodexBanner {
  active: boolean;
  header: string;
  title: string;
  subtitle: string;
  image?: string;
  remaining_ms: number;
  modal_open: boolean;
}

/** Local HUD callout. */
export interface HudCallout {
  active: boolean;
  header: string;
  subheader: string;
  text: string;
  color: number[];
  remaining_ms: number;
}

/** Local HUD ticker. */
export interface HudTicker {
  text: string;
  remaining_ms: number;
  self: boolean;
}

/** Local HUD pickup. */
export interface HudPickup {
  text: string;
  item_decl?: string;
  icon?: string;
  amount: number;
  age_ms: number;
}

/** Local HUD kill. */
export interface HudKill {
  victim: string;
  points: number;
  xp: number;
  age_ms: number;
}

/** Local HUD comms. */
export interface HudComms {
  speakers: HudSpeaker[];
  voice_comm: HudVoiceComm;
  popup: HudPopup;
  transmission: HudTransmission;
  codex_banner: HudCodexBanner;
  callout: HudCallout;
  ticker: HudTicker[];
  pickups: HudPickup[];
  kills: HudKill[];
}

/** Snapshot of the local HUD before widget suppression. */
export interface HudState {
  frame: number;
  time_ms: number;
  active_hud: HudConfig;
  vitals: HudVitals;
  stock_weapon: HudWeapon;
  match: HudMatch;
  objectives: HudObjectives;
  pois: HudPoi[];
  comms: HudComms;
}

/** A local HUD impulse. The payload depends on kind. */
export interface HudEvent {
  kind: string;
  time_ms: number;
  seq?: number;
  hp_loss?: number;
  armor_loss?: number;
  ouch?: boolean;
  blocked?: boolean;
  self_damage?: boolean;
  has_yaw?: boolean;
  yaw_deg?: number;
  critical?: boolean;
  weakspot?: boolean;
  headshot?: boolean;
  decl?: string;
  victim?: string;
  points?: number;
  xp?: number;
  item_decl?: string;
  text?: string;
  icon?: string;
  amount?: number;
  is_weapon?: boolean;
  type_mask?: number;
  entity_index?: number;
  kind_name?: string;
  label?: string;
  emblem?: string;
  sound?: string;
  subtitle?: string;
  is_global?: boolean;
  message?: string;
  duration_ms?: number;
  speaker?: string;
  face?: number;
  face_name?: string;
  encrypted?: boolean;
  decryption_mode?: string;
  incoming_intro?: boolean;
  header?: string;
  title?: string;
  show_type?: number;
  subheader?: string;
  color?: number[];
}
