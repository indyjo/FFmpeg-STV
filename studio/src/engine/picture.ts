import {
  MAX_ENCODE_HEIGHT,
  MAX_ST_HEIGHT,
  type CropInsets,
  type PictureParams,
  type PictureRecord,
  type Probe,
} from "./types";

/** Parse a ratio written as "5/6" or a single number. Matches stv-prep.sh. */
export function parseRatio(text: string): number {
  const parts = text.trim().split("/");
  const n = Number(parts[0]);
  const d = parts.length > 1 ? Number(parts[1]) : 1;
  if (!Number.isFinite(n) || !Number.isFinite(d) || d === 0 || n <= 0) {
    throw new Error(`Pixel aspect must be a positive ratio, not "${text}".`);
  }
  return n / d;
}

export function sourceFps(probe: Probe): number {
  return probe.fps && probe.fps > 0 ? probe.fps : 24;
}

export function sourceFrameCount(probe: Probe): number {
  if (probe.duration && probe.duration > 0) {
    return Math.max(1, Math.round(probe.duration * sourceFps(probe)));
  }
  return 1;
}

function evenDown(value: number): number {
  return Math.max(0, Math.floor(value / 2) * 2);
}

/** Snap insets so the kept frame stays even and at least 2×2. */
export function clampCrop(width: number, height: number, crop: CropInsets): CropInsets {
  let left = evenDown(crop.left);
  let top = evenDown(crop.top);
  let right = evenDown(crop.right);
  let bottom = evenDown(crop.bottom);
  const fit = (a: number, b: number, limit: number): [number, number] => {
    const maxInset = Math.max(0, evenDown(limit - 2));
    let first = Math.min(a, maxInset);
    let second = Math.min(b, maxInset - first);
    if ((limit - first - second) % 2 !== 0 && second >= 2) second -= 2;
    else if ((limit - first - second) % 2 !== 0 && first >= 2) first -= 2;
    return [first, second];
  };
  [left, right] = fit(left, right, width);
  [top, bottom] = fit(top, bottom, height);
  return { left, top, right, bottom };
}

export function keptSize(width: number, height: number, crop: CropInsets): { width: number; height: number } {
  return {
    width: width - crop.left - crop.right,
    height: height - crop.top - crop.bottom,
  };
}

export function clampRange(probe: Probe, startFrame: number, endFrame: number | null): { startFrame: number; endFrame: number } {
  const last = sourceFrameCount(probe) - 1;
  const start = Math.min(last, Math.max(0, Math.round(startFrame)));
  const requested = endFrame === null ? last : Math.round(endFrame);
  const end = Math.min(last, Math.max(start, requested));
  return { startFrame: start, endFrame: end };
}

/** Seconds covered by the inclusive source range, after the in and out points. */
export function conversionDuration(probe: Probe, startFrame: number, endFrame: number): number {
  return Math.max(1 / sourceFps(probe), (endFrame - startFrame + 1) / sourceFps(probe));
}

/**
 * Resolve the ST frame the same way tools/stv-prep.sh does.
 * awk int() truncates toward zero, which for these positive sizes is floor.
 * Display aspect comes from the cropped source, not the full frame.
 */
export function resolvePicture(probe: Probe, params: PictureParams): PictureRecord {
  if (!Number.isInteger(params.width) || params.width < 8 || params.width % 8 !== 0) {
    throw new Error("Width must be a positive multiple of 8.");
  }
  if (!Number.isInteger(params.fps) || params.fps < 1 || params.fps > 255) {
    throw new Error("Frame rate must be an integer from 1 to 255.");
  }
  const par = parseRatio(params.par);
  const crop = clampCrop(probe.width, probe.height, params.crop);
  const kept = keptSize(probe.width, probe.height, crop);
  if (kept.width < 2 || kept.height < 2) {
    throw new Error("The crop leaves no picture.");
  }
  const range = clampRange(probe, params.startFrame, params.endFrame);
  let width = params.width;
  let height: number;
  if (params.height === "auto") {
    const dar = (kept.width * probe.sar) / kept.height;
    if (!Number.isFinite(dar) || dar <= 0) {
      throw new Error("The probe has no usable display aspect.");
    }
    height = Math.floor(width * par / dar / 8) * 8;
    if (height > MAX_ST_HEIGHT) {
      height = MAX_ST_HEIGHT;
      width = Math.floor(height * dar / par / 8) * 8;
    }
  } else {
    height = params.height;
  }
  if (!Number.isInteger(height) || height < 8 || height > MAX_ENCODE_HEIGHT || height % 8 !== 0) {
    throw new Error(`Height must be a multiple of 8, from 8 to ${MAX_ENCODE_HEIGHT}.`);
  }
  if (width < 8) {
    throw new Error("The fitted width is below 8 pixels. Choose a larger width.");
  }
  return {
    videoStream: probe.videoStream,
    width,
    height,
    fps: params.fps,
    par: params.par.trim(),
    denoise: params.denoise,
    chain: filterChain(width, height, params.fps, params.denoise, {
      startFrame: range.startFrame,
      endFrame: range.endFrame,
      crop,
      kept,
    }),
    crop,
    startFrame: range.startFrame,
    endFrame: range.endFrame,
    keptWidth: kept.width,
    keptHeight: kept.height,
  };
}

export function filterChain(
  width: number,
  height: number,
  fps: number,
  denoise: boolean,
  geometry: {
    startFrame: number;
    endFrame: number;
    crop: CropInsets;
    kept: { width: number; height: number };
  },
): string {
  const end = geometry.endFrame + 1;
  let chain = `trim=start_frame=${geometry.startFrame}:end_frame=${end},setpts=PTS-STARTPTS,crop=${geometry.kept.width}:${geometry.kept.height}:${geometry.crop.left}:${geometry.crop.top},fps=${fps},scale=${width}:${height}:flags=lanczos,setsar=1`;
  if (denoise) chain += ",hqdn3d=2:1.5:3:2.25";
  return `${chain},format=gbrp`;
}

/** Picture chain for a clip the demuxer has already sliced with -ss and -t. */
export function slicedChain(
  width: number,
  height: number,
  fps: number,
  denoise: boolean,
  crop: CropInsets,
  kept: { width: number; height: number },
): string {
  let chain = `setpts=PTS-STARTPTS,crop=${kept.width}:${kept.height}:${crop.left}:${crop.top},fps=${fps},scale=${width}:${height}:flags=lanczos,setsar=1`;
  if (denoise) chain += ",hqdn3d=2:1.5:3:2.25";
  return `${chain},format=gbrp`;
}
