import { assertAnalyzeParams, assertEncodeParams, assertPaletteParams, assertSceneParams } from "../engine/checks";
import {
  INPUT_PATH,
  MP4_INPUT,
  MP4_OUTPUT,
  PREVIEW_MP4,
  STILL_MP4,
  STV_OUTPUT,
  THUMBS_MP4,
  WORK,
  analyzeArgs,
  encodeMp4Args,
  encodeStvArgs,
  paloptArgs,
  previewColorsArgs,
  previewScenesArgs,
  previewStvArgs,
  previewStvMp4Args,
  probeArgs,
  supportArgs,
  sceneDetectArgs,
  sceneSth,
  sceneStp,
  stillArgs,
  thumbArgs,
} from "../engine/commands";
import { codecSupport, parseProbe, parseSth, parseStp, outputFrameCount } from "../engine/parse";
import { conversionDuration, resolvePicture, sourceFps } from "../engine/picture";
import { previewSpan, scenesInWindow } from "../engine/preview";
import { chooseScale } from "../engine/scale";
import { advanceRatio, describeProgress, emptyProgress, jobFraction, paletteRatio, phaseRatio, takePaletteLine, takeProgressLine } from "../engine/progress";
import { cutsFromScd, minSceneFrames, sceneRanges } from "../engine/scenes";
import type { AnalyzeParams, PictureRecord, Probe, SceneRecord } from "../engine/types";
import { emitLog, getModule, resetModule, setLogListener, type StudioModule } from "./module";
import type { WorkerRequest, WorkerResponse, WorkerResult } from "./protocol";
import { clearStored, forgetMounts, prepareRun, releaseHandles, storedExists, takeStoredFile, type SiteFS } from "./sitefs";

interface Session {
  probe: Probe;
  picture: PictureRecord | null;
  scenes: SceneRecord | null;
  analyze: AnalyzeParams | null;
}

let session: Session | null = null;
let sourceFile: File | null = null;
let mp4File: File | null = null;
let stdout: string[] = [];
let captureStdout = false;
let progressCarry = "";
const progressHooked = new WeakSet<object>();

function watchProgress(mod: StudioModule): void {
  const write = mod.FS.write;
  if (!write || progressHooked.has(mod.FS)) return;
  mod.FS.write = (stream, buffer, offset, length, position, canOwn) => {
    const written = write(stream, buffer, offset, length, position, canOwn);
    // File copies, including the source video, also pass through here.
    // Only the terminal that carries -progress pipe:2 is text.
    if (stream.tty && length > 0 && length < 65536) {
      // Wasm memory is a SharedArrayBuffer, which TextDecoder refuses to read.
      const copy = new Uint8Array(length);
      copy.set(buffer.subarray(offset, offset + length));
      progressCarry += new TextDecoder().decode(copy);
      const end = progressCarry.lastIndexOf("\n");
      if (end >= 0) {
        const ready = progressCarry.slice(0, end);
        progressCarry = progressCarry.slice(end + 1);
        if (/(^|\n)(frame|out_time|progress)=/.test(ready)) emitLog(ready);
      } else if (progressCarry.length > 65536) {
        progressCarry = "";
      }
    }
    return written;
  };
  progressHooked.add(mod.FS);
}

function post(message: WorkerResponse): void {
  self.postMessage(message);
}

function site(mod: StudioModule): SiteFS {
  return mod.FS as unknown as SiteFS;
}

function readText(mod: StudioModule, path: string): string {
  const data = mod.FS.readFile(path);
  const copy = new Uint8Array(data.byteLength);
  copy.set(data);
  return new TextDecoder().decode(copy);
}

function blobsFor(args: readonly string[]): Map<string, Blob> {
  const blobs = new Map<string, Blob>();
  const joined = args.join("\0");
  if (sourceFile && joined.includes(INPUT_PATH)) blobs.set(INPUT_PATH, sourceFile);
  if (mp4File && joined.includes(MP4_INPUT)) blobs.set(MP4_INPUT, mp4File);
  return blobs;
}

function discardModule(): void {
  releaseHandles();
  forgetMounts();
  resetModule();
}

function exitStatus(err: unknown): number | null {
  if (typeof err === "object" && err !== null && "status" in err) {
    const status = (err as { status: unknown }).status;
    if (typeof status === "number") return status;
  }
  if (err instanceof Error && /exit\((\d+)\)/.test(err.message)) {
    return Number(RegExp.$1);
  }
  return null;
}

