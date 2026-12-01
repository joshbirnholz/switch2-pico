// The dongle's API data (core/src/web_api.c) and what the plugin needs from it.

export interface Link {
  state: string;
  addr: string;
  pid: number;
  battery_pct: number;
  charging: boolean;
}

export interface Status {
  version: string;
  platform: string;
  usb_mode: string;
  profile: string;
  usb_mouse: boolean;
  ctrl_type: number;
  pairing: { required: boolean; open: boolean; left_ms: number };
  links: Link[];
  bond: { max: number; list: { addr: string; pid: number }[] };
}

export interface Profile {
  name: string;
  mode: number;
  deadzone: number;
  deadzone_right?: number;
  gyro_side?: number;
  outer: number;
  swap: number;
  threshold: number;
  rumble: number;
  strength: number;
  rumble_style?: number;
  rumble_frequency?: number;
  impulse_flags?: number;
  impulse_strength?: number;
  impulse_frequency?: number;
  // SInput face-button presentation.
  sinput_xbox_labels?: number;
  mouse: number;
  mouse_speed: number;
  mouse_flags: number;
  map: number[];
  // Gyro mouse (firmware 0.21.0+, Joy-Con 2 types only; missing otherwise).
  gyro_mouse?: number;
  gyro_mouse_speed?: number;
  gyro_mouse_flags?: number;
  gyro_mouse_toggle?: number;     // in_button_t bits
  gyro_mouse_recenter?: number;
}

export interface CtrlType {
  name: string;
  numbered: boolean;
  active: number;
  profiles: (Profile | null)[];
  defaults: number[][];
}

export interface Settings {
  modes: { family: string; outputs: (string | null)[] }[];
  ctrl_type: number;
  types: CtrlType[];
  inputs: string[];
  quick_remap: number;
  decky_options?: number;
  // Pro Controller 2 headphones (firmware 0.17.0+, Pico 2 W): 0 Stable, 1 Low Latency.
  headset_audio?: boolean;
  // Headphone audio turned on (1) or off (0); missing on older firmware (on).
  headset_audio_on?: number;
  mic_test?: boolean;
  audio_mode?: number;
  profile_sinput_labels?: boolean;
}

// Controller types (ctrl_type_t).
export const CTRL_PRO = 0, CTRL_GC = 1, CTRL_PAIR = 2, CTRL_JC_L = 3, CTRL_JC_R = 4;
export const isJoyCon = (t: number) => t >= CTRL_PAIR;

// USB modes (usb_mode_t).
export const MODE_SWITCH = 0, MODE_DS_EDGE = 1, MODE_DS = 2, MODE_X360 = 3, MODE_GC = 4, MODE_SINPUT = 5, MODE_SWITCH2 = 6;
export const MODE_NAMES = [
  "Nintendo Switch Pro Controller",
  "DualSense Edge Wireless Controller",
  "DualSense Wireless Controller",
  "Xbox 360 Controller",
  "Nintendo GameCube Controller Adapter",
  "SInput Controller",
  "Nintendo Switch 2 Pro Controller",
];
// Names new profiles get (core/src/profiles.c).
export const MODE_SHORT = ["Switch Pro", "DualSense Edge", "DualSense", "Xbox 360", "GameCube adapter", "SInput", "Switch 2 Pro"];
export const STATUS_MODES: Record<string, number> = {
  switch_pro: MODE_SWITCH, dualsense_edge: MODE_DS_EDGE, dualsense: MODE_DS, xbox360: MODE_X360, gc_adapter: MODE_GC, sinput: MODE_SINPUT,
  switch2_pro: MODE_SWITCH2,
};
// Headphone audio: a Pro Controller 2 in an SInput or Switch 2 Pro profile,
// on a board that has it (Settings.headset_audio).
export const headsetAudio = (S: Settings, t: number, mode: number) =>
  !!S.headset_audio && t === CTRL_PRO && (mode === MODE_SINPUT || mode === MODE_SWITCH2);
export const headsetAudioOn = (S: Settings) => S.headset_audio_on !== 0;
// Mouse Mode: emulated Xbox 360 and SInput controllers only.
export const mouseMode = (mode: number) => mode === MODE_X360 || mode === MODE_SINPUT;

