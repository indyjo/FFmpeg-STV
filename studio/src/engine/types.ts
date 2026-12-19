export type Pattern = "2x2" | "4x4";
export type Effort = "fast" | "normal" | "thorough";
export type Quality = "low" | "medium" | "high";

export interface Probe {
  filename: string;
  width: number;
  height: number;
  sampleAspect: string;
  sar: number;
  duration: number | null;
  fps: number | null;
  /** Short codec name of the video stream the conversion uses. */
  videoCodec: string;
  /** Ordinal of that stream among the file's video streams, for `0:v:N`. */
  videoStream: number;
  /** False when one frame of that video stream could not be decoded. */
  videoSupported: boolean;
  /** Short codec name of the first audio stream, when one exists. */
  audioCodec: string | null;
  /** True when that audio stream can be decoded and will be used. */
  hasAudio: boolean;
  /** Set when a stream's codec could not be decoded. */
  warning: string | null;
}

/** Pixels removed from each side of the source frame. */
export interface CropInsets {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

export interface PictureParams {
  width: number;
  height: number | "auto";
  par: string;
  fps: number;
  denoise: boolean;
  crop: CropInsets;
  /** Inclusive source frame. */
  startFrame: number;
  /** Inclusive source frame. Null keeps the last frame of the file. */
  endFrame: number | null;
}

export interface PictureRecord {
  /** Ordinal of the source video stream among the file's video streams. */
  videoStream: number;
  width: number;
  height: number;
  fps: number;
  par: string;
  denoise: boolean;
  chain: string;
  crop: CropInsets;
  startFrame: number;
  endFrame: number;
  keptWidth: number;
  keptHeight: number;
}

export interface SceneParams {
  threshold: number;
  minScene: number;
}

export interface SceneRange {
  index: number;
  start: number;
  end: number | null;
}

export interface SceneRecord {
  cuts: number[];
  nseg: number;
  ranges: SceneRange[];
  minFrames: number;
}

export interface AnalyzeParams {
  pattern: Pattern;
  gamma: number;
  yScale: number;
}

export interface HistSummary {
  index: number;
  frames: number;
  pixels: number;
  cells: number;
}

export interface PaletteParams {
  effort: Effort;
  lambda: number;
  targets: number;
  weightsOnly: boolean;
}

export interface PenSwatch {
  word: number;
  rgb: [number, number, number];
}

export interface PaletteSummary {
  index: number;
  cost: number;
  pens: PenSwatch[];
}

export interface EncodeParams {
  quality: Quality;
  effort: Effort;
}

export const pictureDefaults: PictureParams = {
  width: 320,
  height: "auto",
  par: "5/6",
  fps: 15,
  denoise: false,
  crop: { left: 0, top: 0, right: 0, bottom: 0 },
  startFrame: 0,
  endFrame: null,
};

export const sceneDefaults: SceneParams = {
  threshold: 10,
  minScene: 1,
};

export const analyzeDefaults: AnalyzeParams = {
  pattern: "2x2",
  gamma: 1,
  yScale: 2,
};

export const paletteDefaults: PaletteParams = {
  effort: "normal",
  lambda: 0.6,
  targets: 256,
  weightsOnly: false,
};

export const encodeDefaults: EncodeParams = {
  quality: "medium",
  effort: "normal",
};

export const MAX_ST_HEIGHT = 200;
export const MAX_ENCODE_HEIGHT = 256;
export const ST_PAR = 5 / 6;
export const SOCIAL_MAX_W = 1280;
export const SOCIAL_MAX_H = 1024;
export const SOCIAL_MIN = 32;
