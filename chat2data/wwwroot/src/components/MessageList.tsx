// 消息列表：用户消息使用圆角气泡，助手回答保留完整阅读宽度。
// 自动滚到底部；用户上滑后不再强制拉回，出现“回到底部”按钮。
import * as Tooltip from "@radix-ui/react-tooltip"
import { ArrowDown, Check, ChevronDown, Copy, RefreshCw, Wrench } from "lucide-react"
import { useEffect, useRef, useState } from "react"
import { isUnavailable } from "../api/client"
import type { ToolActivity } from "../api/ai"
import type { ChatMessage } from "../hooks/useChat"
import { toast } from "../store/toast"
import { cn, copyText } from "../lib/utils"
import { Markdown } from "./Markdown"
import { Button } from "./ui"

function CopyButton({ text }: { text: string }) {
  const [done, setDone] = useState(false)
  async function copy() {
    try {
      await copyText(text)
      setDone(true)
      setTimeout(() => setDone(false), 1500)
    } catch {
      toast.error("复制失败，请手动选择文本复制。")
    }
  }
  return (
    <Button variant="ghost" size="sm" aria-label="复制回答" onClick={() => void copy()}>
      {done ? <Check /> : <Copy />}{done ? "已复制" : "复制"}
    </Button>
  )
}

const toolStatus = { running: "运行中", succeeded: "已完成", failed: "失败", unknown: "结果待确认" }

function ToolCard({ tool, incomplete }: { tool: ToolActivity; incomplete?: boolean }) {
  const running = tool.status === "running"
  return (
    <details className="group min-w-0 rounded-xl border bg-card text-sm">
      <summary className="flex cursor-pointer list-none items-center gap-2 px-3 py-2 [&::-webkit-details-marker]:hidden">
        <Wrench aria-hidden className="size-4 shrink-0 text-muted-foreground" />
        <span className="min-w-0 flex-1 truncate font-medium">
          {tool.toolName === "send_latest_analysis_email" ? "发送分析邮件" : tool.toolName}
        </span>
        <span className={cn("shrink-0 text-xs text-muted-foreground", tool.status === "failed" && "text-destructive")}>
          {running && incomplete ? "接收已中断" : toolStatus[tool.status]}
        </span>
        <ChevronDown aria-hidden className="size-4 shrink-0 text-muted-foreground group-open:rotate-180" />
      </summary>
      <div className="grid gap-2 border-t px-3 py-2">
        <div className="flex flex-wrap justify-between gap-x-3 gap-y-1 text-xs text-muted-foreground">
          <code className="break-all">{tool.toolName}</code>
          {!running && <span>耗时 {tool.durationMs ?? 0} ms</span>}
        </div>
        <p className="text-muted-foreground">{tool.description}</p>
        {tool.result && <p className="whitespace-pre-wrap break-words">{tool.result}</p>}
      </div>
    </details>
  )
}

type Props = { messages: ChatMessage[]; streaming: boolean; onRetry: () => void }

