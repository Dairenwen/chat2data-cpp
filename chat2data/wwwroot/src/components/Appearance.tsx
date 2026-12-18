import { Minus, Plus, RotateCcw } from "lucide-react"
import { cn } from "../lib/utils"
import { defaultSize, fonts, maxSize, minSize, useApp, type Font } from "../store/app"
import { Button } from "./ui"

const modes = [["system", "跟随系统"], ["light", "浅色"], ["dark", "深色"]] as const
const row = "flex flex-wrap items-center justify-between gap-3 py-3"

export function Appearance() {
  const { theme, setTheme, font, fontSize, setTypography } = useApp()
  return (
    <div className="text-sm">
      <div className={row}>
        <div>颜色模式</div>
        <div role="group" aria-label="颜色模式" className="flex gap-3">
          {modes.map(([value, label]) => (
            <button key={value} aria-pressed={theme === value} onClick={() => setTheme(value)}
              className="grid justify-items-center gap-1 text-xs text-muted-foreground aria-pressed:text-foreground">
              <span aria-hidden className={cn("relative flex h-12 w-16 overflow-hidden rounded-lg border p-1.5 aria-hidden:pointer-events-none",
                theme === value && "ring-2 ring-verdant ring-offset-2 ring-offset-background",
                value === "system" ? "bg-[linear-gradient(90deg,#fafafa_50%,#252525_50%)]" : value === "light" ? "bg-neutral-50" : "bg-neutral-800")}>
                <span className="w-1/4 rounded-l border border-neutral-500/30 bg-neutral-500/20" />
                <span className="flex flex-1 flex-col gap-1 rounded-r border border-neutral-500/30 p-1">
                  <span className="h-1 w-1/2 self-end rounded bg-verdant" />
                  <span className="h-0.5 w-full bg-neutral-400" /><span className="h-0.5 w-2/3 bg-neutral-400" />
                </span>
              </span>
              {label}
            </button>
          ))}
        </div>
      </div>
      <div className={row}>
        <div>字体</div>
        <select aria-label="字体" value={font} onChange={(e) => setTypography(e.target.value as Font, fontSize)}
          className="h-9 rounded-full border bg-background px-3">
          {Object.entries(fonts).map(([key, item]) => <option key={key} value={key}>{item.label}</option>)}
        </select>
      </div>
      <div className={row}>
        <div>正文字号</div>
        <div className="flex items-center rounded-full border">
          <Button size="icon" variant="ghost" aria-label="减小字号" disabled={fontSize <= minSize}
            onClick={() => setTypography(font, fontSize - 1)}><Minus /></Button>
          <output className="min-w-14 text-center tabular-nums">{fontSize} px</output>
          <Button size="icon" variant="ghost" aria-label="增大字号" disabled={fontSize >= maxSize}
            onClick={() => setTypography(font, fontSize + 1)}><Plus /></Button>
        </div>
      </div>
      <div className="rounded-xl border bg-card p-4">
        <p className="mb-2 text-xs text-muted-foreground">字体预览</p>
        <p>本月销售额增长了 12.5%，共售出 368 件商品。</p>
      </div>
      <div className="mt-3 flex flex-wrap items-center justify-end gap-2 text-xs text-muted-foreground">
        <Button variant="ghost" size="sm" onClick={() => { setTheme("system"); setTypography("system", defaultSize) }}>
          <RotateCcw />恢复默认
        </Button>
      </div>
    </div>
  )
}
