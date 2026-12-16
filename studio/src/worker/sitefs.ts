declare global {
  interface FileSystemSyncAccessHandle {
    read(buffer: Uint8Array, options: { at: number }): number;
    write(buffer: Uint8Array, options: { at: number }): number;
    truncate(size: number): void;
    getSize(): number;
    flush(): void;
    close(): void;
  }

  interface FileSystemFileHandle {
    createSyncAccessHandle(): Promise<FileSystemSyncAccessHandle>;
  }

  interface FileSystemDirectoryHandle {
    keys(): AsyncIterableIterator<string>;
  }

  class FileReaderSync {
    readAsArrayBuffer(blob: Blob): ArrayBuffer;
  }
}

/**
 * Disk-backed files for the ffmpeg tools.
 *
 * The source the user picked is already a file on disk. ffmpeg reads it
 * through a slice of that file, so the whole movie never becomes one
 * JavaScript array. Everything a tool writes goes to the browser's
 * origin-private storage (the site's own directory on disk) through a
 * synchronous file handle, which ffmpeg can use from its blocking calls.
 *
 * The handles are opened before ffmpeg starts, because opening one is
 * asynchronous and ffmpeg's own open is not.
 */

export interface SiteFS {
  ErrnoError: new (code: number) => Error;
  createNode: (parent: SiteNode | null, name: string, mode: number, dev: number) => SiteNode;
  destroyNode: (node: SiteNode) => void;
  mount: (type: { mount: (mount: { opts: Record<string, unknown> }) => SiteNode }, opts: Record<string, unknown>, point: string) => SiteNode;
  analyzePath: (path: string) => { exists: boolean };
  mkdir: (path: string) => void;
  readFile: (path: string) => Uint8Array;
  isFile: (mode: number) => boolean;
  isDir: (mode: number) => boolean;
}

export interface SiteNode {
  parent: SiteNode;
  name: string;
  mode: number;
  id: number;
  timestamp: number;
  contents?: Record<string, SiteNode>;
  sitePath?: string;
  blob?: Blob;
  stream_ops?: SiteStreamOps;
  node_ops: SiteNodeOps;
}

interface SiteStreamOps {
  read: (stream: SiteStream, buffer: Uint8Array, offset: number, length: number, position: number) => number;
  write: (stream: SiteStream, buffer: Uint8Array, offset: number, length: number, position: number) => number;
  llseek: (stream: SiteStream, offset: number, whence: number) => number;
}

interface SiteNodeOps {
  getattr: (node: SiteNode) => SiteStat;
  setattr: (node: SiteNode, attr: { mode?: number; timestamp?: number; size?: number }) => void;
  lookup: (parent: SiteNode, name: string) => SiteNode;
  mknod: (parent: SiteNode, name: string, mode: number) => SiteNode;
  unlink?: (parent: SiteNode, name: string) => void;
  readdir?: (node: SiteNode) => string[];
}

interface SiteStream {
  node: SiteNode;
  position: number;
}

interface SiteStat {
  dev: number;
  ino: number;
  mode: number;
  nlink: number;
  uid: number;
  gid: number;
  rdev: number;
  size: number;
  atime: Date;
  mtime: Date;
  ctime: Date;
  blksize: number;
  blocks: number;
}

const FILE_MODE = 32768 | 0o666;
const DIR_MODE = 16384 | 0o777;
const ENOENT = 44;
const EIO = 29;
const EINVAL = 28;
const EPERM = 63;
const EEXIST = 20;
const EISDIR = 31;
const ENOTDIR = 54;
const STORE = "stv-studio";

interface OpenFile {
  handle: FileSystemSyncAccessHandle;
  size: number;
}

const ENOSPC = 51;
const openFiles = new Map<string, OpenFile>();
const directories = new Map<string, SiteNode>();
let bound: SiteFS | null = null;

/** Every /work, /mp4, and /session path named by a tool invocation. */
export function pathsInArgs(args: readonly string[]): string[] {
  const found = new Set<string>();
  const pattern = /\/(?:work|mp4|session)\/[A-Za-z0-9._-]+/g;
  for (const arg of args) {
    for (const match of arg.matchAll(pattern)) found.add(match[0]);
  }
  return [...found];
}

function errno(fs: SiteFS, code: number): Error {
  return new fs.ErrnoError(code);
}

function stat(node: SiteNode, size: number): SiteStat {
  const time = new Date(node.timestamp || Date.now());
  return {
    dev: 1,
    ino: node.id,
    mode: node.mode,
    nlink: 1,
    uid: 0,
    gid: 0,
    rdev: 0,
    size,
    atime: time,
    mtime: time,
    ctime: time,
    blksize: 4096,
    blocks: Math.ceil(size / 4096),
  };
}

function fileSize(node: SiteNode): number {
  const open = node.sitePath ? openFiles.get(node.sitePath) : undefined;
  if (open) return open.size;
  return node.blob?.size ?? 0;
}