async function runTool(args: string[], keepStdout: boolean, grab: string[] = []): Promise<{ stdout: string; text: Map<string, string> }> {
  const exec = async (): Promise<number> => {
    const mod = await getModule();
    await prepareRun(site(mod), args, blobsFor(args));
    progressCarry = "";
    watchProgress(mod);
    stdout = [];
    captureStdout = keepStdout;
    try {
      return mod.callMain(args.slice());
    } catch (err) {
      const status = exitStatus(err);
      if (status === null) {
        discardModule();
        throw err;
      }
      return status;
    } finally {
      captureStdout = false;
    }
  };
  let code: number;
  try {
    code = await exec();
  } catch (err) {
    emitLog(`retry after ${err instanceof Error ? err.stack ?? err.message : String(err)}`);
    discardModule();
    code = await exec();
  }
  const text = new Map<string, string>();
  if (code === 0 && grab.length > 0) {
    const mod = await getModule();
    for (const path of grab) {
      if (mod.FS.analyzePath(path).exists) text.set(path, readText(mod, path));
    }
  }
  releaseHandles();
  if (code !== 0) {
    throw new Error(`${args[0]} exited with status ${code}.`);
  }
  return { stdout: stdout.join("\n"), text };
}

function grabbed(text: Map<string, string>, path: string): string {
  const value = text.get(path);
  if (value === undefined) throw new Error(`The tool did not write ${path}.`);
  return value;
}

function requireSession(): Session {
  if (!session) throw new Error("Choose a video first.");
  return session;
}

function syncCuts(current: Session, cuts: number[]): void {
  if (!current.picture || !current.scenes) return;
  if (cuts.length !== current.scenes.cuts.length) {
    throw new Error("Scene cuts can be moved, not added or removed.");
  }
  const frameCount = outputFrameCount(
    conversionDuration(current.probe, current.picture.startFrame, current.picture.endFrame),
    current.picture.fps,
  );
  current.scenes = {
    ...current.scenes,
    cuts,
    nseg: cuts.length + 1,
    ranges: sceneRanges(cuts, frameCount),
  };
}

function selectedDuration(current: Session, picture: PictureRecord): number {
  return conversionDuration(current.probe, picture.startFrame, picture.endFrame);
}

async function probeFile(name: string, file: File, path: string): Promise<Probe> {
  if (path === INPUT_PATH) {
    sourceFile = file;
    await clearStored("work");
  } else {
    mp4File = file;
  }
  const { stdout: text } = await runTool(probeArgs(path), true);
  const probe = parseProbe(name, text);
  const videoOk = await streamDecodes(path, "v", probe.videoStream);
  const audioOk = probe.audioCodec === null ? true : await streamDecodes(path, "a");
  const support = codecSupport(probe.videoCodec, probe.audioCodec, videoOk, audioOk);
  return { ...probe, hasAudio: support.hasAudio, warning: support.warning, videoSupported: support.videoSupported };
}

async function streamDecodes(path: string, stream: "v" | "a", videoStream = 0): Promise<boolean> {
  try {
    await runTool(supportArgs(path, stream, videoStream), false);
    return true;
  } catch {
    return false;
  }
}

async function requireStored(path: string, message: string): Promise<void> {
  if (!(await storedExists(path))) throw new Error(message);
}

