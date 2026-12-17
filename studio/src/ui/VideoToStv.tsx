import { useEffect, useMemo, useRef, useState, type CSSProperties } from "react";
import { outputFrameCount } from "../engine/parse";
import { clampCrop, conversionDuration, resolvePicture, sourceFps, sourceFrameCount } from "../engine/picture";
import { outputFrameToSource } from "../engine/preview";
import { blockScale } from "../engine/scale";
import { formatRange, moveCut, sceneRanges } from "../engine/scenes";
import {
  analyzeDefaults,
  encodeDefaults,
  paletteDefaults,
  pictureDefaults,
  sceneDefaults,
  type AnalyzeParams,
  type CropInsets,
  type EncodeParams,
  type HistSummary,
  type PaletteParams,
  type PaletteSummary,
  type PictureParams,
  type PictureRecord,
  type Probe,
  type SceneParams,
  type SceneRecord,
} from "../engine/types";
import type { EncodedFile } from "../worker/protocol";
import { Console } from "./Console";
import { CropStage } from "./CropStage";
import { FileDrop } from "./FileDrop";
import { Filmstrip } from "./Filmstrip";
import { formatBytes, formatDuration, mediaUrl } from "./format";
import { useStudio } from "./useStudio";

function formatCost(value: number): string {
  return value.toPrecision(4);
}

function costStatus(previous: PaletteSummary[] | null, next: PaletteSummary[]): string {
  const after = next.reduce((sum, item) => sum + item.cost, 0);
  const afterText = formatCost(after);
  if (!previous) return `Cost ${afterText}.`;
  const before = previous.reduce((sum, item) => sum + item.cost, 0);
  const beforeText = formatCost(before);
  if (beforeText === afterText) return `Cost unchanged at ${afterText}.`;
  if (after < before) return `Cost reduced from ${beforeText} to ${afterText}.`;
  return `Cost increased from ${beforeText} to ${afterText}.`;
}

const STEPS = ["source", "picture", "scenes", "colors", "encode"] as const;
type Step = (typeof STEPS)[number];

const STEP_LABEL: Record<Step, string> = {
  source: "Encode STV",
  picture: "Picture",
  scenes: "Scenes",
  colors: "Colors",
  encode: "Encode",
};

