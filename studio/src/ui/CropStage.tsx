import { useEffect, useRef, useState } from "react";
import type { CropInsets } from "../engine/types";

type Handle = "nw" | "n" | "ne" | "e" | "se" | "s" | "sw" | "w";

const LOUPE = 128;
const ZOOM = 8;

export function CropStage({
  src,
  width,
  height,
  fps,
  frame,
  crop,
  onCrop,
}: {
  src: string | null;
  width: number;
  height: number;
  fps: number;
  frame: number;
  crop: CropInsets;
  onCrop: (crop: CropInsets) => void;
}) {
  const videoRef = useRef<HTMLVideoElement>(null);
  const stageRef = useRef<HTMLDivElement>(null);
  const loupeRef = useRef<HTMLCanvasElement>(null);
  const [loupe, setLoupe] = useState<{ x: number; y: number; left: number; top: number } | null>(null);

  useEffect(() => {
    const video = videoRef.current;
    if (!video || !src) return;
    const time = Math.max(0, frame / fps);
    if (video.readyState >= 1) {
      const max = Math.max(0, (video.duration || time) - 0.001);
      video.currentTime = Math.min(time, max);
    } else {
      const onReady = () => {
        const max = Math.max(0, (video.duration || time) - 0.001);
        video.currentTime = Math.min(time, max);
      };
      video.addEventListener("loadedmetadata", onReady, { once: true });
      return () => video.removeEventListener("loadedmetadata", onReady);
    }
  }, [src, frame, fps]);

  function sourceAt(clientX: number, clientY: number, bounds: DOMRect): { x: number; y: number } {
    return {
      x: Math.min(width, Math.max(0, ((clientX - bounds.left) / bounds.width) * width)),
      y: Math.min(height, Math.max(0, ((clientY - bounds.top) / bounds.height) * height)),
    };
  }

  function focusOf(handle: Handle, x: number, y: number): { x: number; y: number } {
    const midX = crop.left + (width - crop.left - crop.right) / 2;
    const midY = crop.top + (height - crop.top - crop.bottom) / 2;
    if (handle === "n" || handle === "s") return { x: midX, y };
    if (handle === "e" || handle === "w") return { x, y: midY };
    return { x, y };
  }

  function placeLoupe(clientX: number, clientY: number, bounds: DOMRect): { left: number; top: number } {
    let left = clientX - bounds.left + 20;
    let top = clientY - bounds.top - LOUPE - 16;
    if (left + LOUPE > bounds.width - 4) left = clientX - bounds.left - LOUPE - 20;
    if (left < 4) left = 4;
    if (top < 4) top = clientY - bounds.top + 20;
    if (top + LOUPE > bounds.height - 4) top = Math.max(4, bounds.height - LOUPE - 4);
    return { left, top };
  }

  function drag(handle: Handle, event: React.PointerEvent) {
    event.stopPropagation();
    event.preventDefault();
    const stage = stageRef.current;
    if (!stage) return;
    try {
      event.currentTarget.setPointerCapture(event.pointerId);
    } catch {
      // Untrusted events, such as tests, cannot capture the pointer.
    }
    const move = (next: PointerEvent) => {
      const bounds = stage.getBoundingClientRect();
      const point = sourceAt(next.clientX, next.clientY, bounds);
      const nextCrop = { ...crop };
      if (handle === "nw" || handle === "w" || handle === "sw") nextCrop.left = point.x;
      if (handle === "ne" || handle === "e" || handle === "se") nextCrop.right = width - point.x;
      if (handle === "nw" || handle === "n" || handle === "ne") nextCrop.top = point.y;
      if (handle === "sw" || handle === "s" || handle === "se") nextCrop.bottom = height - point.y;
      onCrop(nextCrop);
      const focus = focusOf(handle, point.x, point.y);
      setLoupe({ ...focus, ...placeLoupe(next.clientX, next.clientY, bounds) });
    };
    const up = () => {
      setLoupe(null);
      window.removeEventListener("pointermove", move);
      window.removeEventListener("pointerup", up);
    };
    move(event.nativeEvent);
    window.addEventListener("pointermove", move);
    window.addEventListener("pointerup", up);
  }

  useEffect(() => {
    const canvas = loupeRef.current;
    const video = videoRef.current;
    if (!loupe || !canvas || !video || video.readyState < 2) return;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    const span = LOUPE / ZOOM;
    const pixelX = Math.min(width - 1, Math.max(0, Math.floor(loupe.x)));
    const pixelY = Math.min(height - 1, Math.max(0, Math.floor(loupe.y)));
    ctx.imageSmoothingEnabled = false;
    ctx.fillStyle = "#121417";
    ctx.fillRect(0, 0, LOUPE, LOUPE);
    ctx.drawImage(video, pixelX + 0.5 - span / 2, pixelY + 0.5 - span / 2, span, span, 0, 0, LOUPE, LOUPE);
    ctx.strokeStyle = "#e0b15a";
    ctx.lineWidth = 1;
    const origin = (LOUPE - ZOOM) / 2;
    ctx.strokeRect(origin + 0.5, origin + 0.5, ZOOM - 1, ZOOM - 1);
  }, [loupe, width, height]);

  const box = {
    left: `${(crop.left / width) * 100}%`,
    top: `${(crop.top / height) * 100}%`,
    right: `${(crop.right / width) * 100}%`,
    bottom: `${(crop.bottom / height) * 100}%`,
  };

  return (
    <div
      className="crop-stage"
      ref={stageRef}
      style={{ ["--stage-w" as string]: width, ["--stage-h" as string]: height }}
    >
      {src && <video ref={videoRef} src={src} muted playsInline preload="auto" />}
      <div className="crop-box" style={box}>
        {(["n", "e", "s", "w", "nw", "ne", "se", "sw"] as const).map((handle) => (
          <button
            key={handle}
            type="button"
            className={`crop-handle ${handle}`}
            aria-label={`${handle} crop handle`}
            onPointerDown={(event) => drag(handle, event)}
          />
        ))}
      </div>
      {loupe && (
        <canvas
          ref={loupeRef}
          className="crop-loupe"
          width={LOUPE}
          height={LOUPE}
          style={{ left: loupe.left, top: loupe.top }}
        />
      )}
    </div>
  );
}