function sliceBytes(blob: Blob, position: number, length: number): Uint8Array {
  const reader = new FileReaderSync();
  const end = Math.min(blob.size, position + length);
  if (end <= position) return new Uint8Array(0);
  const buffer = reader.readAsArrayBuffer(blob.slice(position, end));
  return new Uint8Array(buffer);
}

function streamOps(fs: SiteFS): SiteStreamOps {
  return {
    read: (stream, buffer, offset, length, position) => {
      const node = stream.node;
      const size = fileSize(node);
      if (position >= size || length <= 0) return 0;
      const count = Math.min(length, size - position);
      const open = node.sitePath ? openFiles.get(node.sitePath) : undefined;
      let chunk: Uint8Array;
      try {
        if (open) {
          chunk = new Uint8Array(count);
          const read = open.handle.read(chunk, { at: position });
          chunk = chunk.subarray(0, read);
        } else if (node.blob) {
          chunk = sliceBytes(node.blob, position, count);
        } else {
          throw errno(fs, EIO);
        }
      } catch (err) {
        if (err instanceof fs.ErrnoError) throw err;
        throw errno(fs, EIO);
      }
      buffer.set(chunk, offset);
      return chunk.byteLength;
    },
    write: (stream, buffer, offset, length, position) => {
      const node = stream.node;
      const open = node.sitePath ? openFiles.get(node.sitePath) : undefined;
      if (!open) throw errno(fs, EPERM);
      const chunk = new Uint8Array(length);
      chunk.set(buffer.subarray(offset, offset + length));
      let written = 0;
      try {
        written = open.handle.write(chunk, { at: position });
        open.size = open.handle.getSize();
      } catch {
        throw errno(fs, ENOSPC);
      }
      node.timestamp = Date.now();
      return written;
    },
    llseek: (stream, offset, whence) => {
      const size = fileSize(stream.node);
      let next = offset;
      if (whence === 1) next = stream.position + offset;
      else if (whence === 2) next = size + offset;
      if (next < 0) throw errno(fs, EINVAL);
      return next;
    },
  };
}

function fileNode(fs: SiteFS, parent: SiteNode, name: string, sitePath: string, blob?: Blob): SiteNode {
  const node = fs.createNode(parent, name, FILE_MODE, 0);
  node.sitePath = sitePath;
  node.blob = blob;
  node.stream_ops = streamOps(fs);
  node.node_ops = {
    getattr: (current) => stat(current, fileSize(current)),
    setattr: (current, attr) => {
      if (attr.mode !== undefined) current.mode = attr.mode;
      if (attr.timestamp !== undefined) current.timestamp = attr.timestamp;
      if (attr.size === undefined) return;
      const open = current.sitePath ? openFiles.get(current.sitePath) : undefined;
      if (!open) throw errno(fs, EPERM);
      open.handle.truncate(attr.size);
      open.size = attr.size;
    },
    lookup: () => {
      throw errno(fs, ENOTDIR);
    },
    mknod: () => {
      throw errno(fs, ENOTDIR);
    },
  };
  return node;
}

function directoryOps(fs: SiteFS): SiteNodeOps {
  return {
    getattr: (node) => stat(node, 4096),
    setattr: (node, attr) => {
      if (attr.mode !== undefined) node.mode = attr.mode;
      if (attr.timestamp !== undefined) node.timestamp = attr.timestamp;
      if (attr.size !== undefined) throw errno(fs, EISDIR);
    },
    lookup: (parent, name) => {
      const found = parent.contents?.[name];
      if (!found) throw errno(fs, ENOENT);
      return found;
    },
    mknod: (parent, name, mode) => {
      if (fs.isDir(mode)) throw errno(fs, EPERM);
      if (parent.contents?.[name]) throw errno(fs, EEXIST);
      const sitePath = `${parent.sitePath}/${name}`;
      const open = openFiles.get(sitePath);
      if (!open) throw errno(fs, ENOENT);
      open.handle.truncate(0);
      open.size = 0;
      const node = fileNode(fs, parent, name, sitePath);
      parent.contents![name] = node;
      return node;
    },
    unlink: (parent, name) => {
      const node = parent.contents?.[name];
      if (!node) throw errno(fs, ENOENT);
      fs.destroyNode(node);
      delete parent.contents![name];
    },
    readdir: (node) => [".", "..", ...Object.keys(node.contents ?? {})],
  };
}

function mountType(fs: SiteFS) {
  return {
    mount: () => {
      const root = fs.createNode(null, "/", DIR_MODE, 0);
      root.contents = {};
      root.node_ops = directoryOps(fs);
      return root;
    },
  };
}

function mountPoint(fs: SiteFS, point: string): SiteNode {
  const existing = directories.get(point);
  if (existing) return existing;
  const root = fs.mount(mountType(fs), {}, point);
  root.sitePath = point;
  root.contents ??= {};
  directories.set(point, root);
  return root;
}

/** Drop mount bookkeeping. Call this when the wasm module is discarded. */
export function forgetMounts(): void {
  releaseHandles();
  directories.clear();
  bound = null;
}

