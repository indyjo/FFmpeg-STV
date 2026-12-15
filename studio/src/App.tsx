import { useState } from "react";
import { Home } from "./ui/Home";
import { Shell } from "./ui/Shell";
import { StvToMp4 } from "./ui/StvToMp4";
import { VideoToStv } from "./ui/VideoToStv";

type Screen = "home" | "video" | "mp4";

export function App() {
  const [screen, setScreen] = useState<Screen>("home");
  return (
    <Shell>
      {screen === "home" && (
        <Home onVideo={() => setScreen("video")} onMp4={() => setScreen("mp4")} />
      )}
      {screen === "video" && <VideoToStv onHome={() => setScreen("home")} />}
      {screen === "mp4" && <StvToMp4 onHome={() => setScreen("home")} />}
    </Shell>
  );
}
