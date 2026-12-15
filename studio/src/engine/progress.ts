export interface ToolProgress {
  frame: number | null;
  fps: number | null;
  time: number | null;
  speed: number | null;
}

export function emptyProgress(): ToolProgress {
  return { frame: null, fps: null, time: null, speed: null };
}

function clock(seconds: number): string {
  const whole = Math.max(0, Math.floor(seconds));
  const hours = Math.floor(whole / 3600);
  const minutes = Math.floor((whole % 3600) / 60);
  const rest = whole % 60;
  const sec = String(rest).padStart(2, "0");
  if (hours > 0) return `${hours}:${String(minutes).padStart(2, "0")}:${sec}`;
  return `${minutes}:${sec}`;
}

/** Fold one ffmpeg `-progress` line into `into`. `tick` means a block is complete. */
export function takeProgressLine(line: string, into: ToolProgress): "ignore" | "field" | "tick" | "end" {
  const match = /^(frame|fps|stream_\d+_\d+_q|bitrate|total_size|out_time_us|out_time_ms|out_time|dup_frames|drop_frames|speed|progress)=(\S+)$/.exec(line.trim());
  if (!match) return "ignore";
  if (match[1] !== "frame" && match[1] !== "fps" && match[1] !== "out_time" && match[1] !== "speed" && match[1] !== "progress") {
    return "field";
  }
  const key = match[1];
  const raw = match[2];
  if (key === "frame") {
    if (!/^\d+$/.test(raw)) return "ignore";
    into.frame = Number(raw);
    return "field";
  }
  if (key === "fps") {
    const fps = Number(raw);
    if (!Number.isFinite(fps)) return "ignore";
    into.fps = fps;
    return "field";
  }
  if (key === "out_time") {
    const time = /^(\d+):(\d+):(\d+(?:\.\d+)?)$/.exec(raw);
    if (!time) return "ignore";
    into.time = Number(time[1]) * 3600 + Number(time[2]) * 60 + Number(time[3]);
    return "field";
  }
  if (key === "speed") {
    if (raw === "N/A") {
      into.speed = null;
      return "field";
    }
    const speed = Number(raw.replace(/x$/, ""));
    if (!Number.isFinite(speed)) return "ignore";
    into.speed = speed;
    return "field";
  }
  if (raw === "end") return "end";
  return "tick";
}

/** Fraction of one ffmpeg job. Frame count wins, because out_time jumps between streams and keeps the source clock after -ss. */
export function jobFraction(progress: ToolProgress, expectedFrames: number | null, duration: number | null): number | null {
  if (expectedFrames !== null && expectedFrames > 0 && progress.frame !== null) {
    return Math.min(1, Math.max(0, progress.frame / expectedFrames));
  }
  if (progress.time !== null && duration !== null && duration > 0 && progress.time >= 0 && progress.time <= duration * 1.05) {
    return Math.min(1, progress.time / duration);
  }
  return null;
}

/** Place one job's fraction inside a stretch of the whole operation. */
export function phaseRatio(start: number, end: number, local: number): number {
  const t = Math.min(1, Math.max(0, local));
  return start + (end - start) * t;
}

/** The bar only moves forward. */
export function advanceRatio(shown: number, next: number): number {
  if (!Number.isFinite(next)) return shown;
  return Math.min(1, Math.max(0, shown, next));
}

/** `palette=done/total` from stv-palopt, one scene's anneal. */
export function takePaletteLine(line: string): { done: number; total: number } | null {
  const match = /^palette=(\d+)\/(\d+)$/.exec(line.trim());
  if (!match) return null;
  const done = Number(match[1]);
  const total = Number(match[2]);
  if (!Number.isFinite(done) || !Number.isFinite(total) || total <= 0 || done < 0) return null;
  return { done, total };
}

/** Share of the whole palette job, across every scene. */
export function paletteRatio(sceneIndex: number, sceneCount: number, done: number, total: number): number {
  const scenes = Math.max(1, sceneCount);
  const scene = Math.min(1, Math.max(0, done / total));
  return Math.min(1, Math.max(0, (sceneIndex + scene) / scenes));
}

export function describeProgress(progress: ToolProgress, duration: number | null, ratio: number | null): { line: string; ratio: number | null } {
  const parts: string[] = [];
  if (progress.frame !== null) parts.push(`Frame ${progress.frame.toLocaleString("en-US")}`);
  if (ratio !== null) parts.push(`${Math.round(ratio * 100)}%`);
  const timeFits = progress.time !== null && (duration === null || duration <= 0 || progress.time <= duration * 1.05);
  if (progress.time !== null && timeFits) {
    parts.push(duration !== null && duration > 0
      ? `${clock(progress.time)} of ${clock(duration)}`
      : clock(progress.time));
  }
  if (progress.speed !== null) parts.push(`${progress.speed.toFixed(2)}×`);
  else if (progress.fps !== null) parts.push(`${progress.fps.toFixed(1)} fps`);
  return {
    line: parts.length > 0 ? parts.join(" · ") : "Detecting scene cuts.",
    ratio,
  };
}