// Outputs the plugin itself carries out: the Quick Access menu
// (OUT_DECKY_QAM in Switch Pro mode, GP_DECKY_QAM in the others).
export const OUT_DECKY_QAM = 21, GP_DECKY_QAM = 28;
export const deckyQam = (mode: number) => (mode === MODE_SWITCH ? OUT_DECKY_QAM : GP_DECKY_QAM);

export const PIDS: Record<number, string> = {
  0x2069: "Nintendo Switch 2 Pro Controller",
  0x2073: "Nintendo GameCube Controller",
  0x2067: "Joy-Con 2 (L)",
  0x2066: "Joy-Con 2 (R)",
};

// Inputs (in_button_t).
export const IN_CAPTURE = 13, IN_GL = 18, IN_GR = 19, IN_C = 20, IN_SL_R = 21, IN_SR_R = 22;

// A controller's extra buttons: the input, its label, and which Joy-Con it is
// on. SL / SR top to bottom as on the Joy-Con: the (L)'s SL above its SR, the
// (R)'s SR above its SL.
export interface Extra { input: number; label: string; side?: string; title?: string }
export function extraButtons(t: number): Extra[] {
  switch (t) {
    case CTRL_PRO:
      return [{ input: IN_GL, label: "GL" }, { input: IN_GR, label: "GR" }, { input: IN_CAPTURE, label: "Capture" }, { input: IN_C, label: "C" }];
    case CTRL_GC:
      return [{ input: IN_CAPTURE, label: "Capture" }, { input: IN_C, label: "C" }];
    case CTRL_PAIR:
      return [
        { input: IN_CAPTURE, label: "Capture" }, { input: IN_C, label: "C" },
        { input: IN_GL, label: "SL", side: "Joy-Con 2 (L)" }, { input: IN_GR, label: "SR", side: "Joy-Con 2 (L)" },
        { input: IN_SR_R, label: "SR", side: "Joy-Con 2 (R)" }, { input: IN_SL_R, label: "SL", side: "Joy-Con 2 (R)" },
      ];
    case CTRL_JC_L:
      return [{ input: IN_CAPTURE, label: "Capture" }, { input: IN_GL, label: "SL" }, { input: IN_GR, label: "SR" }];
    case CTRL_JC_R:
      return [{ input: IN_C, label: "C" }, { input: IN_GR, label: "SR" }, { input: IN_GL, label: "SL" }];
  }
  return [];
}

// Every button of a controller type, for "Show all": what the configuration
// page shows for it (core/src/mapping.c mapping_type_inputs()), roughly in
// the order they sit on the controller; then its extra buttons.
const IN_LABELS = ["A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Minus", "Plus", "LStick", "RStick", "Home", "Capture",
  "Up", "Down", "Left", "Right"];
const MAIN_ORDER = [0, 1, 2, 3, 14, 15, 16, 17, 4, 6, 5, 7, 8, 9, 10, 11, 12];
const ABSENT: Record<number, number[]> = {
  [CTRL_GC]: [8, 10, 11],                                // Minus, stick clicks
  [CTRL_JC_L]: [0, 1, 2, 3, 5, 7, 9, 11, 12],            // the (R)'s half
  [CTRL_JC_R]: [14, 15, 16, 17, 4, 6, 8, 10, 13],        // the (L)'s half
};
export function allButtons(t: number): Extra[] {
  const absent = new Set(ABSENT[t] ?? []);
  const main: Extra[] = MAIN_ORDER.filter((i) => !absent.has(i)).map((i) => {
    let label = IN_LABELS[i];
    if (t === CTRL_GC && label === "ZR") label = "Z";
    if (t === CTRL_GC && label === "Plus") label = "Start";
    const title = label === "LStick" ? "Left stick press" : label === "RStick" ? "Right stick press" : undefined;
    return { input: i, label, title };
  });
  // Then the extra buttons (Capture, C, GL / GR, SL / SR), as listed in the panel.
  return [...main, ...extraButtons(t)];
}

// Remapping from the controller (C + GL / GR, or SL / SR on a pair): the Pro
// Controller and a pair, except in DualSense Edge, SInput and Switch 2 Pro
// modes (the host remaps those).
export function quickRemap(t: number, mode: number): string | null {
  if (mode === MODE_DS_EDGE || mode === MODE_SINPUT || mode === MODE_SWITCH2) return null;
  if (t === CTRL_PRO) return "GL/GR";
  if (t === CTRL_PAIR) return "SL/SR";
  return null;
}

