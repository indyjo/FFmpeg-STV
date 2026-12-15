import { sourceFps } from "./picture";
import type { PictureRecord, Probe } from "./types";

/** Source frame that lines up with an output frame of the trimmed conversion. */
export function outputFrameToSource(probe: Probe, picture: PictureRecord, outputFrame: number): number {
  const fps = sourceFps(probe);
  const frame = picture.startFrame + Math.round(outputFrame / picture.fps * fps);
  return Math.min(picture.endFrame, Math.max(picture.startFrame, frame));
}

export interface PreviewSpan {
  seek: number;
  duration: number;
  outOffset: number;
  outLength: number;
}

/** Five seconds of the conversion, starting at a source frame and stopping at the out point. */
export function previewSpan(probe: Probe, picture: PictureRecord, playheadFrame: number): PreviewSpan {
  const fps = sourceFps(probe);
  const head = Math.min(picture.endFrame, Math.max(picture.startFrame, Math.round(playheadFrame)));
  const seek = head / fps;
  const remain = (picture.endFrame - head + 1) / fps;
  const duration = Math.max(1 / fps, Math.min(5, remain));
  const outOffset = Math.max(0, Math.round((head - picture.startFrame) / fps * picture.fps));
  const outLength = Math.max(1, Math.round(duration * picture.fps));
  return { seek, duration, outOffset, outLength };
}

export interface PreviewWindow {
  /** Segment boundaries inside the preview, in output frames. */
  localCuts: number[];
  /** Scene indexes, in order, whose palettes cover the preview. */
  indexes: number[];
}

/** Map full-timeline scene cuts into a preview that starts at `outOffset`. */
export function scenesInWindow(cuts: number[], outOffset: number, outLength: number): PreviewWindow {
  const end = outOffset + outLength;
  const indexes: number[] = [];
  for (let i = 0; i <= cuts.length; i++) {
    const start = i === 0 ? 0 : cuts[i - 1];
    const stop = i === cuts.length ? Number.POSITIVE_INFINITY : cuts[i];
    if (stop > outOffset && start < end) indexes.push(i);
  }
  if (indexes.length === 0) indexes.push(Math.max(0, cuts.length));
  const localCuts = cuts
    .map((cut) => cut - outOffset)
    .filter((cut) => cut > 0 && cut < outLength);
  return { localCuts, indexes };
}
