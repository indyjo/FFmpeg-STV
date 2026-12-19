import { describe, expect, it } from "vitest";
import { analyzeArgs, encodeMp4Args, encodeStvArgs, paloptArgs, previewScenesArgs, sceneDetectArgs, stillArgs, supportArgs } from "./commands";
import { analyzeGraph, ditherPreviewGraph, encodeGraph } from "./graphs";
import { codecSupport, parseProbe, parseSth, parseStp, steToRgb } from "./parse";
import { filterChain, resolvePicture, sourceFrameCount } from "./picture";
import { previewSpan, scenesInWindow } from "./preview";
import { blockScale, chooseScale } from "./scale";
import { cutsFromScd, formatRange, minSceneFrames, moveCut, sceneRanges } from "./scenes";
import { pictureDefaults, type Probe } from "./types";

function probe(over: Partial<Probe> = {}): Probe {
  return {
    filename: "trailer.mp4",
    width: 1280,
    height: 720,
    sampleAspect: "1:1",
    sar: 1,
    duration: 20,
    fps: 30,
    videoCodec: "h264",
    videoStream: 0,
    videoSupported: true,
    audioCodec: "aac",
    hasAudio: true,
    warning: null,
    ...over,
  };
}

describe("resolvePicture", () => {
  it("fits a 16:9 frame to 320×144", () => {
    const picture = resolvePicture(probe(), pictureDefaults);
    expect(picture.width).toBe(320);
    expect(picture.height).toBe(144);
    expect(picture.chain).toBe(
      "trim=start_frame=0:end_frame=600,setpts=PTS-STARTPTS,crop=1280:720:0:0,fps=15,scale=320:144:flags=lanczos,setsar=1,format=gbrp",
    );
    expect(picture.keptWidth).toBe(1280);
    expect(picture.keptHeight).toBe(720);
  });

  it("derives the frame from a cropped 4:3 window", () => {
    const picture = resolvePicture(probe(), {
      ...pictureDefaults,
      crop: { left: 160, top: 0, right: 160, bottom: 0 },
    });
    expect(picture.keptWidth).toBe(960);
    expect(picture.keptHeight).toBe(720);
    expect(picture).toMatchObject({ width: 320, height: 200 });
    expect(picture.chain).toContain("crop=960:720:160:0");
  });

  it("snaps crop insets so the kept frame stays even", () => {
    const picture = resolvePicture(probe(), {
      ...pictureDefaults,
      crop: { left: 1, top: 3, right: 0, bottom: 0 },
    });
    expect(picture.crop).toEqual({ left: 0, top: 2, right: 0, bottom: 0 });
    expect(picture.keptWidth % 2).toBe(0);
    expect(picture.keptHeight % 2).toBe(0);
  });

  it("fits a 4:3 frame to 320×200", () => {
    const picture = resolvePicture(probe({ width: 640, height: 480 }), pictureDefaults);
    expect(picture).toMatchObject({ width: 320, height: 200 });
  });

  it("shrinks the width when the fitted height would pass 200", () => {
    const picture = resolvePicture(probe({ width: 100, height: 1000 }), pictureDefaults);
    expect(picture.height).toBe(200);
    expect(picture.width).toBe(24);
    expect(picture.width % 8).toBe(0);
  });

  it("inserts the light hqdn3d pass when denoise is on", () => {
    expect(filterChain(320, 200, 15, true, {
      startFrame: 0,
      endFrame: 29,
      crop: { left: 0, top: 0, right: 0, bottom: 0 },
      kept: { width: 640, height: 480 },
    })).toBe(
      "trim=start_frame=0:end_frame=30,setpts=PTS-STARTPTS,crop=640:480:0:0,fps=15,scale=320:200:flags=lanczos,setsar=1,hqdn3d=2:1.5:3:2.25,format=gbrp",
    );
  });
});