async function handle(request: WorkerRequest): Promise<WorkerResult> {
  const progress = emptyProgress();
  let duration: number | null = null;
  let expectedFrames: number | null = null;
  let phaseStart = 0;
  let phaseEnd = 1;
  let ratioHigh = 0;
  let paletteScene = 0;
  let paletteCount = 1;

  function showFraction(local: number) {
    ratioHigh = advanceRatio(ratioHigh, phaseRatio(phaseStart, phaseEnd, local));
    const described = describeProgress(progress, duration, ratioHigh);
    post({ id: request.id, type: "status", line: described.line, ratio: ratioHigh });
  }

  function beginPhase(start: number, end: number, frames: number | null, line: string) {
    phaseStart = start;
    phaseEnd = end;
    expectedFrames = frames;
    Object.assign(progress, emptyProgress());
    ratioHigh = advanceRatio(ratioHigh, start);
    post({ id: request.id, type: "status", line, ratio: ratioHigh });
  }

  setLogListener((line) => {
    if (captureStdout) stdout.push(line);
    const palette = takePaletteLine(line);
    if (palette) {
      const ratio = advanceRatio(ratioHigh, paletteRatio(paletteScene, paletteCount, palette.done, palette.total));
      ratioHigh = ratio;
      post({
        id: request.id,
        type: "status",
        line: `Solving palettes · scene ${paletteScene + 1} of ${paletteCount} · ${Math.round(ratio * 100)}%`,
        ratio,
      });
      return;
    }
    const kind = takeProgressLine(line, progress);
    if (kind === "end") {
      showFraction(1);
      return;
    }
    if (kind !== "ignore" && (progress.frame !== null || progress.time !== null)) {
      const local = jobFraction(progress, expectedFrames, duration);
      if (local !== null) showFraction(local);
    }
    if (kind !== "ignore") return;
    post({ id: request.id, type: "log", line });
  });
  switch (request.op) {
    case "probe": {
      session = {
        probe: await probeFile(request.payload.name, request.payload.file, INPUT_PATH),
        picture: null,
        scenes: null,
        analyze: null,
      };
      return session.probe;
    }
    case "scenes": {
      const current = requireSession();
      assertSceneParams(request.payload.scene);
      const picture = resolvePicture(current.probe, request.payload.picture);
      await clearStored("work");
      current.picture = picture;
      current.scenes = null;
      current.analyze = null;
      duration = selectedDuration(current, picture);
      beginPhase(0, 1, outputFrameCount(duration, picture.fps), "Detecting scene cuts. This reads the selected part of the video.");
      const scdPath = `${WORK}/scd.txt`;
      const detected = await runTool(sceneDetectArgs(INPUT_PATH, picture.chain, request.payload.scene.threshold, picture.videoStream), false, [scdPath]);
      const scd = detected.text.get(scdPath) ?? "";
      const minFrames = minSceneFrames(request.payload.scene.minScene, picture.fps);
      const cuts = cutsFromScd(scd, minFrames);
      const scenes: SceneRecord = {
        cuts,
        nseg: cuts.length + 1,
        minFrames,
        ranges: sceneRanges(cuts, outputFrameCount(selectedDuration(current, picture), picture.fps)),
      };
      current.scenes = scenes;
      return { picture, scenes };
    }
    case "analyze": {
      const current = requireSession();
      if (!current.picture || !current.scenes) throw new Error("Detect scenes before analyzing.");
      assertAnalyzeParams(request.payload.analyze);
      syncCuts(current, request.payload.cuts);
      await clearStored("work", "scene_");
      current.analyze = request.payload.analyze;
      duration = selectedDuration(current, current.picture);
      beginPhase(0, 1, outputFrameCount(duration, current.picture.fps), "Collecting histograms. This reads the whole video.");
      const sthPaths = Array.from({ length: current.scenes.nseg }, (_, i) => sceneSth(i));
      const analyzed = await runTool(
        analyzeArgs(INPUT_PATH, current.picture, current.scenes.cuts, current.scenes.nseg, request.payload.analyze),
        false,
        sthPaths,
      );
      const summaries = sthPaths.map((path, i) => parseSth(i, grabbed(analyzed.text, path)));
      return summaries;
    }
    case "palette": {
      const current = requireSession();
      if (!current.scenes || !current.analyze) throw new Error("Analyze the scenes before solving the palette.");
      assertPaletteParams(request.payload.palette);
      syncCuts(current, request.payload.cuts);
      if (request.payload.palette.weightsOnly) {
        for (let i = 0; i < current.scenes.nseg; i++) {
          await requireStored(sceneStp(i), "Solve the palette once before keeping the pens.");
        }
      }
      const summaries = [];
      paletteCount = current.scenes.nseg;
      for (let i = 0; i < current.scenes.nseg; i++) {
        paletteScene = i;
        ratioHigh = advanceRatio(ratioHigh, i / paletteCount);
        post({
          id: request.id,
          type: "status",
          line: `Solving palettes · scene ${i + 1} of ${paletteCount} · ${Math.round(ratioHigh * 100)}%`,
          ratio: ratioHigh,
        });
        const path = sceneStp(i);
        const resume = await storedExists(path);
        const solved = await runTool(paloptArgs(
          i,
          request.payload.palette,
          current.analyze.pattern,
          current.analyze.gamma,
          current.analyze.yScale,
          resume,
        ), false, [path]);
        summaries.push(parseStp(i, grabbed(solved.text, path)));
      }
      return summaries;
    }
    case "encode-stv": {
      const current = requireSession();
      if (!current.picture || !current.scenes) throw new Error("Detect scenes before encoding.");
      assertEncodeParams(request.payload.encode);
      syncCuts(current, request.payload.cuts);
      for (let i = 0; i < current.scenes.nseg; i++) {
        await requireStored(sceneStp(i), `Scene ${i + 1} has no palette yet.`);
      }
      duration = selectedDuration(current, current.picture);
      beginPhase(0, 1, outputFrameCount(duration, current.picture.fps), "Encoding the STV file. This reads the selected part of the video.");
      await runTool(encodeStvArgs(
        INPUT_PATH,
        current.picture,
        current.scenes.cuts,
        current.scenes.nseg,
        request.payload.encode,
        current.probe.hasAudio,
        sourceFps(current.probe),
      ), false);
      const base = current.probe.filename.replace(/\.[^.]+$/, "") || "video";
      return { name: `${base}.stv`, file: await takeStoredFile(STV_OUTPUT) };
    }
    case "encode-mp4": {
      const probed = await probeFile(request.payload.name, request.payload.file, MP4_INPUT);
      const scale = chooseScale(request.payload.scale, probed.width, probed.height);
      duration = probed.duration;
      beginPhase(0, 1, probed.fps === null ? null : outputFrameCount(probed.duration, probed.fps), "Encoding the MP4. This reads the whole file.");
      await runTool(encodeMp4Args(scale.width, scale.height, probed.fps, probed.hasAudio), false);
      const base = request.payload.name.replace(/\.[^.]+$/, "") || "video";
      return { name: `${base}.mp4`, file: await takeStoredFile(MP4_OUTPUT), scale, probe: probed };
    }
    case "thumbs": {
      const current = requireSession();
      await runTool(thumbArgs(current.probe.duration, current.probe.videoStream), false);
      return { name: "thumbs.mp4", file: await takeStoredFile(THUMBS_MP4) };
    }
    case "still": {
      requireSession();
      const frame = request.payload.frame;
      if (!Number.isInteger(frame) || frame < 0) throw new Error("The frame number is not valid.");
      await runTool(stillArgs(frame, requireSession().probe.videoStream), false);
      return { name: "still.mp4", file: await takeStoredFile(STILL_MP4) };
    }
    case "preview": {
      const current = requireSession();
      const picture = resolvePicture(current.probe, request.payload.picture);
      current.picture = picture;
      if (current.scenes) syncCuts(current, request.payload.cuts);
      const span = previewSpan(current.probe, picture, request.payload.playheadFrame);
      duration = span.duration;
      const hasAudio = current.probe.hasAudio;
      if (request.payload.mode === "scenes") {
        beginPhase(0, 1, span.outLength, "Rendering a 5-second preview.");
        await runTool(previewScenesArgs(picture, span, hasAudio), false);
      } else if (request.payload.mode === "colors") {
        if (!current.scenes) throw new Error("Detect scenes before previewing colors.");
        for (let i = 0; i < current.scenes.nseg; i++) {
          await requireStored(sceneStp(i), "Solve every palette before previewing colors.");
        }
        const window = scenesInWindow(current.scenes.cuts, span.outOffset, span.outLength);
        beginPhase(0, 1, span.outLength, "Rendering a 16-color preview.");
        await runTool(previewColorsArgs(picture, span, window.localCuts, window.indexes, hasAudio), false);
      } else {
        if (!current.scenes) throw new Error("Detect scenes before previewing the encode.");
        if (!request.payload.encode) throw new Error("Choose an encode setting first.");
        assertEncodeParams(request.payload.encode);
        for (let i = 0; i < current.scenes.nseg; i++) {
          await requireStored(sceneStp(i), "Solve every palette before previewing the encode.");
        }
        const window = scenesInWindow(current.scenes.cuts, span.outOffset, span.outLength);
        beginPhase(0, 0.9, span.outLength, "Encoding a 5-second STV preview.");
        await runTool(previewStvArgs(
          picture,
          span,
          window.localCuts,
          window.indexes,
          request.payload.encode,
          hasAudio,
        ), false);
        beginPhase(0.9, 1, span.outLength, "Turning the preview into an MP4.");
        await runTool(previewStvMp4Args(picture, hasAudio), false);
      }
      return { name: "preview.mp4", file: await takeStoredFile(PREVIEW_MP4) };
    }
    default:
      throw new Error("Unknown step.");
  }
}

self.onmessage = (event: MessageEvent<WorkerRequest>) => {
  const request = event.data;
  handle(request)
    .then((result) => post({ id: request.id, type: "done", result }))
    .catch((err: unknown) => {
      const message = err instanceof Error ? err.message : String(err);
      post({ id: request.id, type: "error", message });
    });
};
