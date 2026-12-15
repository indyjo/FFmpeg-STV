import { SOCIAL_MAX_H, SOCIAL_MAX_W, SOCIAL_MIN, ST_PAR } from "./types";

export interface ScaleChoice {
  requested: number;
  n: number;
  sx: number;
  sy: number;
  width: number;
  height: number;
  fitsSocial: boolean;
}

export function blockScale(n: number, frameWidth: number, frameHeight: number): { sx: number; sy: number; width: number; height: number } {
  const sx = n;
  const sy = Math.max(1, Math.round(n / ST_PAR));
  return { sx, sy, width: frameWidth * sx, height: frameHeight * sy };
}

function fitsSocial(size: { width: number; height: number }): boolean {
  return size.width >= SOCIAL_MIN && size.height >= SOCIAL_MIN
    && size.width <= SOCIAL_MAX_W && size.height <= SOCIAL_MAX_H;
}

/** Integer nearest-match scale. sx = n, sy = round(n / (5/6)). */
export function chooseScale(requested: number, frameWidth: number, frameHeight: number): ScaleChoice {
  if (!Number.isInteger(requested) || requested < 1 || requested > 16) {
    throw new Error("Scale must be an integer from 1 to 16.");
  }
  if (frameWidth < 1 || frameHeight < 1) {
    throw new Error("The STV frame has no picture size.");
  }
  const size = blockScale(requested, frameWidth, frameHeight);
  return { requested, n: requested, ...size, fitsSocial: fitsSocial(size) };
}