describe("scenes", () => {
  it("keeps cuts that are at least the minimum length apart", () => {
    const text = [
      "frame:0 pts:0 pts_time:0",
      "lavfi.scd.time=0",
      "frame:10 pts:10 pts_time:0.6",
      "frame:90 pts:90 pts_time:6",
      "frame:100 pts:100 pts_time:6.6",
      "frame:210 pts:210 pts_time:14",
    ].join("\n");
    expect(minSceneFrames(1, 15)).toBe(15);
    expect(cutsFromScd(text, 15)).toEqual([90, 210]);
    expect(moveCut([90, 210], 0, 40, 300)).toEqual([40, 210]);
    expect(moveCut([90, 210], 0, 0, 300)).toEqual([1, 210]);
    expect(moveCut([90, 210], 1, 500, 300)).toEqual([90, 299]);
    expect(moveCut([90, 210], 1, 500, 300)).toHaveLength(2);
    const ranges = sceneRanges([90, 210], 300);
    expect(ranges.map(formatRange)).toEqual([
      "frames 0–89",
      "frames 90–209",
      "frames 210–299",
    ]);
  });
});

describe("graphs and argv", () => {
  const picture = resolvePicture(probe(), pictureDefaults);

  it("builds the analyze graph and ffmpeg arguments", () => {
    const graph = analyzeGraph(picture.chain, [90, 210], 3, "2x2", 1.6, 2, (i) => `/work/scene_${i}.sth`);
    expect(graph).toContain("segment=frames=90|210[s0][s1][s2];");
    expect(graph).toContain("sthist=file=/work/scene_1.sth:pattern=2x2:gamma=1.6:y_scale=2,setpts=PTS-STARTPTS[o1];");
    expect(graph).toContain("[o0][o1][o2]concat=n=3:v=1:a=0[v]");
    const args = analyzeArgs("/session/input", picture, [90, 210], 3, { pattern: "2x2", gamma: 1.6, yScale: 2 });
    expect(args[0]).toBe("ffmpeg");
    expect(args).toContain("-map");
    expect(args).toContain("[v]");
    expect(args).toContain("-filter_complex_threads");
  });

  it("builds a single-scene encode without segment", () => {
    const graph = encodeGraph(picture.chain, [], 1, (i) => `/work/scene_${i}.stp`);
    expect(graph.startsWith(`[0:v:0]${picture.chain}[s0];`)).toBe(true);
    expect(graph).toContain("stdither=file=/work/scene_0.stp[o0];");
    expect(graph.trim().endsWith("concat=n=1:v=1:a=0[v]")).toBe(true);
  });

  it("adds STE audio only when the probe found some", () => {
    const silent = encodeStvArgs("/session/input", picture, [], 1, { quality: "high", effort: "thorough" }, false, 30);
    expect(silent).not.toContain("pcm_s8");
    expect(silent).toContain("-an");
    const withAudio = encodeStvArgs("/session/input", picture, [], 1, { quality: "high", effort: "thorough" }, true, 30);
    expect(withAudio).toContain("pcm_s8");
    expect(withAudio).toContain("pipe:2");
    expect(withAudio).toContain(
      "atrim=start=0.000000:end=20.000000,asetpts=PTS-STARTPTS,aresample=12517:filter_size=256:phase_shift=12:cutoff=0.97:dither_method=triangular_hp,aformat=channel_layouts=mono",
    );
  });

  it("trims audio to a short source range", () => {
    const clip = resolvePicture(probe(), { ...pictureDefaults, startFrame: 90, endFrame: 119 });
    const args = encodeStvArgs("/session/input", clip, [], 1, { quality: "medium", effort: "normal" }, true, 30);
    expect(args).toContain(
      "atrim=start=3.000000:end=4.000000,asetpts=PTS-STARTPTS,aresample=12517:filter_size=256:phase_shift=12:cutoff=0.97:dither_method=triangular_hp,aformat=channel_layouts=mono",
    );
  });

  it("asks stv-palopt to continue when a solution already exists", () => {
    const first = paloptArgs(0, { effort: "normal", lambda: 0.6, targets: 256, weightsOnly: false }, "2x2", 1.6, 2, false);
    expect(first).toContain("--seed");
    expect(first).not.toContain("--continue");
    const again = paloptArgs(1, { effort: "thorough", lambda: 0.4, targets: 256, weightsOnly: true }, "2x2", 1.6, 2, true);
    expect(again).toEqual(expect.arrayContaining(["--continue", "/work/scene_1.stp", "--weights-only"]));
  });

  it("detects scenes with the picture chain", () => {
    const args = sceneDetectArgs("/session/input", picture.chain, 10, picture.videoStream);
    expect(args).toContain("0:v:0");
    expect(args).toContain(`${picture.chain},scdet=t=10,metadata=mode=print:key=lavfi.scd.time:file=/work/scd.txt`);
    expect(args).toContain("pipe:2");
  });

  it("slices a five second preview and shifts the cuts it crosses", () => {
    const span = previewSpan(probe(), picture, 90);
    expect(span.seek).toBeCloseTo(3);
    expect(span.duration).toBe(5);
    expect(span.outOffset).toBe(45);
    expect(span.outLength).toBe(75);
    const window = scenesInWindow([90, 210], span.outOffset, span.outLength);
    expect(window.indexes).toEqual([0, 1]);
    expect(window.localCuts).toEqual([45]);
    const scale = blockScale(4, picture.width, picture.height);
    expect(scale).toMatchObject({ sx: 4, sy: 5, width: 1280, height: 720 });
    const graph = ditherPreviewGraph("fps=15,format=gbrp", window.localCuts, window.indexes, (i) => `/work/scene_${i}.stp`, scale);
    expect(graph).toContain("segment=frames=45[s0][s1]");
    expect(graph).toContain("stdither=file=/work/scene_0.stp");
    expect(graph).toContain("stdither=file=/work/scene_1.stp");
    expect(graph).toContain("scale=1280:720:flags=neighbor");
    const args = previewScenesArgs(picture, span, true);
    expect(args).toContain("-ss");
    expect(args).toContain("pipe:2");
    expect(args).toContain("/work/preview.mp4");
    expect(args).toContain("0:v:0");
    expect(args.indexOf("0:v:0")).toBeLessThan(args.indexOf("0:a:0"));
  });
});

