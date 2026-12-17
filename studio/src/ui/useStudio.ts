import { useEffect, useMemo, useState } from "react";
import { createClient, type StudioClient } from "../worker/client";
import type { WorkerOp, WorkerRequest, WorkerResult } from "../worker/protocol";

const START: Record<WorkerOp["op"], string> = {
  probe: "Reading the file.",
  scenes: "Detecting scene cuts. This reads the whole video.",
  analyze: "Collecting histograms.",
  palette: "Solving palettes.",
  "encode-stv": "Encoding the STV file.",
  "encode-mp4": "Encoding the MP4.",
  preview: "Rendering a 5-second preview.",
  thumbs: "Building the film strip.",
  still: "Reading the selected frame.",
};

export function useStudio(): {
  running: boolean;
  log: string;
  status: string;
  ratio: number | null;
  elapsed: number;
  error: string | null;
  run: <T extends WorkerResult>(request: Omit<WorkerRequest, "id">) => Promise<T>;
} {
  const client = useMemo<StudioClient>(() => createClient(), []);
  const [running, setRunning] = useState(false);
  const [log, setLog] = useState("");
  const [status, setStatus] = useState("");
  const [ratio, setRatio] = useState<number | null>(null);
  const [elapsed, setElapsed] = useState(0);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    if (!running) return;
    const started = Date.now();
    setElapsed(0);
    const timer = setInterval(() => setElapsed(Date.now() - started), 500);
    return () => clearInterval(timer);
  }, [running]);

  async function run<T extends WorkerResult>(request: Omit<WorkerRequest, "id">): Promise<T> {
    setRunning(true);
    setError(null);
    setLog("");
    setStatus(START[request.op]);
    setRatio(null);
    try {
      return await client.call<T>(request, (line) => {
        setLog((prev) => (prev ? `${prev}\n${line}` : line));
      }, (line, next) => {
        setStatus(line);
        setRatio(next);
      });
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err);
      setError(message);
      throw err;
    } finally {
      setRunning(false);
    }
  }

  return { running, log, status, ratio, elapsed, error, run };
}
