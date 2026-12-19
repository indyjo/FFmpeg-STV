import { analyzeGraph, analyzeMaps, ditherPreviewGraph, encodeGraph } from "./graphs";
import { slicedChain } from "./picture";
import type { PreviewSpan } from "./preview";
import { blockScale } from "./scale";
import type { AnalyzeParams, EncodeParams, PaletteParams, PictureRecord } from "./types";

export const WORK = "/work";
export const INPUT_PATH = "/session/input";
export const MP4_INPUT = "/mp4/input.stv";
export const MP4_OUTPUT = "/mp4/output.mp4";
export const STV_OUTPUT = "/work/output.stv";
export const PREVIEW_STV = "/work/preview.stv";
export const PREVIEW_MP4 = "/work/preview.mp4";
export const THUMBS_MP4 = "/work/thumbs.mp4";
export const STILL_MP4 = "/work/still.mp4";

export function sceneSth(index: number): string {
  return `${WORK}/scene_${index}.sth`;
}

export function sceneStp(index: number): string {
  return `${WORK}/scene_${index}.stp`;
}

export function probeArgs(input: string): string[] {
  return [
    "ffprobe",
    "-v", "error",
    "-show_entries", "format=duration:stream=codec_name,codec_type,width,height,sample_aspect_ratio,r_frame_rate,avg_frame_rate:stream_disposition=default,attached_pic",
    "-of", "default",
    input,
  ];
}

/** Decode one frame of one stream, to see if that codec actually works. */
export function supportArgs(input: string, stream: "v" | "a", videoStream = 0): string[] {
  const select = stream === "v"
    ? ["-map", `0:v:${videoStream}`, "-frames:v", "1", "-c:v", "wrapped_avframe", "-an"]
    : ["-map", "0:a:0", "-frames:a", "1", "-c:a", "pcm_s8", "-vn"];
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner",
    // An unsupported soundtrack is reported by the probe warning, not this log.
    "-v", stream === "a" ? "quiet" : "error",
    "-threads", "1", "-filter_threads", "1",
    "-i", input,
    ...select,
    "-f", "null", "-",
  ];
}

export function sceneDetectArgs(input: string, chain: string, threshold: number, videoStream = 0): string[] {
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-i", input,
    "-map", `0:v:${videoStream}`,
    "-an", "-sn", "-dn",
    "-vf", `${chain},scdet=t=${threshold},metadata=mode=print:key=lavfi.scd.time:file=${WORK}/scd.txt`,
    "-f", "null", "-",
  ];
}

export function analyzeArgs(input: string, picture: PictureRecord, cuts: number[], nseg: number, params: AnalyzeParams): string[] {
  const graph = analyzeGraph(picture.chain, cuts, nseg, params.pattern, params.gamma, params.yScale, sceneSth, picture.videoStream);
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1", "-filter_complex_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-i", input,
    "-an",
    "-filter_complex", graph,
    ...analyzeMaps(),
    "-f", "null", "-",
  ];
}

export function paloptArgs(
  index: number,
  params: PaletteParams,
  pattern: AnalyzeParams["pattern"],
  gamma: number,
  yScale: number,
  resume: boolean,
): string[] {
  const args = [
    "stv-palopt",
    "-i", sceneSth(index),
    "-o", sceneStp(index),
    "--effort", params.effort,
    "--lambda", String(params.lambda),
    "--pattern", pattern,
    "--targets", String(params.targets),
    "--gamma", String(gamma),
    "--y-scale", String(yScale),
    "--seed", "1",
  ];
  if (resume) {
    args.push("--continue", sceneStp(index));
    if (params.weightsOnly) args.push("--weights-only");
  }
  return args;
}

const AUDIO_RESAMPLE =
  "aresample=12517:filter_size=256:phase_shift=12:cutoff=0.97:dither_method=triangular_hp,aformat=channel_layouts=mono";

/** Keep the soundtrack on the same source frames as the picture, then start its clock at zero. */
export function clipAudioFilter(startFrame: number, endFrame: number, sourceFps: number): string {
  const rate = sourceFps > 0 ? sourceFps : 24;
  const start = startFrame / rate;
  const end = (endFrame + 1) / rate;
  return `atrim=start=${start.toFixed(6)}:end=${end.toFixed(6)},asetpts=PTS-STARTPTS,${AUDIO_RESAMPLE}`;
}

export function encodeStvArgs(
  input: string,
  picture: PictureRecord,
  cuts: number[],
  nseg: number,
  params: EncodeParams,
  hasAudio: boolean,
  sourceFps: number,
): string[] {
  const graph = encodeGraph(picture.chain, cuts, nseg, sceneStp, picture.videoStream);
  const args = [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1", "-filter_complex_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-i", input,
    "-filter_complex", graph,
    "-map", "[v]",
    "-c:v", "stvq",
    "-quality", params.quality,
    "-effort", params.effort,
  ];
  if (hasAudio) {
    args.push("-map", "0:a:0", "-af", clipAudioFilter(picture.startFrame, picture.endFrame, sourceFps), "-c:a", "pcm_s8");
  } else {
    args.push("-an");
  }
  args.push("-f", "stv", STV_OUTPUT);
  return args;
}

export function mp4Filter(width: number, height: number, fps: number | null): string {
  let filter = `scale=${width}:${height}:flags=neighbor,setsar=1,format=yuv420p`;
  if (fps !== null && fps > 60) filter = `fps=60,${filter}`;
  return filter;
}

