/** Filter graphs written the same way as tools/stv-prep.sh. */

function videoPad(stream: number): string {
  return `[0:v:${stream}]`;
}

export function splitGraph(chain: string, cuts: number[], nseg: number, videoStream = 0): string {
  const input = videoPad(videoStream);
  if (nseg > 1) {
    const labels = Array.from({ length: nseg }, (_, i) => `[s${i}]`).join("");
    return `${input}${chain},segment=frames=${cuts.join("|")}${labels};\n`;
  }
  return `${input}${chain}[s0];\n`;
}

export function analyzeGraph(
  chain: string,
  cuts: number[],
  nseg: number,
  pattern: string,
  gamma: number,
  yScale: number,
  fileFor: (index: number) => string,
  videoStream = 0,
): string {
  let graph = splitGraph(chain, cuts, nseg, videoStream);
  for (let i = 0; i < nseg; i++) {
    graph += `[s${i}]sthist=file=${fileFor(i)}:pattern=${pattern}:gamma=${gamma}:y_scale=${yScale},setpts=PTS-STARTPTS[o${i}];\n`;
  }
  const inputs = Array.from({ length: nseg }, (_, i) => `[o${i}]`).join("");
  graph += `${inputs}concat=n=${nseg}:v=1:a=0[v]\n`;
  return graph;
}

export function encodeGraph(
  chain: string,
  cuts: number[],
  nseg: number,
  fileFor: (index: number) => string,
  videoStream = 0,
): string {
  let graph = splitGraph(chain, cuts, nseg, videoStream);
  for (let i = 0; i < nseg; i++) {
    graph += `[s${i}]setpts=PTS-STARTPTS,stdither=file=${fileFor(i)}[o${i}];\n`;
  }
  const inputs = Array.from({ length: nseg }, (_, i) => `[o${i}]`).join("");
  graph += `${inputs}concat=n=${nseg}:v=1:a=0[v]\n`;
  return graph;
}

export function analyzeMaps(): string[] {
  return ["-map", "[v]"];
}

/** 16-color preview of the scenes a short window touches, then nearest-neighbor scale. */
export function ditherPreviewGraph(
  chain: string,
  localCuts: number[],
  indexes: number[],
  fileFor: (sceneIndex: number) => string,
  scale: { width: number; height: number },
  videoStream = 0,
): string {
  const scaled = `scale=${scale.width}:${scale.height}:flags=neighbor,setsar=1,format=yuv420p`;
  const input = videoPad(videoStream);
  if (indexes.length <= 1) {
    const scene = indexes[0] ?? 0;
    return `${input}${chain},setpts=PTS-STARTPTS,stdither=file=${fileFor(scene)},${scaled}[v]\n`;
  }
  const labels = indexes.map((_, i) => `[s${i}]`).join("");
  let graph = `${input}${chain},segment=frames=${localCuts.join("|")}${labels};\n`;
  for (let i = 0; i < indexes.length; i++) {
    graph += `[s${i}]setpts=PTS-STARTPTS,stdither=file=${fileFor(indexes[i])}[o${i}];\n`;
  }
  const inputs = indexes.map((_, i) => `[o${i}]`).join("");
  graph += `${inputs}concat=n=${indexes.length}:v=1:a=0[c];\n`;
  graph += `[c]${scaled}[v]\n`;
  return graph;
}
