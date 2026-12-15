export function Home({ onVideo, onMp4 }: { onVideo: () => void; onMp4: () => void }) {
  return (
    <div className="home">
      <button type="button" className="choice" onClick={onVideo}>
        <strong>Convert any video to STV</strong>
        <span>Fit a video to the Atari ST, solve a 16-color palette per scene, and download an .stv file.</span>
      </button>
      <button type="button" className="choice" onClick={onMp4}>
        <strong>Convert an STV to MP4</strong>
        <span>Scale an .stv file with nearest-neighbor blocks and play an MP4.</span>
      </button>
    </div>
  );
}