export function MessageList({ messages, streaming, onRetry }: Props) {
  const box = useRef<HTMLDivElement>(null)
  const pinned = useRef(true)
  const userNodes = useRef(new Map<string, HTMLDivElement>())
  const questions = messages.filter((item) => item.role === "user")
  const [showJump, setShowJump] = useState(false)

  function onScroll() {
    const el = box.current
    if (!el) return
    const atBottom = el.scrollHeight - el.scrollTop - el.clientHeight < 48
    pinned.current = atBottom
    setShowJump(!atBottom)
  }

  function jump() {
    box.current?.scrollTo({ top: box.current.scrollHeight })
    pinned.current = true
    setShowJump(false)
  }

  function jumpToQuestion(id: string) {
    const container = box.current
    const target = userNodes.current.get(id)
    if (!container || !target) return
    pinned.current = false
    // 只滚动消息列表，数据区和工作台位置保持稳定。
    container.scrollTo({
      top: container.scrollTop + target.getBoundingClientRect().top - container.getBoundingClientRect().top - 16,
      behavior: matchMedia("(prefers-reduced-motion: reduce)").matches ? "auto" : "smooth",
    })
  }

  useEffect(() => {
    if (pinned.current) box.current?.scrollTo({ top: box.current.scrollHeight })
  }, [messages])

  const last = messages.length - 1
  return (
    <div className="relative min-h-0 flex-1">
      <div ref={box} onScroll={onScroll} className={cn("h-full overflow-y-auto px-5 py-8", questions.length > 0 && "pl-11")} role="log" aria-live="polite" aria-label="对话消息">
        <div className="mx-auto grid max-w-3xl gap-8">
          {messages.map((message, i) =>
            message.role === "user" ? (
              <div
                key={message.id}
                ref={(element) => {
                  if (element) userNodes.current.set(message.id, element)
                  else userNodes.current.delete(message.id)
                }}
                className="ml-auto max-w-[85%] animate-[enter_180ms_ease-out] whitespace-pre-wrap break-words rounded-2xl bg-secondary/65 px-4 py-3 text-sm leading-7">
                {message.content}
              </div>
            ) : (
              <article key={message.id} className="grid min-w-0 animate-[enter_180ms_ease-out] gap-3">
                {message.modelName && <p className="text-xs text-muted-foreground">{message.modelName}</p>}
                {message.toolActivities?.map((tool) => <ToolCard key={tool.id} tool={tool} incomplete={message.incomplete} />)}
                {message.content ? <Markdown>{message.content}</Markdown> : (
                  streaming && i === last && !message.error && <p className="flex items-center gap-2 text-sm text-muted-foreground" role="status"><span className="size-2 animate-pulse rounded-full bg-verdant" />正在生成…</p>
                )}
                {message.incomplete && !message.error && (
                  <p className="text-xs text-muted-foreground">已停止接收</p>
                )}
                {message.error && (
                  <p role="alert" className="text-sm text-destructive">
                    {isUnavailable(message.error) ? `后端接口暂未接通：${message.error.message.replace(/^后端接口暂未接通：/, "")}` : message.error.message}
                  </p>
                )}
                <div className="flex items-center gap-1">
                  {message.content && !(streaming && i === last) && <CopyButton text={message.content} />}
                  {i === last && message.incomplete && !streaming && (
                    <Button variant="ghost" size="sm" onClick={onRetry}><RefreshCw />重试</Button>
                  )}
                </div>
              </article>
            ),
          )}
        </div>
      </div>
      {questions.length > 0 && (
        <nav aria-label="对话导航" className="absolute top-1/2 left-1 max-h-[55%] -translate-y-1/2 overflow-y-auto overscroll-contain [scrollbar-width:none]">
          <Tooltip.Provider delayDuration={160}>
            {questions.map((message, index) => (
              <Tooltip.Root key={message.id}>
                <Tooltip.Trigger asChild>
                  <button
                    type="button"
                    aria-label={`跳转到第 ${index + 1} 条提问`}
                    className="group grid h-5 w-7 place-items-center rounded-sm hover:bg-accent focus-visible:-outline-offset-2"
                    onClick={() => jumpToQuestion(message.id)}
                  >
                    <span aria-hidden="true" className="h-0.5 w-3 rounded-full bg-muted-foreground/60 transition-ui group-hover:w-4 group-hover:bg-foreground group-focus-visible:bg-foreground" />
                  </button>
                </Tooltip.Trigger>
                <Tooltip.Portal>
                  <Tooltip.Content side="right" sideOffset={8} className="z-50 max-h-48 max-w-[min(18rem,80vw)] overflow-auto whitespace-pre-wrap break-words rounded-lg border bg-popover px-3 py-2 text-sm shadow-float">
                    {message.content}
                  </Tooltip.Content>
                </Tooltip.Portal>
              </Tooltip.Root>
            ))}
          </Tooltip.Provider>
        </nav>
      )}
      {showJump && (
        <Button variant="outline" size="sm" className="absolute bottom-3 left-1/2 -translate-x-1/2" onClick={jump}>
          <ArrowDown />回到底部
        </Button>
      )}
    </div>
  )
}
