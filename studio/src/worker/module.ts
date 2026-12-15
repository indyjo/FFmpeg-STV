export interface FSStream {
  path?: string;
  tty?: object;
}

export interface StudioFS {
  mkdir: (path: string) => void;
  writeFile: (path: string, data: Uint8Array) => void;
  readFile: (path: string) => Uint8Array;
  analyzePath: (path: string) => { exists: boolean };
  write?: (
    stream: FSStream,
    buffer: Uint8Array,
    offset: number,
    length: number,
    position?: number,
    canOwn?: boolean,
  ) => number;
}

export interface StudioModule {
  callMain: (args: string[]) => number;
  FS: StudioFS;
}

interface FactoryOptions {
  print: (...args: unknown[]) => void;
  printErr: (...args: unknown[]) => void;
  locateFile: (path: string, prefix: string) => string;
  noInitialRun: boolean;
}

type Factory = (options: FactoryOptions) => Promise<StudioModule> | StudioModule;

let loading: Promise<StudioModule> | null = null;
let listener: (line: string) => void = () => {};

export function setLogListener(fn: (line: string) => void): void {
  listener = fn;
}

export function resetModule(): void {
  loading = null;
}

function moduleUrl(): string {
  // Dev serves public/studio.js at the site root. The built worker lives in
  // assets/, one level under the page, which is also where itch hosts the zip.
  if (import.meta.env.DEV) return new URL("/studio.js", self.location.origin).toString();
  return new URL(/* @vite-ignore */ "../studio.js", import.meta.url).toString();
}

function note(text: unknown): void {
  for (const line of String(text).split(/\r?\n/)) {
    if (line.length) listener(line);
  }
}

export function emitLog(text: string): void {
  note(text);
}

async function instantiate(): Promise<StudioModule> {
  const url = moduleUrl();
  let imported: { default?: Factory };
  try {
    imported = await import(/* @vite-ignore */ url);
  } catch (err) {
    const reason = err instanceof Error ? err.message : String(err);
    throw new Error(
      `The STV tools are not available (${reason}). Build them with wasm/build.sh, which writes studio.js and studio.wasm next to this page.`,
    );
  }
  const factory = imported.default;
  if (!factory) {
    throw new Error("studio.js did not export a module factory.");
  }
  const mod = await factory({
    noInitialRun: true,
    print: note,
    printErr: note,
    locateFile: (path) => new URL(path, url).toString(),
  });
  if (typeof mod.callMain !== "function" || !mod.FS) {
    throw new Error("studio.js is missing callMain or the filesystem.");
  }
  return mod;
}

export function getModule(): Promise<StudioModule> {
  if (!loading) {
    loading = instantiate().catch((err: unknown) => {
      loading = null;
      throw err;
    });
  }
  return loading;
}
