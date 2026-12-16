import { describe, expect, it } from "vitest";
import { pathsInArgs } from "./sitefs";

describe("pathsInArgs", () => {
  it("finds every studio path, including ones buried in a filter graph", () => {
    const args = [
      "ffmpeg",
      "-i", "/session/input",
      "-vf", "sthist=file=/work/scene_0.sth:pattern=2x2,metadata=mode=print:file=/work/scd.txt",
      "-f", "stv", "/work/output.stv",
      "/mp4/input.stv",
      "/mp4/output.mp4",
    ];
    expect(pathsInArgs(args).sort()).toEqual([
      "/mp4/input.stv",
      "/mp4/output.mp4",
      "/session/input",
      "/work/output.stv",
      "/work/scd.txt",
      "/work/scene_0.sth",
    ]);
  });
});
