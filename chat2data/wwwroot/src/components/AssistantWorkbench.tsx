// 桌面端支持分栏、收起和数据全屏，移动端使用底部标签。
import { aiEnabled } from "../lib/constants"
import { BarChart3, MessageSquare, Minimize2, PanelRightClose, PanelRightOpen, Table2 } from "lucide-react"
import { type CSSProperties, type KeyboardEvent, type PointerEvent, type ReactNode, useEffect, useId, useRef, useState } from "react"
import { useMediaQuery } from "../hooks/useMediaQuery"
import { cn } from "../lib/utils"
import { Button } from "./ui"

type Tab = "data" | "analysis"
type MobileTab = "chat" | Tab
type View = "split" | "closed" | "fullscreen"

type Props = {
  title: ReactNode
  chat: (compact: boolean) => ReactNode
  data: ReactNode
  analysis: ReactNode
  chartEvent: number
  selectSource?: boolean
  dataEvent?: number
  dataLabel?: string
  dataToolbar?: ReactNode
  tab: Tab
  onTabChange: (tab: Tab) => void
}

const tabs: { value: Tab; label: string; icon: typeof Table2 }[] = [
  { value: "data", label: "文件预览", icon: Table2 },
  { value: "analysis", label: "结果分析", icon: BarChart3 },
]

const minDataWidth = 34
const fullscreenThreshold = 88

