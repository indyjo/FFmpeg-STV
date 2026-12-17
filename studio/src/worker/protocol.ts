import type {
  AnalyzeParams,
  EncodeParams,
  HistSummary,
  PaletteParams,
  PaletteSummary,
  PictureParams,
  PictureRecord,
  Probe,
  SceneParams,
  SceneRecord,
} from "../engine/types";
import type { ScaleChoice } from "../engine/scale";

export interface ProbePayload {
  name: string;
  file: File;
}

export interface ScenesPayload {
  picture: PictureParams;
  scene: SceneParams;
}

export interface AnalyzePayload {
  analyze: AnalyzeParams;
  cuts: number[];
}

export interface PalettePayload {
  palette: PaletteParams;
  cuts: number[];
}

export interface EncodeStvPayload {
  encode: EncodeParams;
  cuts: number[];
}

export interface PreviewPayload {
  mode: "scenes" | "colors" | "stv";
  picture: PictureParams;
  playheadFrame: number;
  cuts: number[];
  encode?: EncodeParams;
}

export interface EncodeMp4Payload {
  name: string;
  file: File;
  scale: number;
}

export interface EncodedFile {
  name: string;
  file: File;
}

export interface Mp4Result extends EncodedFile {
  scale: ScaleChoice;
  probe: Probe;
}

export type WorkerOp =
  | { op: "probe"; payload: ProbePayload }
  | { op: "scenes"; payload: ScenesPayload }
  | { op: "analyze"; payload: AnalyzePayload }
  | { op: "palette"; payload: PalettePayload }
  | { op: "encode-stv"; payload: EncodeStvPayload }
  | { op: "encode-mp4"; payload: EncodeMp4Payload }
  | { op: "preview"; payload: PreviewPayload }
  | { op: "thumbs"; payload: Record<string, never> }
  | { op: "still"; payload: { frame: number } };

export type WorkerResult =
  | Probe
  | { picture: PictureRecord; scenes: SceneRecord }
  | HistSummary[]
  | PaletteSummary[]
  | EncodedFile
  | Mp4Result;

export type WorkerRequest = { id: number } & WorkerOp;

export type WorkerResponse =
  | { id: number; type: "log"; line: string }
  | { id: number; type: "status"; line: string; ratio: number | null }
  | { id: number; type: "done"; result: WorkerResult }
  | { id: number; type: "error"; message: string };