// Profile buttons (mode_slot_t order) for profiles on buttons.
export const SLOTS = ["A", "B", "X", "Y", "Up", "Down", "Left", "Right"];
export const slotLabel = (T: CtrlType, i: number) => (T.numbered ? String(i + 1) : SLOTS[i]);

// MOUSE_FLAG_* (settings.h)
export const MF_UP_DOWN_ONLY = 1, MF_INVERT_V = 2, MF_INVERT_H = 4;

// GYRO_MOUSE_FLAG_* (settings.h)
export const GMF_INVERT_X = 1, GMF_INVERT_Y = 2, GMF_NO_CLICKS = 4;
// The gyro mouse's on / off buttons to start with (core/src/profiles.c):
// C + Capture on a pair, Minus + Capture on a single (L), C + Plus on a single (R).
export function gyroToggleDefault(t: number): number {
  if (t === CTRL_PAIR) return (1 << IN_C) | (1 << IN_CAPTURE);
  if (t === CTRL_JC_L) return (1 << 8) | (1 << IN_CAPTURE);
  if (t === CTRL_JC_R) return (1 << IN_C) | (1 << 9);
  return 0;
}
// A combination's buttons, as the panel names them ("None" without any).
export function comboText(t: number, bits: number): string {
  const names = allButtons(t).filter((e) => bits & (1 << e.input)).map((e) => (e.side ? `${e.label} (${e.side.slice(-2, -1)})` : e.label));
  return names.length ? names.join(" + ") : "None";
}

// One profile as POST /api/settings takes it (see parse_profile()).
export function profileForm(t: number, i: number, P: Profile): string {
  const nums = [P.mode, P.deadzone, P.outer, P.swap, P.threshold, P.rumble, P.strength, ...P.map].join(",");
  const mouse = `m${P.mouse ? 1 : 0},${P.mouse_speed || 100},${P.mouse_flags & 7}`;
  const options = P.deadzone_right === undefined ? "" : `d${P.deadzone_right},${P.gyro_side || 0},`;
  // Only to firmware that has the gyro mouse (it sends these fields).
  const gyro = P.gyro_mouse === undefined || !isJoyCon(t) ? ""
    : `g${P.gyro_mouse ? 1 : 0},${P.gyro_mouse_speed || 100},${(P.gyro_mouse_flags || 0) & 7},${(P.gyro_mouse_toggle ?? gyroToggleDefault(t)) >>> 0},${(P.gyro_mouse_recenter || 0) >>> 0},`;
  const sinput = P.sinput_xbox_labels === undefined ? "" : `x${P.sinput_xbox_labels ? 1 : 0},`;
  return `prof_${t}_${i}=${nums},${mouse},r${P.rumble_style || 0},${P.rumble_frequency || 5},${P.impulse_flags || 0},${P.impulse_strength ?? 100},${P.impulse_frequency || 10},${options}${gyro}${sinput}${encodeURIComponent(P.name)}`;
}

// An output's name split into a title and, for shortcuts and the like
// ("Home+A (Steam quick access)"), a description line.
// "SL (L)" (the Joy-Con 2 (L)'s SL) stays whole.
export function outputText(name: string): { title: string; desc: string } {
  const m = /^(.*) \((.{2,})\)$/.exec(name);
  if (m) return { title: m[1], desc: m[2].charAt(0).toUpperCase() + m[2].slice(1) };
  return { title: name, desc: "" };
}

export function outputLabel(name: string, mode: number, index: number, xboxSinputLabels: boolean): string {
  if (mode === MODE_SINPUT && xboxSinputLabels) {
    const labels: Record<number, string> = {
      1: "A", 2: "B", 3: "X", 4: "Y", 5: "LB", 6: "RB", 7: "LT", 8: "RT",
      9: "View", 10: "Menu", 11: "LS", 12: "RS", 13: "Xbox", 21: "Share",
      22: "P3", 23: "P1", 24: "P4", 25: "P2",
    };
    return labels[index] ?? name;
  }
  return name;
}