export function encodeMp4Args(width: number, height: number, fps: number | null, hasAudio: boolean): string[] {
  const args = [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-i", MP4_INPUT,
    "-vf", mp4Filter(width, height, fps),
    "-c:v", "libx264",
    "-profile:v", "high",
    "-level:v", "4.0",
    "-pix_fmt", "yuv420p",
    "-b:v", "5000k",
    "-maxrate", "5000k",
    "-bufsize", "10000k",
    "-x264-params", "open-gop=0",
  ];
  if (hasAudio) {
    args.push(
      "-af", "aresample=44100,aformat=channel_layouts=mono",
      "-c:a", "aac",
      "-b:a", "128k",
    );
  } else {
    args.push("-an");
  }
  args.push("-movflags", "+faststart", "-f", "mp4", MP4_OUTPUT);
  return args;
}

function previewPreamble(seek: number, duration: number): string[] {
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1", "-filter_complex_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-ss", seek.toFixed(3),
    "-t", duration.toFixed(3),
    "-i", INPUT_PATH,
  ];
}

export function previewScale(picture: PictureRecord): { width: number; height: number } {
  return blockScale(4, picture.width, picture.height);
}

function previewAudio(hasAudio: boolean): string[] {
  return hasAudio ? ["-map", "0:a:0", "-c:a", "aac", "-b:a", "128k"] : ["-an"];
}

export function previewScenesArgs(picture: PictureRecord, span: PreviewSpan, hasAudio: boolean): string[] {
  const scale = previewScale(picture);
  const chain = slicedChain(picture.width, picture.height, picture.fps, picture.denoise, picture.crop, {
    width: picture.keptWidth,
    height: picture.keptHeight,
  });
  return [
    ...previewPreamble(span.seek, span.duration),
    "-vf", `${chain},scale=${scale.width}:${scale.height}:flags=neighbor,setsar=1,format=yuv420p`,
    "-map", `0:v:${picture.videoStream}`,
    "-c:v", "libx264",
    "-pix_fmt", "yuv420p",
    "-crf", "18",
    ...previewAudio(hasAudio),
    "-f", "mp4",
    PREVIEW_MP4,
  ];
}

export function previewColorsArgs(
  picture: PictureRecord,
  span: PreviewSpan,
  localCuts: number[],
  indexes: number[],
  hasAudio: boolean,
): string[] {
  const chain = slicedChain(picture.width, picture.height, picture.fps, picture.denoise, picture.crop, {
    width: picture.keptWidth,
    height: picture.keptHeight,
  });
  const graph = ditherPreviewGraph(chain, localCuts, indexes, sceneStp, previewScale(picture), picture.videoStream);
  return [
    ...previewPreamble(span.seek, span.duration),
    "-filter_complex", graph,
    "-map", "[v]",
    "-c:v", "libx264",
    "-pix_fmt", "yuv420p",
    "-crf", "18",
    ...previewAudio(hasAudio),
    "-f", "mp4",
    PREVIEW_MP4,
  ];
}

export function previewStvArgs(
  picture: PictureRecord,
  span: PreviewSpan,
  localCuts: number[],
  indexes: number[],
  params: EncodeParams,
  hasAudio: boolean,
): string[] {
  const chain = slicedChain(picture.width, picture.height, picture.fps, picture.denoise, picture.crop, {
    width: picture.keptWidth,
    height: picture.keptHeight,
  });
  const graph = encodeGraph(chain, localCuts, indexes.length, (i) => sceneStp(indexes[i] ?? 0), picture.videoStream);
  const args = [
    ...previewPreamble(span.seek, span.duration),
    "-filter_complex", graph,
    "-map", "[v]",
    "-c:v", "stvq",
    "-quality", params.quality,
    "-effort", params.effort,
  ];
  if (hasAudio) {
    args.push("-map", "0:a:0", "-af", AUDIO_RESAMPLE, "-c:a", "pcm_s8");
  }
  args.push("-f", "stv", PREVIEW_STV);
  return args;
}

export function previewStvMp4Args(picture: PictureRecord, hasAudio: boolean): string[] {
  const scale = previewScale(picture);
  const args = [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1",
    "-stats_period", "0.5", "-progress", "pipe:2", "-y",
    "-i", PREVIEW_STV,
    "-vf", `scale=${scale.width}:${scale.height}:flags=neighbor,setsar=1,format=yuv420p`,
    "-c:v", "libx264",
    "-pix_fmt", "yuv420p",
    "-crf", "18",
  ];
  if (hasAudio) args.push("-c:a", "aac", "-b:a", "128k");
  else args.push("-an");
  args.push("-movflags", "+faststart", "-f", "mp4", PREVIEW_MP4);
  return args;
}

export function thumbArgs(duration: number | null, videoStream = 0): string[] {
  const rate = duration && duration > 0 ? 12 / duration : 1;
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1", "-y",
    "-i", INPUT_PATH,
    "-map", `0:v:${videoStream}`,
    "-vf", `fps=${rate},scale=160:-2:flags=lanczos,format=yuv420p`,
    "-frames:v", "12",
    "-an",
    "-c:v", "libx264",
    "-pix_fmt", "yuv420p",
    "-f", "mp4",
    THUMBS_MP4,
  ];
}

/** One source frame, for viewers that cannot decode the original file. */
export function stillArgs(frame: number, videoStream = 0): string[] {
  const index = Math.max(0, Math.round(frame));
  return [
    "ffmpeg",
    "-nostdin", "-hide_banner", "-v", "error",
    "-threads", "1", "-filter_threads", "1", "-y",
    "-i", INPUT_PATH,
    "-map", `0:v:${videoStream}`,
    "-vf", `trim=start_frame=${index}:end_frame=${index + 1},setpts=PTS-STARTPTS,format=yuv420p`,
    "-frames:v", "1",
    "-an",
    "-c:v", "libx264",
    "-pix_fmt", "yuv420p",
    "-movflags", "+faststart",
    "-f", "mp4",
    STILL_MP4,
  ];
}