describe("chooseScale", () => {
  it("turns 4× on 320×200 into 1280×1000", () => {
    expect(chooseScale(4, 320, 200)).toMatchObject({ n: 4, sx: 4, sy: 5, width: 1280, height: 1000, fitsSocial: true });
  });

  it("turns 4× on 320×144 into 1280×720", () => {
    const scale = chooseScale(4, 320, 144);
    expect(scale).toMatchObject({ sx: 4, sy: 5, width: 1280, height: 720, fitsSocial: true });
    const args = encodeMp4Args(scale.width, scale.height, 15, true);
    expect(args).toContain("scale=1280:720:flags=neighbor,setsar=1,format=yuv420p");
    expect(args).toContain("libx264");
    expect(args).toContain("open-gop=0");
    expect(args).toContain("+faststart");
    expect(args).toContain("128k");
  });

  it("keeps a scale whose frame is outside common social-network sizes", () => {
    const scale = chooseScale(5, 320, 200);
    expect(scale).toMatchObject({ n: 5, sx: 5, sy: 6, width: 1600, height: 1200, fitsSocial: false });
  });

  it("caps frame rate above 60", () => {
    expect(encodeMp4Args(1280, 720, 120, false).join(" ")).toContain("fps=60,scale=1280:720:flags=neighbor");
    expect(encodeMp4Args(1280, 720, 15, false).join(" ")).not.toContain("fps=60");
    expect(encodeMp4Args(1280, 720, 15, false)).toContain("-an");
  });
});

