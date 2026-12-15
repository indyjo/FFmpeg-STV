import { useEffect, useRef, useState } from "react";

function seekTo(video: HTMLVideoElement, time: number): Promise<void> {
  const target = Math.min(Math.max(0, time), Math.max(0, (video.duration || time) - 0.001));
  if (Math.abs(video.currentTime - target) < 0.001) return Promise.resolve();
  return new Promise((resolve) => {
    const done = () => {
      video.removeEventListener("seeked", done);
      resolve();
    };
    video.addEventListener("seeked", done);
    video.currentTime = target;
  });
}

export function Filmstrip({
  src,
  fallbackSrc,
  fps,
  viewStart,
  viewEnd,
  playhead,
  markers,
  cuts,
  onPlayhead,
  onCommit,
  onMarker,
  onDecodeError,
}: {
  src: string | null;
  fallbackSrc: string | null;
  fps: number;
  viewStart: number;
  viewEnd: number;
  playhead: number;
  markers: { start: number; end: number } | null;
  cuts: number[];
  onPlayhead: (frame: number) => void;
  onCommit: (frame: number) => void;
  onMarker: (which: "start" | "end", frame: number) => void;
  onDecodeError: () => void;
}) {
  const stripRef = useRef<HTMLDivElement>(null);
  const [thumbs, setThumbs] = useState<string[]>([]);
  const drag = useRef<"start" | "end" | "play" | null>(null);
  const onError = useRef(onDecodeError);
  onError.current = onDecodeError;

  useEffect(() => {
    const media = fallbackSrc ?? src;
    if (!media) return;
    let cancel = false;
    const video = document.createElement("video");
    video.muted = true;
    video.playsInline = true;
    video.preload = "auto";
    video.src = media;
    const canvas = document.createElement("canvas");
    const fail = () => {
      if (!cancel && !fallbackSrc) onError.current();
    };
    video.addEventListener("error", fail);
    video.onloadeddata = () => {
      void (async () => {
        const shots = 12;
        canvas.width = 96;
        canvas.height = Math.max(1, Math.round(96 * (video.videoHeight || 9) / (video.videoWidth || 16)));
        const ctx = canvas.getContext("2d");
        if (!ctx) return;
        const urls: string[] = [];
        const span = Math.max(1, viewEnd - viewStart);
        for (let i = 0; i < shots; i++) {
          if (cancel) return;
          const time = fallbackSrc
            ? ((i + 0.5) / shots) * (video.duration || 0)
            : (viewStart + ((i + 0.5) / shots) * span) / fps;
          await seekTo(video, time);
          ctx.drawImage(video, 0, 0, canvas.width, canvas.height);
          urls.push(canvas.toDataURL("image/jpeg", 0.72));
        }
        if (!cancel) setThumbs(urls);
      })();
    };
    return () => {
      cancel = true;
      video.removeEventListener("error", fail);
      video.src = "";
    };
  }, [src, fallbackSrc, viewStart, viewEnd, fps]);

  function frameAt(clientX: number): number {
    const bounds = stripRef.current?.getBoundingClientRect();
    if (!bounds || bounds.width <= 0) return viewStart;
    const ratio = Math.min(1, Math.max(0, (clientX - bounds.left) / bounds.width));
    const span = Math.max(0, viewEnd - viewStart);
    return Math.round(viewStart + ratio * span);
  }

  function place(frame: number): string {
    const span = Math.max(1, viewEnd - viewStart);
    return `${((frame - viewStart) / span) * 100}%`;
  }

  function pick(clientX: number): "start" | "end" | "play" {
    if (!markers || !stripRef.current) return "play";
    const bounds = stripRef.current.getBoundingClientRect();
    const x = clientX - bounds.left;
    const span = Math.max(1, viewEnd - viewStart);
    const startX = ((markers.start - viewStart) / span) * bounds.width;
    const endX = ((markers.end - viewStart) / span) * bounds.width;
    if (Math.abs(x - startX) < 12) return "start";
    if (Math.abs(x - endX) < 12) return "end";
    return "play";
  }

  return (
    <div
      className="strip"
      ref={stripRef}
      onPointerDown={(event) => {
        drag.current = pick(event.clientX);
        try {
          event.currentTarget.setPointerCapture(event.pointerId);
        } catch {
          // Untrusted events, such as tests, cannot capture the pointer.
        }
        const frame = frameAt(event.clientX);
        if (drag.current === "start") onMarker("start", frame);
        else if (drag.current === "end") onMarker("end", frame);
        else onPlayhead(frame);
      }}
      onPointerMove={(event) => {
        if (!drag.current) return;
        const frame = frameAt(event.clientX);
        if (drag.current === "start") onMarker("start", frame);
        else if (drag.current === "end") onMarker("end", frame);
        else onPlayhead(frame);
      }}
      onPointerUp={(event) => {
        const which = drag.current;
        drag.current = null;
        if (which === "play") onCommit(frameAt(event.clientX));
      }}
    >
      <div className="strip-frames">
        {thumbs.map((url, index) => (
          <img key={index} src={url} alt="" draggable={false} />
        ))}
      </div>
      {cuts.map((cut) => (
        <i key={cut} className="strip-cut" style={{ left: place(cut) }} />
      ))}
      {markers && (
        <>
          <i className="strip-marker" style={{ left: place(markers.start) }} />
          <i className="strip-marker end" style={{ left: place(markers.end) }} />
        </>
      )}
      <i className="strip-play" style={{ left: place(playhead) }} />
    </div>
  );
}
