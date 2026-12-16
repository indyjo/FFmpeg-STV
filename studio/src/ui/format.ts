export function mediaUrl(file: Blob, type?: string): string {
  const body = type ? file.slice(0, file.size, type) : file;
  return URL.createObjectURL(body);
}

export function formatBytes(size: number): string {
  if (size < 1024) return `${size} bytes`;
  if (size < 1024 * 1024) return `${(size / 1024).toFixed(1)} KB`;
  return `${(size / (1024 * 1024)).toFixed(1)} MB`;
}

export function formatDuration(seconds: number): string {
  const whole = Math.round(seconds);
  const minutes = Math.floor(whole / 60);
  const rest = whole % 60;
  return `${minutes}:${String(rest).padStart(2, "0")}`;
}

export function downloadName(filename: string): string {
  const stripped = filename.replace(/\.[^.]+$/, "");
  const safe = stripped.replace(/[^\w.-]+/g, "_");
  return safe || "video";
}
