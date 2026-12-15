import { useEffect, useMemo, useState } from "react";
import { chooseScale, type ScaleChoice } from "../engine/scale";
import type { Probe } from "../engine/types";
import type { Mp4Result } from "../worker/protocol";
import { Console } from "./Console";
import { FileDrop } from "./FileDrop";
import { fileBlob, formatBytes, formatDuration } from "./format";
import { useStudio } from "./useStudio";

export function StvToMp4({ onHome }: { onHome: () => void }) {
  const studio = useStudio();
  const [file, setFile] = useState<File | null>(null);
  const [probe, setProbe] = useState<Probe | null>(null);
  const [scale, setScale] = useState(4);
  const [result, setResult] = useState<Mp4Result | null>(null);

  const choice = useMemo<ScaleChoice | null>(() => {
    if (!probe) return null;
    try {
      return chooseScale(scale, probe.width, probe.height);
    } catch {
      return null;
    }
  }, [probe, scale]);

  const url = useMemo(() => {
    if (!result) return null;
    return URL.createObjectURL(fileBlob(result.bytes, "video/mp4"));
  }, [result]);

  useEffect(() => {
    if (!url) return;
    return () => URL.revokeObjectURL(url);
  }, [url]);

  async function runProbe() {
    if (!file) return;
    const bytes = new Uint8Array(await file.arrayBuffer());
    const probed = await studio.run<Probe>({ op: "probe", payload: { name: file.name, bytes } });
    setProbe(probed);
    setResult(null);
  }

  async function runEncode() {
    if (!file) return;
    const bytes = new Uint8Array(await file.arrayBuffer());
    const encoded = await studio.run<Mp4Result>({
      op: "encode-mp4",
      payload: { name: file.name, bytes, scale },
    });
    setProbe(encoded.probe);
    setResult(encoded);
  }

  return (
    <div>
      <div className="steps">
        <button type="button" onClick={onHome}>STV Studio</button>
        <span className="crumb-sep" aria-hidden="true">›</span>
        <button type="button" aria-current="step">Decode STV</button>
      </div>
      <section className="panel">
      <p className="lede">
        Each ST pixel becomes a solid block. The vertical scale is the nearest integer to the ST low-resolution aspect, 5/6.
      </p>
      <FileDrop
        label="Choose an .stv file"
        accept=".stv,application/octet-stream"
        file={file}
        onFile={(next) => {
          setFile(next);
          setProbe(null);
          setResult(null);
        }}
      />
      <div className="fields">
        <label>
          Scale
          <input
            type="number"
            min={1}
            max={16}
            step={1}
            value={scale}
            onChange={(event) => {
              setScale(Number(event.target.value));
              setResult(null);
            }}
          />
        </label>
      </div>
      {choice && (
        <div className="result">
          <dl>
            <dt>Blocks</dt><dd>{choice.sx}×{choice.sy}</dd>
            <dt>Output</dt><dd>{choice.width}×{choice.height}</dd>
            <dt>Scale</dt><dd>{choice.n}×</dd>
          </dl>
          {!choice.fitsSocial && (
            <p className="warn">This size is outside what some social networks accept (32×32 to 1280×1024).</p>
          )}
        </div>
      )}
      <div className="actions" style={{ marginTop: 16 }}>
        <button type="button" className="secondary" disabled={!file || studio.running} onClick={() => void runProbe()}>
          {studio.running && !result ? "Reading…" : "Read file"}
        </button>
        <button type="button" className="primary" disabled={!file || studio.running} onClick={() => void runEncode()}>
          {studio.running ? "Encoding…" : "Encode MP4"}
        </button>
      </div>
      {result && url && (
        <div className="result">
          <video className="player" controls src={url} />
          <p>{result.name}, {formatBytes(result.bytes.byteLength)}</p>
          <a className="download" href={url} download={result.name}>Download {result.name}</a>
        </div>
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