export function AssistantWorkbench({ title, chat, data, analysis, chartEvent, selectSource, dataEvent, dataLabel = "文件预览", dataToolbar, tab, onTabChange }: Props) {
  const [view, setView] = useState<View>("split")
  const [mobile, setMobile] = useState<MobileTab>(aiEnabled ? "chat" : "data")
  const [dataWidth, setDataWidth] = useState(45)
  const [resizing, setResizing] = useState(false)
  const workbench = useRef<HTMLDivElement>(null)
  const drag = useRef<{ pointerId: number; clientX: number; width: number; workbenchWidth: number } | null>(null)
  const viewButton = useRef<HTMLButtonElement>(null)
  const openButton = useRef<HTMLButtonElement>(null)
  const desktop = useMediaQuery("(min-width: 768px)")
  const fullscreen = desktop && view === "fullscreen"
  const dataPanelId = useId()
  useEffect(() => {
    if (selectSource || dataEvent) {
      setView("split")
      setMobile("data")
      onTabChange("data")
    }
  }, [selectSource, dataEvent, onTabChange])

  // 只响应当前页面新收到的图表，恢复历史和普通文字追问不抢占视图。
  const lastChart = useRef(chartEvent)
  useEffect(() => {
    if (chartEvent === lastChart.current) return
    lastChart.current = chartEvent
    onTabChange("analysis")
    setView(current => current === "closed" ? "split" : current)
    if (!desktop) setMobile("analysis")
  }, [chartEvent, desktop, onTabChange])

  useEffect(() => {
    if (!fullscreen) return
    function exit(event: globalThis.KeyboardEvent) {
      if (event.key === "Escape" && !event.defaultPrevented && !event.isComposing) setView("split")
    }
    window.addEventListener("keydown", exit)
    return () => window.removeEventListener("keydown", exit)
  }, [fullscreen])

  function changeView(next: View, focusControl = false) {
    setView(next)
    if (focusControl) requestAnimationFrame(() => {
      const button = next === "closed" ? openButton : viewButton
      button.current?.focus()
    })
  }

  function startResize(event: PointerEvent<HTMLDivElement>) {
    if (event.button !== 0 || drag.current || !workbench.current) return
    event.preventDefault()
    // 捕获指针，使光标移出分隔条后仍可继续拖动。
    event.currentTarget.setPointerCapture(event.pointerId)
    drag.current = {
      pointerId: event.pointerId,
      clientX: event.clientX,
      width: dataWidth,
      workbenchWidth: workbench.current.clientWidth,
    }
    setResizing(true)
  }

  function stopResize() {
    drag.current = null
    setResizing(false)
  }

  function resizeFromPointer(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    const width = start.width + (start.clientX - event.clientX) * 100 / start.workbenchWidth
    if (width >= fullscreenThreshold) {
      // 全屏时保留拖动前的分栏比例，退出后恢复。
      setDataWidth(start.width)
      stopResize()
      changeView("fullscreen")
      event.currentTarget.releasePointerCapture(event.pointerId)
      return
    }
    setDataWidth(Math.max(minDataWidth, width))
  }

  function resizeFromKeyboard(event: KeyboardEvent<HTMLDivElement>) {
    if (!["ArrowLeft", "ArrowRight", "Home", "End", "Enter"].includes(event.key)) return
    event.preventDefault()
    const width = dataWidth + (event.key === "ArrowLeft" ? 3 : -3)
    if (event.key === "Enter" || (event.key === "ArrowLeft" && width >= fullscreenThreshold)) {
      changeView("fullscreen", true)
    } else if (event.key === "Home") {
      setDataWidth(minDataWidth)
    } else if (event.key === "End") {
      setDataWidth(fullscreenThreshold - 1)
    } else {
      setDataWidth(Math.max(minDataWidth, width))
    }
  }

  return (
    <div
      ref={workbench}
      className="assistant-workbench relative flex h-full min-h-0 animate-[enter_220ms_ease-out] flex-col md:flex-row md:py-3 md:pr-3"
      data-view={view}
      data-resizing={resizing}
      data-ai-enabled={aiEnabled}
      style={{ "--workbench-data-width": `${dataWidth}%` } as CSSProperties}
    >
      <section aria-label="对话" className={cn("workbench-chat min-h-0 min-w-0 flex-1 flex-col", mobile === "chat" ? "flex" : "hidden md:flex")}>
        {!fullscreen && (
          <header className="flex h-12 shrink-0 items-center justify-between gap-2 px-5">
            <h1 className="truncate text-sm font-medium">{title}</h1>
            {view === "closed" && (
              <Button ref={openButton} variant="ghost" size="icon" aria-label="展开数据区" className="hidden md:inline-flex" onClick={() => changeView("split", true)}>
                <PanelRightOpen />
              </Button>
            )}
          </header>
        )}
        {chat(fullscreen)}
      </section>

      <div
        role="separator"
        aria-label="调整数据区宽度"
        aria-orientation="vertical"
        aria-controls={dataPanelId}
        aria-valuemin={minDataWidth}
        aria-valuemax={fullscreenThreshold}
        aria-valuenow={Math.round(dataWidth)}
        aria-description="向左拖动可进入全屏，键盘可按 Enter"
        tabIndex={view === "split" ? 0 : -1}
        onPointerDown={startResize}
        onPointerMove={resizeFromPointer}
        onPointerUp={stopResize}
        onLostPointerCapture={stopResize}
        onKeyDown={resizeFromKeyboard}
        className="workbench-divider resize-divider relative z-10 hidden shrink-0 cursor-col-resize touch-none select-none md:block"
      />

      <div className={cn("workbench-pane-slot min-h-0 min-w-0 flex-1 flex-col md:flex md:flex-none", mobile === "chat" ? "hidden" : "flex")}>
        <aside
          id={dataPanelId}
          aria-label="数据区"
          inert={desktop && view === "closed"}
          className="workspace-pane flex min-h-0 min-w-0 flex-1 flex-col rounded-none border-0 md:rounded-2xl md:border"
        >
          <div className="hidden h-[52px] shrink-0 items-center gap-1 border-b px-2 md:flex">
            <div role="tablist" aria-label="数据区" className="flex min-w-0 flex-1 gap-1 overflow-x-auto p-1">
              {tabs.map(({ value, label, icon: Icon }) => (
                <button
                  key={value}
                  role="tab"
                  aria-selected={tab === value}
                  onClick={() => onTabChange(value)}
                  className={cn("flex h-8 shrink-0 items-center gap-1.5 whitespace-nowrap rounded-md px-2 text-sm transition-ui", tab === value ? "bg-secondary" : "text-muted-foreground hover:text-foreground")}
                >
                  <Icon className="size-4" strokeWidth={1.5} />{value === "data" ? dataLabel : label}
                </button>
              ))}
            </div>
            <Button
              ref={viewButton}
              variant="ghost"
              size="icon"
              aria-label={fullscreen ? "退出全屏视图" : "收起数据区"}
              title={fullscreen ? "退出全屏视图" : "收起数据区"}
              onClick={() => changeView(fullscreen ? "split" : "closed", true)}
            >
              {fullscreen ? <Minimize2 /> : <PanelRightClose />}
            </Button>
          </div>
          {tab === "data" && dataToolbar && <div className="shrink-0 border-b px-3 py-2">{dataToolbar}</div>}
          <div className="min-h-0 flex-1 overflow-auto">{tab === "data" ? data : analysis}</div>
        </aside>
      </div>

      <nav aria-label="移动端标签" className="grid shrink-0 grid-cols-3 border-t md:hidden">
        {([
          { value: "chat", label: "对话", icon: MessageSquare },
          { value: "data", label: "数据", icon: Table2 },
          { value: "analysis", label: "分析", icon: BarChart3 },
        ] as const).map(({ value, label, icon: Icon }) => (
          <button
            key={value}
            aria-current={mobile === value ? "page" : undefined}
            onClick={() => { setMobile(value); if (value !== "chat") onTabChange(value) }}
            className={cn("flex h-12 flex-col items-center justify-center gap-0.5 text-xs transition-ui", mobile === value ? "bg-secondary" : "text-muted-foreground")}
          >
            <Icon className="size-4" strokeWidth={1.5} />{label}
          </button>
        ))}
      </nav>
    </div>
  )
}