export function VideoToStv({ onHome }: { onHome: () => void }) {
  const studio = useStudio();
  const [step, setStep] = useState<Step>("source");
  const [file, setFile] = useState<File | null>(null);
  const [probe, setProbe] = useState<Probe | null>(null);
  const [pictureParams, setPictureParams] = useState<PictureParams>(pictureDefaults);
  const [sceneParams, setSceneParams] = useState<SceneParams>(sceneDefaults);
  const [picture, setPicture] = useState<PictureRecord | null>(null);
  const [scenes, setScenes] = useState<SceneRecord | null>(null);
  const [analyzeParams, setAnalyzeParams] = useState<AnalyzeParams>(analyzeDefaults);
  const [hists, setHists] = useState<HistSummary[] | null>(null);
  const [paletteParams, setPaletteParams] = useState<PaletteParams>(paletteDefaults);
  const [palettes, setPalettes] = useState<PaletteSummary[] | null>(null);
  const [costNote, setCostNote] = useState<string | null>(null);
  const [coloring, setColoring] = useState(false);
  const [encodeParams, setEncodeParams] = useState<EncodeParams>(encodeDefaults);
  const [encoded, setEncoded] = useState<EncodedFile | null>(null);
  const [playhead, setPlayhead] = useState(0);
  const [previewClip, setPreviewClip] = useState<EncodedFile | null>(null);
  const [thumbs, setThumbs] = useState<EncodedFile | null>(null);
  const [still, setStill] = useState<EncodedFile | null>(null);
  const [foreign, setForeign] = useState(false);
  const askedThumbs = useRef(false);
  const probeRequest = useRef<File | null>(null);
  const pendingPreview = useRef<number | null>(null);
  const playheadRef = useRef(0);
  const mediaJob = useRef(Promise.resolve());
  const [previewing, setPreviewing] = useState(false);

  const resolved = useMemo(() => {
    if (!probe) return null;
    try {
      return { picture: resolvePicture(probe, pictureParams), error: null as string | null };
    } catch (err) {
      return { picture: null, error: err instanceof Error ? err.message : String(err) };
    }
  }, [probe, pictureParams]);

  const sourceUrl = useMemo(() => (file ? URL.createObjectURL(file) : null), [file]);
  const downloadUrl = useMemo(() => (encoded ? mediaUrl(encoded.file) : null), [encoded]);
  const previewUrl = useMemo(() => (previewClip ? mediaUrl(previewClip.file, "video/mp4") : null), [previewClip]);
  const thumbsUrl = useMemo(() => (thumbs ? mediaUrl(thumbs.file, "video/mp4") : null), [thumbs]);
  const stillUrl = useMemo(() => (still ? mediaUrl(still.file, "video/mp4") : null), [still]);

  useEffect(() => {
    return () => {
      if (sourceUrl) URL.revokeObjectURL(sourceUrl);
    };
  }, [sourceUrl]);
  useEffect(() => {
    return () => {
      if (downloadUrl) URL.revokeObjectURL(downloadUrl);
    };
  }, [downloadUrl]);
  useEffect(() => {
    return () => {
      if (previewUrl) URL.revokeObjectURL(previewUrl);
    };
  }, [previewUrl]);
  useEffect(() => {
    return () => {
      if (thumbsUrl) URL.revokeObjectURL(thumbsUrl);
    };
  }, [thumbsUrl]);
  useEffect(() => {
    return () => {
      if (stillUrl) URL.revokeObjectURL(stillUrl);
    };
  }, [stillUrl]);
  useEffect(() => {
    if (!palettes) setCostNote(null);
  }, [palettes]);

  function chooseOtherFile() {
    probeRequest.current = null;
    setFile(null);
    setStep("source");
    setPlayhead(0);
    playheadRef.current = 0;
    askedThumbs.current = false;
    setForeign(false);
    setStill(null);
    clearAfter("source");
  }

  function clearAfter(from: Step) {
    const index = STEPS.indexOf(from);
    if (index < 1) setProbe(null);
    if (index < 2) setPicture(null);
    if (index < 3) setScenes(null);
    if (index < 4) {
      setHists(null);
      setPalettes(null);
    }
    if (index < 5) setEncoded(null);
    setPreviewClip(null);
  }

  function editPicture(next: PictureParams) {
    const crop = probe ? clampCrop(probe.width, probe.height, next.crop) : next.crop;
    setPictureParams({ ...next, crop });
    setPicture(null);
    setScenes(null);
    setHists(null);
    setPalettes(null);
    setEncoded(null);
    setPreviewClip(null);
  }

  function done(target: Step): boolean {
    if (target === "source") return probe !== null;
    if (target === "picture") return probe !== null;
    if (target === "scenes") return picture !== null;
    if (target === "colors") return scenes !== null;
    return palettes !== null;
  }

  async function runProbe(next: File) {
    probeRequest.current = next;
    setFile(next);
    clearAfter("source");
    try {
      const result = await studio.run<Probe>({ op: "probe", payload: { name: next.name, file: next } });
      if (probeRequest.current !== next) return;
      setProbe(result);
      setPictureParams({ ...pictureDefaults, width: pictureParams.width, height: pictureParams.height, par: pictureParams.par, fps: pictureParams.fps, denoise: pictureParams.denoise });
      setPicture(null);
      setScenes(null);
      setHists(null);
      setPalettes(null);
      setEncoded(null);
      setPreviewClip(null);
      setThumbs(null);
      setStill(null);
      setForeign(false);
      setPlayhead(0);
      playheadRef.current = 0;
    } catch {
      /* The studio client already shows the failure. */
    }
  }

  function enqueueMedia(work: () => Promise<void>) {
    mediaJob.current = mediaJob.current.then(work, work);
  }

  function readStill(frame: number) {
    enqueueMedia(async () => {
      try {
        const result = await studio.run<EncodedFile>({ op: "still", payload: { frame } });
        setStill(result);
      } catch {
        /* The studio client already shows the failure. */
      }
    });
  }

  async function runScenes() {
    if (!resolved?.picture) return;
    const result = await studio.run<{ picture: PictureRecord; scenes: SceneRecord }>({
      op: "scenes",
      payload: { picture: pictureParams, scene: sceneParams },
    });
    setPicture(result.picture);
    setScenes(result.scenes);
    setHists(null);
    setPalettes(null);
    setEncoded(null);
    setPreviewClip(null);
  }

  async function runAnalyze(): Promise<HistSummary[] | null> {
    if (!scenes) return null;
    const result = await studio.run<HistSummary[]>({
      op: "analyze",
      payload: { analyze: analyzeParams, cuts: scenes.cuts },
    });
    setHists(result);
    setPalettes(null);
    setEncoded(null);
    setPreviewClip(null);
    return result;
  }

  async function runPalette(histogramsReady = hists !== null): Promise<PaletteSummary[] | null> {
    if (!histogramsReady || !scenes) return null;
    const result = await studio.run<PaletteSummary[]>({
      op: "palette",
      payload: { palette: paletteParams, cuts: scenes.cuts },
    });
    setPalettes(result);
    setEncoded(null);
    setPreviewClip(null);
    return result;
  }

  async function runColors() {
    if (!scenes || coloring) return;
    const previous = palettes;
    setColoring(true);
    try {
      const ready = hists !== null || (await runAnalyze()) !== null;
      if (!ready) return;
      const result = await runPalette(true);
      if (result) setCostNote(costStatus(previous, result));
    } finally {
      setColoring(false);
    }
  }

  async function runEncode() {
    if (!scenes) return;
    const result = await studio.run<EncodedFile>({
      op: "encode-stv",
      payload: { encode: encodeParams, cuts: scenes.cuts },
    });
    setEncoded(result);
  }

  async function renderPreview(frame: number) {
    if (!probe || step === "picture" || step === "source") return;
    if (step !== "scenes" && !scenes) return;
    if ((step === "colors" || step === "encode") && !palettes) return;
    if (studio.running) {
      pendingPreview.current = frame;
      setPreviewing(true);
      return;
    }
    const mode = step === "encode" ? "stv" : step === "colors" ? "colors" : "scenes";
    setPreviewing(true);
    try {
      const result = await studio.run<EncodedFile>({
        op: "preview",
        payload: {
          mode,
          picture: pictureParams,
          playheadFrame: frame,
          cuts: scenes?.cuts ?? [],
          encode: encodeParams,
        },
      });
      setPreviewClip(result);
    } finally {
      const next = pendingPreview.current;
      pendingPreview.current = null;
      if (next !== null && next !== frame) await renderPreview(next);
      else setPreviewing(false);
    }
  }

  function previewScene(index: number) {
    if (!scenes || !probe || !view) return;
    const range = scenes.ranges.find((item) => item.index === index);
    if (!range) return;
    const frame = outputFrameToSource(probe, view, range.start);
    setPlayhead(frame);
    void renderPreview(frame);
  }

  function changeCuts(index: number, frame: number) {
    if (!scenes || !probe || !resolved?.picture) return;
    const count = outputFrameCount(
      conversionDuration(probe, resolved.picture.startFrame, resolved.picture.endFrame),
      resolved.picture.fps,
    ) ?? frame + 1;
    const cuts = moveCut(scenes.cuts, index, frame, count);
    setScenes({
      ...scenes,
      cuts,
      nseg: cuts.length + 1,
      ranges: sceneRanges(cuts, count),
    });
    setHists(null);
    setPalettes(null);
    setEncoded(null);
    setPreviewClip(null);
  }

  const view = resolved?.picture;
  const previewBox = view ? blockScale(4, view.width, view.height) : null;
  const lastFrame = probe ? sourceFrameCount(probe) - 1 : 0;
  const cutMarks = probe && view && scenes
    ? scenes.cuts.map((cut) => outputFrameToSource(probe, view, cut))
    : [];

  return (
    <div>
      <div className="steps" role="tablist">
        <button type="button" onClick={onHome}>STV Studio</button>
        {STEPS.map((name) => [
          <span key={`${name}-sep`} className="crumb-sep" aria-hidden="true">›</span>,
          <button
            key={name}
            type="button"
            aria-current={step === name ? "step" : undefined}
            disabled={!done(name) && step !== name}
            onClick={() => setStep(name)}
          >
            {STEP_LABEL[name]}
          </button>,
        ])}
      </div>
      <section className="panel">
        {probe?.warning && <p className="warn" role="status">{probe.warning}</p>}
        {step !== "source" && probe && view && sourceUrl && previewBox && (
          <>
            {step === "picture" ? (
              <CropStage
                src={foreign && stillUrl ? stillUrl : sourceUrl}
                width={probe.width}
                height={probe.height}
                fps={foreign && stillUrl ? 1 : sourceFps(probe)}
                frame={foreign && stillUrl ? 0 : playhead}
                crop={view.crop}
                onCrop={(crop) => editPicture({ ...pictureParams, crop: clampCrop(probe.width, probe.height, crop) })}
              />
            ) : (
              <PreviewFrame
                url={step === "colors" && !palettes ? null : previewUrl}
                width={previewBox.width}
                height={previewBox.height}
                busy={previewing}
                ratio={studio.ratio}
              />
            )}
            <Filmstrip
            src={sourceUrl}
            fallbackSrc={thumbsUrl}
            fps={sourceFps(probe)}
            viewStart={step === "picture" ? 0 : view.startFrame}
            viewEnd={step === "picture" ? lastFrame : view.endFrame}
            playhead={Math.min(step === "picture" ? lastFrame : view.endFrame, Math.max(step === "picture" ? 0 : view.startFrame, playhead))}
            markers={step === "picture" ? { start: view.startFrame, end: view.endFrame } : null}
            cuts={step === "picture" ? [] : cutMarks}
            onPlayhead={(frame) => {
              playheadRef.current = frame;
              setPlayhead(frame);
            }}
            onCommit={(frame) => {
              playheadRef.current = frame;
              setPlayhead(frame);
              if (foreign) readStill(frame);
              else if (step !== "picture") void renderPreview(frame);
            }}
            onMarker={(which, frame) => {
              if (which === "start") editPicture({ ...pictureParams, startFrame: frame, endFrame: view.endFrame });
              else editPicture({ ...pictureParams, endFrame: frame });
            }}
            onDecodeError={() => {
              if (!probe.videoSupported) return;
              setForeign(true);
              if (askedThumbs.current) return;
              askedThumbs.current = true;
              enqueueMedia(async () => {
                try {
                  const strip = await studio.run<EncodedFile>({ op: "thumbs", payload: {} });
                  setThumbs(strip);
                  const frame = await studio.run<EncodedFile>({ op: "still", payload: { frame: playheadRef.current } });
                  setStill(frame);
                } catch {
                  askedThumbs.current = false;
                }
              });
            }}
          />
          </>
        )}
        {step === "source" && (
          <>
            {probe ? (
              <>
                <div className="probe">
                  <dl>
                    <dt>File</dt><dd>{probe.filename}</dd>
                    <dt>Picture</dt><dd>{probe.width}×{probe.height}</dd>
                    <dt>Video</dt><dd>{probe.videoCodec}</dd>
                    <dt>Sample aspect</dt><dd>{probe.sampleAspect}</dd>
                    <dt>Duration</dt><dd>{probe.duration === null ? "Unknown" : formatDuration(probe.duration)}</dd>
                    <dt>Frames</dt><dd>{probe.duration && probe.duration > 0 ? sourceFrameCount(probe) : "Unknown"}</dd>
                    <dt>Audio</dt><dd>{probe.audioCodec === null ? "None" : probe.hasAudio ? probe.audioCodec : `${probe.audioCodec}, skipped`}</dd>
                  </dl>
                </div>
                <div className="actions">
                  <button type="button" className="secondary" onClick={chooseOtherFile}>Choose other file</button>
                  <button type="button" className="primary" onClick={() => setStep("picture")}>Proceed</button>
                </div>
              </>
            ) : (
              <>
                <FileDrop
                  label="Choose a video"
                  accept="video/*,.mp4,.mkv,.webm,.avi,.mov,.flv,.mpg,.mpeg,.dat,.m1v,.m2v,.vob,.ts,.mts,.m2ts,.wmv,.asf,.ogv,.ogg,.ogm,.divx,.gif,.fli,.flc,.flx,.smk,.bik,.dv,.rm,.rmvb"
                  file={file}
                  onFile={(next) => {
                    if (next) void runProbe(next);
                  }}
                />
              </>
            )}
          </>
        )}
        {step === "picture" && probe && (
          <>
            {view && <p className="kept">Kept input {view.keptWidth}×{view.keptHeight}. Output {view.width}×{view.height} at {view.fps} fps.</p>}
            <PictureFields
              params={pictureParams}
              endShown={view?.endFrame ?? pictureParams.endFrame ?? 0}
              onChange={editPicture}
            />
            {resolved?.error && <p className="error" role="alert">{resolved.error}</p>}
            <div className="actions">
              <button
                type="button"
                className="primary"
                disabled={!view}
                onClick={() => {
                  if (!resolved?.picture) return;
                  setPicture(resolved.picture);
                  setStep("scenes");
                }}
              >
                Continue
              </button>
            </div>
          </>
        )}
        {step === "scenes" && (
          <>
            <p className="lede">Palette changes are allowed only at these cuts. Dotted lines on the strip are the cuts. Release the playhead to preview five seconds of the picture.</p>
            <div className="fields">
              <label>
                Cut threshold
                <input type="number" min={0} max={100} value={sceneParams.threshold} onChange={(event) => { setSceneParams({ ...sceneParams, threshold: Number(event.target.value) }); setScenes(null); setHists(null); setPalettes(null); setEncoded(null); setPreviewClip(null); }} />
              </label>
              <label>
                Minimum scene (seconds)
                <input type="number" min={0} step={0.1} value={sceneParams.minScene} onChange={(event) => { setSceneParams({ ...sceneParams, minScene: Number(event.target.value) }); setScenes(null); setHists(null); setPalettes(null); setEncoded(null); setPreviewClip(null); }} />
              </label>
            </div>
            <div className="actions">
              <button type="button" className="primary" disabled={studio.running || !probe} onClick={() => void runScenes()}>
                {studio.running ? "Detecting…" : scenes ? "Detect again" : "Detect scenes"}
              </button>
              {scenes && <button type="button" className="secondary" onClick={() => setStep("colors")}>Continue</button>}
            </div>
            {scenes && (
              <div className="result">
                <p>{scenes.nseg} scene{scenes.nseg === 1 ? "" : "s"}.</p>
                <ol className="scenes">
                  {scenes.ranges.map((range) => (
                    <li key={range.index}>Scene {range.index + 1}: {formatRange(range)}</li>
                  ))}
                </ol>
                {scenes.cuts.length > 0 && (
                  <div className="fields">
                    {scenes.cuts.map((cut, index) => (
                      <label key={index}>
                        Cut {index + 1}
                        <input type="number" value={cut} onChange={(event) => changeCuts(index, Number(event.target.value))} />
                      </label>
                    ))}
                  </div>
                )}
              </div>
            )}
          </>
        )}
        {step === "colors" && (
          <>
            <div className="fields params">
              <label>
                <span>Pattern</span>
                <select value={analyzeParams.pattern} onChange={(event) => { setAnalyzeParams({ ...analyzeParams, pattern: event.target.value as AnalyzeParams["pattern"] }); setHists(null); setPalettes(null); setEncoded(null); setPreviewClip(null); }}>
                  <option value="2x2">2×2</option>
                  <option value="4x4">4×4</option>
                </select>
                <span className="hint">Bayer dither pattern. 2×2 uses a simpler pattern. 4×4 shows more shades.</span>
              </label>
              <label>
                <span>Gamma</span>
                <input type="number" min={0.1} step={0.1} value={analyzeParams.gamma} onChange={(event) => { setAnalyzeParams({ ...analyzeParams, gamma: Number(event.target.value) }); setHists(null); setPalettes(null); setEncoded(null); setPreviewClip(null); }} />
                <span className="hint">Gamma correction. 1 is linear. Values above 1 emphasize highlights. Values below 1 emphasize shadows.</span>
              </label>
              <label>
                <span>Luma scale</span>
                <input type="number" min={0.01} step={0.1} value={analyzeParams.yScale} onChange={(event) => { setAnalyzeParams({ ...analyzeParams, yScale: Number(event.target.value) }); setHists(null); setPalettes(null); setEncoded(null); setPreviewClip(null); }} />
                <span className="hint">1 emphasizes color. 2 emphasizes luminance.</span>
              </label>
              <label>
                <span>Effort</span>
                <select value={paletteParams.effort} onChange={(event) => setPaletteParams({ ...paletteParams, effort: event.target.value as PaletteParams["effort"] })}>
                  <option value="fast">Fast</option>
                  <option value="normal">Normal</option>
                  <option value="thorough">Thorough</option>
                </select>
                <span className="hint">Palette optimization effort.</span>
              </label>
              <label>
                <span>Noise/mix blend</span>
                <input type="number" min={0} max={1} step={0.05} value={paletteParams.lambda} onChange={(event) => setPaletteParams({ ...paletteParams, lambda: Number(event.target.value) })} />
                <span className="hint">0 is no dither and the worst colors. 1 is full dither and the best colors.</span>
              </label>
              <label>
                <span>Targets</span>
                <input type="number" min={0} step={1} value={paletteParams.targets} onChange={(event) => setPaletteParams({ ...paletteParams, targets: Number(event.target.value) })} />
                <span className="hint">Intermediate number of colors the optimizer aims for.</span>
              </label>
            </div>
            <div className="actions">
              <button type="button" className="primary" disabled={coloring || studio.running || !scenes} onClick={() => void runColors()}>
                {coloring ? "Working…" : hists ? "Optimize further" : "Analyze and optimize"}
              </button>
              {palettes && <button type="button" className="secondary" onClick={() => setStep("encode")}>Continue</button>}
            </div>
            {costNote && <p className="kept">{costNote}</p>}
            {palettes && (
              <div className="palettes">
                {palettes.map((palette) => (
                  <div className="palette-block" key={palette.index}>
                    <p className="palette-title">Scene {palette.index + 1}, cost {palette.cost.toPrecision(4)}</p>
                    <div className="palette-row">
                      <div className="swatches">
                        {palette.pens.map((pen, penIndex) => (
                          <span
                            key={`${palette.index}-${penIndex}`}
                            className="swatch"
                            title={`0x${pen.word.toString(16).padStart(3, "0")}`}
                            style={{ background: `rgb(${pen.rgb[0]} ${pen.rgb[1]} ${pen.rgb[2]})` }}
                          />
                        ))}
                      </div>
                      <button type="button" className="secondary" disabled={studio.running} onClick={() => previewScene(palette.index)}>Preview</button>
                    </div>
                  </div>
                ))}
              </div>
            )}
          </>
        )}
        {step === "encode" && (
          <>
            <div className="fields params cols-2">
              <label>
                <span>Quality</span>
                <select value={encodeParams.quality} onChange={(event) => { setEncodeParams({ ...encodeParams, quality: event.target.value as EncodeParams["quality"] }); setEncoded(null); setPreviewClip(null); }}>
                  <option value="low">Low</option>
                  <option value="medium">Medium</option>
                  <option value="high">High</option>
                </select>
                <span className="hint">Low updates 32 tiles per frame, the lowest bandwidth. Medium updates 64. High updates 128, the highest bandwidth.</span>
              </label>
              <label>
                <span>Effort</span>
                <select value={encodeParams.effort} onChange={(event) => { setEncodeParams({ ...encodeParams, effort: event.target.value as EncodeParams["effort"] }); setEncoded(null); setPreviewClip(null); }}>
                  <option value="fast">Fast</option>
                  <option value="normal">Normal</option>
                  <option value="thorough">Thorough</option>
                </select>
                <span className="hint">Fast looks ahead 1 frame. Normal looks ahead 3. Thorough looks ahead 7.</span>
              </label>
            </div>
            <div className="actions aligned">
              <button type="button" className="primary" disabled={studio.running || !palettes} onClick={() => void runEncode()}>
                {studio.running ? "Encoding…" : encoded ? "Encode again" : "Encode STV"}
              </button>
            </div>
            {encoded && downloadUrl && (
              <div className="result">
                <p>{encoded.name}, {formatBytes(encoded.file.size)}</p>
                <a className="download" href={downloadUrl} download={encoded.name}>Download {encoded.name}</a>
              </div>
            )}
          </>
        )}
        {studio.running && (
          <div className="status" role="status" aria-live="polite">
            <div className="status-track">
              <div
                className={studio.ratio === null ? "status-bar indeterminate" : "status-bar"}
                style={studio.ratio === null ? undefined : { width: `${Math.round(studio.ratio * 100)}%` }}
              />
            </div>
            <p>
              {studio.status}
              {studio.ratio === null ? ` · ${formatDuration(studio.elapsed / 1000)}` : ""}
            </p>
          </div>
        )}
        <Console text={studio.log} />
        {studio.error && <p className="error" role="alert">{studio.error}</p>}
      </section>
    </div>
  );
}