describe("parse", () => {
  it("reads a ffprobe default report", () => {
    const text = `
[STREAM]
codec_name=h264
codec_type=video
width=1280
height=720
sample_aspect_ratio=1:1
r_frame_rate=30/1
avg_frame_rate=30/1
[/STREAM]
[STREAM]
codec_name=aac
codec_type=audio
[/STREAM]
[FORMAT]
duration=20.5
[/FORMAT]
`;
    expect(parseProbe("trailer.mp4", text)).toMatchObject({
      width: 1280,
      height: 720,
      sar: 1,
      duration: 20.5,
      fps: 30,
      videoCodec: "h264",
      videoStream: 0,
      videoSupported: true,
      audioCodec: "aac",
      hasAudio: true,
      warning: null,
    });
  });

  it("uses the default picture when an MKV starts with cover art", () => {
    const text = `
[STREAM]
codec_name=mjpeg
codec_type=video
width=600
height=800
sample_aspect_ratio=1:1
r_frame_rate=25/1
avg_frame_rate=25/1
DISPOSITION:default=0
DISPOSITION:attached_pic=0
[/STREAM]
[STREAM]
codec_name=h264
codec_type=video
width=1920
height=1080
sample_aspect_ratio=1:1
r_frame_rate=24/1
avg_frame_rate=24/1
DISPOSITION:default=1
DISPOSITION:attached_pic=0
[/STREAM]
[STREAM]
codec_name=aac
codec_type=audio
[/STREAM]
[FORMAT]
duration=4
[/FORMAT]
`;
    expect(parseProbe("episode.mkv", text)).toMatchObject({
      width: 1920,
      height: 1080,
      videoCodec: "h264",
      videoStream: 1,
      fps: 24,
    });
  });

  it("warns when a stream cannot be decoded and leaves that audio out", () => {
    expect(codecSupport("prores", "qdm2", false, false)).toEqual({
      hasAudio: false,
      videoSupported: false,
      warning: "The video codec prores could not be decoded. Later steps will fail. The audio codec qdm2 could not be decoded. The picture can still be converted without sound.",
    });
    expect(codecSupport("h264", "qdm2", true, false)).toEqual({
      hasAudio: false,
      videoSupported: true,
      warning: "The audio codec qdm2 could not be decoded. The picture can still be converted without sound.",
    });
    expect(codecSupport("h264", null, true, true)).toEqual({ hasAudio: false, videoSupported: true, warning: null });
  });

  it("checks one frame of a single stream", () => {
    expect(supportArgs("/session/input", "v")).toEqual([
      "ffmpeg", "-nostdin", "-hide_banner", "-v", "error",
      "-threads", "1", "-filter_threads", "1",
      "-i", "/session/input",
      "-map", "0:v:0", "-frames:v", "1", "-c:v", "wrapped_avframe", "-an",
      "-f", "null", "-",
    ]);
    expect(supportArgs("/session/input", "a")).toContain("-vn");
    expect(supportArgs("/session/input", "a")).toContain("quiet");
  });

  it("reads one source frame when the browser cannot play the file", () => {
    expect(stillArgs(12).join(" ")).toContain("trim=start_frame=12:end_frame=13");
    expect(stillArgs(12)).toContain("/work/still.mp4");
  });

  it("counts FLIC frames from the header duration", () => {
    const text = [
      "[STREAM]",
      "codec_name=flic",
      "codec_type=video",
      "width=320",
      "height=200",
      "sample_aspect_ratio=N/A",
      "r_frame_rate=70/3",
      "avg_frame_rate=0/0",
      "[/STREAM]",
      "[FORMAT]",
      "duration=145.971429",
      "[/FORMAT]",
    ].join("\n");
    expect(sourceFrameCount(parseProbe("CHESS.FLI", text))).toBe(3406);
  });

  it("reads histogram headers and solution pens", () => {
    const sth = "STH 1\ngamma 1.6\ny_scale 2\ncell 0.1\npattern 2x2\nframes 90\npixels 4147200\ncells 120\n0 0 0 1 2 3 10\nend\n";
    expect(parseSth(0, sth)).toEqual({ index: 0, frames: 90, pixels: 4147200, cells: 120 });
    expect(() => parseSth(0, "")).toThrow(/version 1 STH/);
    expect(() => parseSth(1, "frames 0\npixels 0\ncells 0\n")).toThrow(/version 1 STH/);
    const pens = Array.from({ length: 16 }, (_, i) => `0x${i.toString(16).padStart(3, "0")}`).join("\n");
    const stp = `STP 1\ncost 0.125\ne1 0.1\ne2 0.2\npens\n${pens}\ntargets 0\n`;
    const parsed = parseStp(0, stp);
    expect(parsed.cost).toBe(0.125);
    expect(parsed.pens).toHaveLength(16);
    expect(steToRgb(0xf00)).toEqual([255, 0, 0]);
    expect(parsed.pens[0].rgb).toEqual([0, 0, 0]);
  });
});
