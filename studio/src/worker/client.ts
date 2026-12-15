import type { WorkerRequest, WorkerResponse, WorkerResult } from "./protocol";

export interface StudioClient {
  call<T extends WorkerResult>(
    request: Omit<WorkerRequest, "id">,
    onLog: (line: string) => void,
    onStatus: (line: string, ratio: number | null) => void,
  ): Promise<T>;
}

export function createClient(): StudioClient {
  const worker = new Worker(new URL("./studio.worker.ts", import.meta.url), { type: "module" });
  let next = 1;
  const pending = new Map<number, {
    resolve: (value: WorkerResult) => void;
    reject: (reason: Error) => void;
    onLog: (line: string) => void;
    onStatus: (line: string, ratio: number | null) => void;
  }>();

  worker.onmessage = (event: MessageEvent<WorkerResponse>) => {
    const message = event.data;
    const job = pending.get(message.id);
    if (!job) return;
    if (message.type === "log") job.onLog(message.line);
    if (message.type === "status") job.onStatus(message.line, message.ratio);
    if (message.type === "done") {
      pending.delete(message.id);
      job.resolve(message.result);
    }
    if (message.type === "error") {
      pending.delete(message.id);
      job.reject(new Error(message.message));
    }
  };
  worker.onerror = (event) => {
    for (const job of pending.values()) job.reject(new Error(event.message || "The tool worker stopped."));
    pending.clear();
  };

  return {
    call(request, onLog, onStatus) {
      const id = next++;
      return new Promise((resolve, reject) => {
        pending.set(id, { resolve: resolve as (value: WorkerResult) => void, reject, onLog, onStatus });
        const payload = request.payload;
        const transfer: Transferable[] = [];
        if ("bytes" in payload && payload.bytes.buffer) {
          transfer.push(payload.bytes.buffer);
        }
        worker.postMessage({ id, ...request }, transfer);
      });
    },
  };
}