function PreviewFrame({ url, width, height, busy, ratio }: { url: string | null; width: number; height: number; busy: boolean; ratio: number | null }) {
  const style = { "--preview-w": width, "--preview-h": height } as CSSProperties;
  return (
    <div className="preview-slot" style={style}>
      {url ? <video className="player" controls src={url} /> : <div className="preview-standin" />}
      {busy && (
        <div className="preview-overlay">
          <p>Generating…</p>
          <div className="status-track preview-progress">
            <div
              className={ratio === null ? "status-bar indeterminate" : "status-bar"}
              style={ratio === null ? undefined : { width: `${Math.round(ratio * 100)}%` }}
            />
          </div>
        </div>
      )}
    </div>
  );
}

function PictureFields({
  params,
  endShown,
  onChange,
}: {
  params: PictureParams;
  endShown: number;
  onChange: (next: PictureParams) => void;
}) {
  const heightValue = params.height === "auto" ? "" : String(params.height);
  const crop = params.crop;
  function setCrop(part: Partial<CropInsets>) {
    onChange({ ...params, crop: { ...crop, ...part } });
  }
  return (
    <>
      <section className="field-group">
        <h3>Crop rectangle</h3>
        <div className="fields">
          <label>
            Left
            <input type="number" min={0} step={2} value={crop.left} onChange={(event) => setCrop({ left: Number(event.target.value) })} />
          </label>
          <label>
            Top
            <input type="number" min={0} step={2} value={crop.top} onChange={(event) => setCrop({ top: Number(event.target.value) })} />
          </label>
          <label>
            Right
            <input type="number" min={0} step={2} value={crop.right} onChange={(event) => setCrop({ right: Number(event.target.value) })} />
          </label>
          <label>
            Bottom
            <input type="number" min={0} step={2} value={crop.bottom} onChange={(event) => setCrop({ bottom: Number(event.target.value) })} />
          </label>
        </div>
      </section>
      <section className="field-group">
        <h3>Clip begin/end</h3>
        <div className="fields">
          <label>
            Start frame
            <input type="number" min={0} step={1} value={params.startFrame} onChange={(event) => onChange({ ...params, startFrame: Number(event.target.value) })} />
          </label>
          <label>
            End frame
            <input type="number" min={0} step={1} value={params.endFrame ?? endShown} onChange={(event) => onChange({ ...params, endFrame: Number(event.target.value) })} />
          </label>
        </div>
      </section>
      <section className="field-group">
        <h3>Dimensions</h3>
        <div className="fields">
          <label>
            Width
            <input type="number" min={8} step={8} value={params.width} onChange={(event) => onChange({ ...params, width: Number(event.target.value) })} />
          </label>
          <label>
            Height
            <input
              type="number"
              min={8}
              max={256}
              step={8}
              placeholder="auto"
              value={heightValue}
              onChange={(event) => {
                const text = event.target.value;
                onChange({ ...params, height: text === "" ? "auto" : Number(text) });
              }}
            />
          </label>
          <label>
            Pixel aspect
            <input value={params.par} onChange={(event) => onChange({ ...params, par: event.target.value })} />
          </label>
        </div>
      </section>
      <section className="field-group">
        <h3>Temporal</h3>
        <div className="fields">
          <label>
            Frame rate
            <input type="number" min={1} max={255} step={1} value={params.fps} onChange={(event) => onChange({ ...params, fps: Number(event.target.value) })} />
          </label>
          <label>
            Denoise
            <select
              value={params.denoise ? "light" : "off"}
              onChange={(event) => onChange({ ...params, denoise: event.target.value === "light" })}
            >
              <option value="off">Off</option>
              <option value="light">Light denoise</option>
            </select>
          </label>
        </div>
      </section>
    </>
  );
}
