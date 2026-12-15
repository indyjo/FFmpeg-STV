import type { AnalyzeParams, EncodeParams, PaletteParams, SceneParams } from "./types";

export function assertSceneParams(params: SceneParams): void {
  if (!Number.isFinite(params.threshold) || params.threshold < 0 || params.threshold > 100) {
    throw new Error("Cut threshold must be from 0 to 100.");
  }
  if (!Number.isFinite(params.minScene) || params.minScene < 0) {
    throw new Error("Minimum scene length must be zero or more seconds.");
  }
}

export function assertAnalyzeParams(params: AnalyzeParams): void {
  if (params.pattern !== "2x2" && params.pattern !== "4x4") {
    throw new Error("Bayer pattern must be 2x2 or 4x4.");
  }
  if (!Number.isFinite(params.gamma) || params.gamma <= 0) {
    throw new Error("Gamma must be greater than zero.");
  }
  if (!Number.isFinite(params.yScale) || params.yScale <= 0) {
    throw new Error("Luma scale must be greater than zero.");
  }
}

export function assertPaletteParams(params: PaletteParams): void {
  if (params.effort !== "fast" && params.effort !== "normal" && params.effort !== "thorough") {
    throw new Error("Optimizer effort must be fast, normal, or thorough.");
  }
  if (!Number.isFinite(params.lambda) || params.lambda < 0 || params.lambda > 1) {
    throw new Error("Noise/mix blend must be from 0 to 1.");
  }
  if (!Number.isInteger(params.targets) || params.targets < 0) {
    throw new Error("Target count must be a whole number, or 0 for every cell.");
  }
}

export function assertEncodeParams(params: EncodeParams): void {
  if (params.quality !== "low" && params.quality !== "medium" && params.quality !== "high") {
    throw new Error("Quality must be low, medium, or high.");
  }
  if (params.effort !== "fast" && params.effort !== "normal" && params.effort !== "thorough") {
    throw new Error("Encoder effort must be fast, normal, or thorough.");
  }
}
