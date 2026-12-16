import type { HistSummary, PaletteSummary, PenSwatch, Probe } from "./types";

export function steToRgb(word: number): [number, number, number] {
  const expand = (nibble: number) => (nibble << 4) | nibble;
  return [
    expand((word >> 8) & 0xf),
    expand((word >> 4) & 0xf),
    expand(word & 0xf),
  ];
}

interface Section {
  name: string;
  lines: string[];
}

function sections(text: string): Section[] {
  const out: Section[] = [];
  let current: Section | null = null;
  for (const raw of text.split("\n")) {
    const line = raw.trim();
    if (!line) continue;
    const header = line.match(/^\[(.+)]$/);
    if (header) {
      current = { name: header[1], lines: [] };
      out.push(current);
    } else if (current) {
      current.lines.push(line);
    }
  }
  return out;
}

function field(lines: string[], key: string): string | null {
  const prefix = `${key}=`;
  const found = lines.find((line) => line.startsWith(prefix));
  return found ? found.slice(prefix.length) : null;
}

function parseRate(text: string | null): number | null {
  if (!text || text === "0/0" || text === "N/A") return null;
  const [n, d] = text.split("/");
  const num = Number(n);
  const den = d === undefined ? 1 : Number(d);
  if (!Number.isFinite(num) || !Number.isFinite(den) || den === 0 || num <= 0) return null;
  return num / den;
}

/** ffprobe -of default, with section wrappers left on. */
export function parseProbe(filename: string, text: string): Probe {
  const blocks = sections(text);
  const videos = blocks.filter((block) => block.name === "STREAM" && field(block.lines, "codec_type") === "video");
  const video = videos[0];
  if (!video) throw new Error("The file has no video stream.");
  const width = Number(field(video.lines, "width"));
  const height = Number(field(video.lines, "height"));
  if (!width || !height) throw new Error("The video stream has no frame size.");
  const aspect = field(video.lines, "sample_aspect_ratio") ?? "N/A";
  let sar = 1;
  if (aspect !== "N/A" && aspect !== "0:1") {
    const parsed = parseRate(aspect.replace(":", "/"));
    if (parsed) sar = parsed;
  }
  const format = blocks.find((block) => block.name === "FORMAT");
  const durationText = format ? field(format.lines, "duration") : null;
  const duration = durationText && durationText !== "N/A" ? Number(durationText) : null;
  const fps = parseRate(field(video.lines, "avg_frame_rate")) ?? parseRate(field(video.lines, "r_frame_rate"));
  const audio = blocks.find((block) => block.name === "STREAM" && field(block.lines, "codec_type") === "audio");
  const videoCodec = field(video.lines, "codec_name") || "unknown";
  const audioCodec = audio ? field(audio.lines, "codec_name") || "unknown" : null;
  return {
    filename,
    width,
    height,
    sampleAspect: aspect === "N/A" ? "1:1" : aspect,
    sar,
    duration: duration !== null && Number.isFinite(duration) ? duration : null,
    fps,
    videoCodec,
    audioCodec,
    videoSupported: true,
    hasAudio: audioCodec !== null,
    warning: null,
  };
}

/** Turn a one-frame decode result into the probe warning and the audio flag. */
export function codecSupport(
  videoCodec: string,
  audioCodec: string | null,
  videoOk: boolean,
  audioOk: boolean,
): { hasAudio: boolean; warning: string | null; videoSupported: boolean } {
  const notes: string[] = [];
  if (!videoOk) {
    notes.push(`The video codec ${videoCodec} could not be decoded. Later steps will fail.`);
  }
  if (audioCodec !== null && !audioOk) {
    notes.push(`The audio codec ${audioCodec} could not be decoded. The picture can still be converted without sound.`);
  }
  return {
    hasAudio: audioCodec !== null && audioOk,
    warning: notes.length > 0 ? notes.join(" ") : null,
    videoSupported: videoOk,
  };
}

function headerValue(text: string, key: string): string | null {
  for (const raw of text.split("\n")) {
    const line = raw.trim();
    if (line === "pens" || line.startsWith("targets ") || line === "end") break;
    if (line.startsWith(`${key} `)) return line.slice(key.length + 1);
  }
  return null;
}

export function parseSth(index: number, text: string): HistSummary {
  const frames = Number(headerValue(text, "frames"));
  const pixels = Number(headerValue(text, "pixels"));
  const cells = Number(headerValue(text, "cells"));
  if (!Number.isFinite(frames) || !Number.isFinite(pixels) || !Number.isFinite(cells)) {
    throw new Error(`Scene ${index + 1} histogram is missing its header.`);
  }
  return { index, frames, pixels, cells };
}

export function parseStp(index: number, text: string): PaletteSummary {
  const cost = Number(headerValue(text, "cost"));
  const lines = text.split("\n").map((line) => line.trim());
  const pensAt = lines.indexOf("pens");
  if (pensAt < 0) throw new Error(`Scene ${index + 1} solution has no pens.`);
  const pens: PenSwatch[] = [];
  for (let i = pensAt + 1; i < lines.length && pens.length < 16; i++) {
    if (!lines[i].startsWith("0x") && !lines[i].startsWith("0X")) break;
    const word = Number(lines[i]);
    if (!Number.isInteger(word)) throw new Error(`Scene ${index + 1} has a pen that is not a color word.`);
    pens.push({ word, rgb: steToRgb(word) });
  }
  if (pens.length !== 16) throw new Error(`Scene ${index + 1} solution has ${pens.length} pens, not 16.`);
  if (!Number.isFinite(cost)) throw new Error(`Scene ${index + 1} solution has no cost.`);
  return { index, cost, pens };
}

export function outputFrameCount(duration: number | null, fps: number): number | null {
  if (duration === null || !Number.isFinite(duration) || duration <= 0) return null;
  return Math.max(1, Math.round(duration * fps));
}