/** Close every handle ffmpeg was using. A stored file can be read afterwards. */
export function releaseHandles(): void {
  for (const open of openFiles.values()) {
    try {
      open.handle.flush();
    } catch {
      /* The bytes are already in the file; closing still releases it. */
    }
    try {
      open.handle.close();
    } catch {
      /* Already closed by a failed flush. */
    }
  }
  openFiles.clear();
}

function clearDirectory(fs: SiteFS, point: string): void {
  const dir = directories.get(point);
  if (!dir?.contents) return;
  for (const name of Object.keys(dir.contents)) {
    fs.destroyNode(dir.contents[name]);
    delete dir.contents[name];
  }
}

async function storeDirectory(name: string): Promise<FileSystemDirectoryHandle> {
  const root = await navigator.storage.getDirectory();
  const studio = await root.getDirectoryHandle(STORE, { create: true });
  return studio.getDirectoryHandle(name, { create: true });
}

async function openStored(path: string, create: boolean): Promise<void> {
  if (openFiles.has(path)) return;
  const slash = path.lastIndexOf("/");
  const directory = await storeDirectory(path.slice(1, slash));
  const name = path.slice(slash + 1);
  let handle: FileSystemFileHandle;
  try {
    handle = await directory.getFileHandle(name, { create });
  } catch {
    throw new Error(`The browser has no stored file at ${path}.`);
  }
  const access = await handle.createSyncAccessHandle();
  openFiles.set(path, { handle: access, size: access.getSize() });
}

function attachBlob(fs: SiteFS, path: string, blob: Blob): void {
  const slash = path.lastIndexOf("/");
  const dir = mountPoint(fs, path.slice(0, slash));
  const name = path.slice(slash + 1);
  const previous = dir.contents?.[name];
  if (previous) fs.destroyNode(previous);
  dir.contents![name] = fileNode(fs, dir, name, path, blob);
}

function attachStored(fs: SiteFS, path: string): void {
  const slash = path.lastIndexOf("/");
  const dir = mountPoint(fs, path.slice(0, slash));
  const name = path.slice(slash + 1);
  if (dir.contents?.[name]?.blob) return;
  const previous = dir.contents?.[name];
  if (previous) fs.destroyNode(previous);
  dir.contents![name] = fileNode(fs, dir, name, path);
}

/**
 * Mount the directories a tool needs and open its output files.
 * `blobs` supplies the user-picked inputs, keyed by their virtual path.
 */
export async function prepareRun(fs: SiteFS, args: readonly string[], blobs: ReadonlyMap<string, Blob>): Promise<void> {
  if (typeof navigator === "undefined" || !navigator.storage?.getDirectory) {
    throw new Error("This browser cannot store the studio's working files on disk.");
  }
  if (typeof FileReaderSync === "undefined") {
    throw new Error("This browser cannot read the source file in slices.");
  }
  if (bound !== fs) {
    releaseHandles();
    directories.clear();
    bound = fs;
  } else {
    releaseHandles();
  }
  for (const point of ["/session", "/work", "/mp4"]) {
    if (!fs.analyzePath(point).exists) fs.mkdir(point);
    mountPoint(fs, point);
    clearDirectory(fs, point);
  }
  const paths = new Set([...pathsInArgs(args), ...blobs.keys()]);
  for (const path of paths) {
    const blob = blobs.get(path);
    if (blob) {
      attachBlob(fs, path, blob);
      continue;
    }
    await openStored(path, true);
    attachStored(fs, path);
  }
}

/** Read a finished output once its handle has been closed. */
export async function takeStoredFile(path: string): Promise<File> {
  if (openFiles.has(path)) releaseHandles();
  const slash = path.lastIndexOf("/");
  const directory = await storeDirectory(path.slice(1, slash));
  try {
    const handle = await directory.getFileHandle(path.slice(slash + 1));
    return handle.getFile();
  } catch {
    throw new Error(`The tool did not write ${path}.`);
  }
}

export async function storedExists(path: string): Promise<boolean> {
  try {
    const slash = path.lastIndexOf("/");
    const directory = await storeDirectory(path.slice(1, slash));
    const handle = await directory.getFileHandle(path.slice(slash + 1));
    const file = await handle.getFile();
    return file.size > 0;
  } catch {
    return false;
  }
}

/** Remove the working files from a previous source or scene pass. */
export async function clearStored(directory: "work" | "mp4", prefix = ""): Promise<void> {
  releaseHandles();
  const dir = await storeDirectory(directory);
  const names: string[] = [];
  for await (const name of dir.keys()) {
    if (name.startsWith(prefix)) names.push(name);
  }
  for (const name of names) await dir.removeEntry(name);
  const node = directories.get(`/${directory}`);
  if (node?.contents && bound) {
    for (const name of Object.keys(node.contents)) {
      if (!name.startsWith(prefix)) continue;
      bound.destroyNode(node.contents[name]);
      delete node.contents[name];
    }
  }
}
