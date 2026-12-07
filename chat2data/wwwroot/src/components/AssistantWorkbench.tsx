// 工作台布局：桌面端可调整宽度或折叠数据区，移动端通过底部标签切换。
import { aiEnabled } from "../lib/constants"
import { BarChart3, MessageSquare, PanelRightClose, PanelRightOpen, Table2 } from "lucide-react"
import { type CSSProperties, type KeyboardEvent, type PointerEvent, type ReactNode, useId, useRef, useState } from "react"
import { cn } from "../lib/utils"
import { Button } from "./ui"

type Tab = "data" | "analysis"
type MobileTab = "chat" | Tab

type Props = {
  title: ReactNode
  chat: ReactNode
  data: ReactNode
  analysis: ReactNode
  dataLabel?: string
  // 数据区顶部附加控件（表切换、类型标识等）。
  dataToolbar?: ReactNode
  // 外部请求切换到数据标签（例如上传成功后）。
  tab: Tab
  onTabChange: (tab: Tab) => void
}

const tabs: { value: Tab; label: string; icon: typeof Table2 }[] = [
  { value: "data", label: "文件预览", icon: Table2 },
  { value: "analysis", label: "结果分析", icon: BarChart3 },
]

const minDataWidth = 34
const maxDataWidth = 64

export function AssistantWorkbench({ title, chat, data, analysis, dataLabel = "文件预览", dataToolbar, tab, onTabChange }: Props) {
  const [collapsed, setCollapsed] = useState(false)
  const [mobile, setMobile] = useState<MobileTab>(aiEnabled ? "chat" : "data")
  const [dataWidth, setDataWidth] = useState(45)
  const workbench = useRef<HTMLDivElement>(null)
  const drag = useRef<{ pointerId: number; clientX: number; dataWidth: number; workbenchWidth: number } | null>(null)
  const dataPanelId = useId()

  function resizeDataPanel(width: number) {
    setDataWidth(Math.max(minDataWidth, Math.min(maxDataWidth, width)))
  }

  function startResize(event: PointerEvent<HTMLDivElement>) {
    if (event.button !== 0 || drag.current || !workbench.current) return
    event.preventDefault()
    event.currentTarget.focus()
    // 捕获指针，使光标移出分隔条后仍可继续拖动。
    event.currentTarget.setPointerCapture(event.pointerId)
    drag.current = {
      pointerId: event.pointerId,
      clientX: event.clientX,
      dataWidth,
      workbenchWidth: workbench.current.clientWidth,
    }
  }

  function resizeFromPointer(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    resizeDataPanel(start.dataWidth + (start.clientX - event.clientX) * 100 / start.workbenchWidth)
  }

  function resizeFromKeyboard(event: KeyboardEvent<HTMLDivElement>) {
    if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) return
    event.preventDefault()
    if (event.key === "Home") resizeDataPanel(minDataWidth)
    else if (event.key === "End") resizeDataPanel(maxDataWidth)
    else resizeDataPanel(dataWidth + (event.key === "ArrowLeft" ? 3 : -3))
  }

  const panel = (
    <>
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
        <Button variant="ghost" size="icon" aria-label="收起数据区" onClick={() => setCollapsed(true)}>
          <PanelRightClose />
        </Button>
      </div>
      {tab === "data" && dataToolbar && <div className="shrink-0 border-b px-3 py-2">{dataToolbar}</div>}
      <div className="min-h-0 flex-1 overflow-auto">{tab === "data" ? data : analysis}</div>
    </>
  )

  return (
    <div
      ref={workbench}
      className="flex h-full min-h-0 animate-[enter_220ms_ease-out] flex-col gap-0 md:flex-row md:py-3 md:pr-3"
      style={{ "--workbench-data-width": `${dataWidth}%` } as CSSProperties}
    >
      {/* 桌面端：聊天 */}
      <section aria-label="对话" className={cn("min-h-0 min-w-0 flex-1 flex-col", mobile === "chat" ? "flex" : "hidden md:flex")}>
        <header className="flex h-12 shrink-0 items-center justify-between gap-2 px-5">
          <h1 className="truncate text-sm font-medium">{title}</h1>
          {collapsed && (
            <Button variant="ghost" size="icon" aria-label="展开数据区" className="hidden md:inline-flex" onClick={() => setCollapsed(false)}>
              <PanelRightOpen />
            </Button>
          )}
        </header>
        {chat}
      </section>

      {!collapsed && (
        <div
          role="separator"
          aria-label="调整数据区宽度"
          aria-orientation="vertical"
          aria-controls={dataPanelId}
          aria-valuemin={minDataWidth}
          aria-valuemax={maxDataWidth}
          aria-valuenow={Math.round(dataWidth)}
          aria-valuetext={`数据区占工作台宽度的 ${Math.round(dataWidth)}%`}
          tabIndex={0}
          onPointerDown={startResize}
          onPointerMove={resizeFromPointer}
          onLostPointerCapture={() => { drag.current = null }}
          onKeyDown={resizeFromKeyboard}
          className="relative z-10 hidden w-3 shrink-0 cursor-col-resize touch-none select-none items-center justify-center transition-ui before:absolute before:inset-y-0 before:inset-x-0 md:flex"
        >
          <span aria-hidden="true" className="pointer-events-none h-8 w-0.5 rounded-full bg-border" />
        </div>
      )}

      <aside
        id={dataPanelId}
        aria-label="数据区"
        className={cn(
          "workspace-pane min-h-0 min-w-0 flex-1 flex-col rounded-none border-0 md:w-[var(--workbench-data-width)] md:flex-none md:rounded-2xl md:border",
          mobile === "chat" ? "hidden" : "flex",
          collapsed ? "md:hidden" : "md:flex",
        )}
      >
        {panel}
      </aside>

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
