import type { SceneRange } from "./types";

/** Minimum scene length in frames. awk: int(m * f + 0.5). */
export function minSceneFrames(minScene: number, fps: number): number {
  if (!Number.isFinite(minScene) || minScene < 0) {
    throw new Error("Minimum scene length must be zero or more seconds.");
  }
  return Math.floor(minScene * fps + 0.5);
}

/**
 * Cut frames from an scd.txt written by metadata=mode=print.
 * The rule matches the awk in tools/stv-prep.sh: a frame line counts when
 * its index is at least minFrames after the previous kept cut.
 */
export function cutsFromScd(text: string, minFrames: number): number[] {
  const cuts: number[] = [];
  let last = 0;
  for (const line of text.split("\n")) {
    if (!line.startsWith("frame:")) continue;
    const head = line.trim().split(/\s+/)[0] ?? "";
    const f = Number(head.split(":")[1]);
    if (f > 0 && f >= last + minFrames) {
      cuts.push(f);
      last = f;
    }
  }
  return cuts;
}

/** Move one existing cut. Cuts stay strictly between their neighbors and cannot be added or removed. */
export function moveCut(cuts: number[], index: number, frame: number, frameCount: number): number[] {
  if (!Number.isInteger(index) || index < 0 || index >= cuts.length) {
    throw new Error("That scene cut does not exist.");
  }
  const prev = index === 0 ? 1 : cuts[index - 1] + 1;
  const last = Math.max(prev, frameCount - 1);
  const next = index === cuts.length - 1 ? last : cuts[index + 1] - 1;
  if (next < prev) return cuts.slice();
  const clamped = Math.min(next, Math.max(prev, Math.round(frame)));
  const moved = cuts.slice();
  moved[index] = clamped;
  return moved;
}

export function sceneRanges(cuts: number[], frameCount: number | null): SceneRange[] {
  const starts = [0, ...cuts];
  return starts.map((start, index) => {
    const next = cuts[index];
    const end = next !== undefined ? next : frameCount;
    return { index, start, end };
  });
}

export function formatRange(range: SceneRange): string {
  if (range.end === null) return `frames ${range.start}–end`;
  const last = Math.max(range.start, range.end - 1);
  return `frames ${range.start}–${last}`;
}
