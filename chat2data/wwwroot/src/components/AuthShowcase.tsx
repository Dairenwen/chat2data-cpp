// 登录页循环短片展示文件、解析、数据库、AI 与分析结果之间的数据流转。
import { Pause, Play } from "lucide-react"
import { useEffect, useRef, useState } from "react"
import { useMediaQuery } from "../hooks/useMediaQuery"
import { useApp } from "../store/app"
import { Button } from "./ui"

export function AuthShowcase() {
  const theme = useApp((state) => state.theme)
  const systemDark = useMediaQuery("(prefers-color-scheme: dark)")
  const reducedMotion = useMediaQuery("(prefers-reduced-motion: reduce)")
  const visible = useMediaQuery("(min-width: 1024px)")
  const dark = theme === "dark" || (theme === "system" && systemDark)
  const source = `./media/data-flow-${dark ? "dark" : "light"}`
  const video = useRef<HTMLVideoElement>(null)
  const [playing, setPlaying] = useState(!reducedMotion)

  useEffect(() => { if (reducedMotion) setPlaying(false) }, [reducedMotion])
  useEffect(() => {
    if (playing && visible) video.current?.play().catch(() => setPlaying(false))
    else video.current?.pause()
  }, [playing, source, visible])

  if (!visible) return null

  return (
    <section aria-label="项目数据流转演示" className="relative w-full max-w-2xl overflow-hidden rounded-3xl">
      <video
        ref={video}
        src={`${source}.webm`}
        poster={`${source}.png`}
        autoPlay={playing}
        loop muted playsInline preload="metadata"
        aria-label="文件进入 Chat2Data，经解析和数据库处理后生成 AI 分析结果"
        onError={() => setPlaying(false)}
        className="aspect-[1000/920] w-full object-contain"
      />
      <Button
        variant="outline" size="icon"
        aria-label={playing ? "暂停演示" : "播放演示"}
        className="absolute right-5 bottom-5 rounded-full bg-background/80"
        onClick={() => setPlaying((value) => !value)}
      >
        {playing ? <Pause /> : <Play />}
      </Button>
    </section>
  )
}
