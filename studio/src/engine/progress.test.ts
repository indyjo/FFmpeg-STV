import { describe, expect, it } from "vitest";
import { advanceRatio, describeProgress, emptyProgress, jobFraction, paletteRatio, phaseRatio, takePaletteLine, takeProgressLine } from "./progress";

describe("ffmpeg progress", () => {
  it("turns a progress block into a ratio against the source duration", () => {
    const progress = emptyProgress();
    expect(takeProgressLine("frame=150", progress)).toBe("field");
    expect(takeProgressLine("out_time=00:00:10.000000", progress)).toBe("field");
    expect(takeProgressLine("speed=0.40x", progress)).toBe("field");
    expect(takeProgressLine("progress=continue", progress)).toBe("tick");
    expect(takeProgressLine("progress=end", progress)).toBe("end");
    expect(describeProgress(progress, 20, jobFraction(progress, null, 20))).toEqual({
      line: "Frame 150 · 50% · 0:10 of 0:20 · 0.40×",
      ratio: 0.5,
    });
  });

  it("follows the frame count and refuses to move backward", () => {
    const progress = emptyProgress();
    takeProgressLine("frame=10", progress);
    takeProgressLine("out_time=00:01:20.000000", progress);
    expect(jobFraction(progress, 75, 5)).toBeCloseTo(10 / 75);
    expect(phaseRatio(0.9, 1, 0.5)).toBeCloseTo(0.95);
    expect(advanceRatio(0.4, 0.2)).toBe(0.4);
    expect(advanceRatio(0.4, 0.8)).toBe(0.8);
  });

  it("turns a palette anneal line into a share of every scene", () => {
    expect(takePaletteLine("palette=500/1000")).toEqual({ done: 500, total: 1000 });
    expect(takePaletteLine("anneal: 4 targets, T0=0.0001, initial cost 0.2")).toBeNull();
    expect(paletteRatio(0, 2, 500, 1000)).toBe(0.25);
    expect(paletteRatio(1, 2, 1000, 1000)).toBe(1);
  });

  it("leaves the ordinary stats line for the log", () => {
    const progress = emptyProgress();
    expect(takeProgressLine("frame=  123 fps=10 q=-0.0 size=N/A time=00:00:05.12", progress)).toBe("ignore");
  });
});
