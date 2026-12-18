// 消息列表：用户消息使用圆角气泡，助手回答保留完整阅读宽度。
// 自动滚到底部；用户上滑后不再强制拉回，出现“回到底部”按钮。
import * as Tooltip from "@radix-ui/react-tooltip"
import { ArrowDown, Check, ChevronDown, Copy, RefreshCw, ThumbsUp, ThumbsDown, Wrench } from "lucide-react"
import { useEffect, useRef, useState } from "react"
import { isUnavailable } from "../api/client"
import type { ToolActivity } from "../api/ai"
import type { ChatMessage } from "../hooks/useChat"
import { toast } from "../store/toast"
import { cn, copyText, toMillis } from "../lib/utils"
import { hasMarkdown, Markdown } from "./Markdown"
import { Button } from "./ui"

function CopyButton({ text, label = "复制回答" }: { text: string; label?: string }) {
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
    <Button variant="ghost" size="icon" className="size-7 rounded-full [&_svg]:size-3" title={done ? "已复制" : label} aria-label={label} onClick={() => void copy()}>
      {done ? <Check /> : <Copy />}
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

function Rating({ storageKey }: { storageKey: string }) {
  const [vote, setVote] = useState(() => {
    try { return localStorage.getItem(storageKey) } catch { return null }
  })
  function rate(value: string) {
    const next = vote === value ? null : value
    setVote(next)
    try {
      if (next) localStorage.setItem(storageKey, next)
      else localStorage.removeItem(storageKey)
    } catch {
      toast.info("评价仅在当前页面有效")
    }
  }
  return ([
    ["有帮助", ThumbsUp], ["没帮助", ThumbsDown],
  ] as const).map(([label, Icon]) => (
    <Button key={label} variant="ghost" size="icon" aria-label={label} title={label}
      aria-pressed={vote === label} className="size-7 rounded-full [&_svg]:size-3 aria-pressed:bg-accent aria-pressed:text-verdant"
      onClick={() => rate(label)}><Icon /></Button>
  ))
}

type Props = { canConfirm: boolean; sessionId: string; onResend: (text: string) => void; busy?: boolean; messages: ChatMessage[]; streaming: boolean; onRetry: () => void }

export function MessageList({ canConfirm, sessionId, onResend, busy, messages, streaming, onRetry }: Props) {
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
  const reply = messages[last]
  const confirmation = canConfirm && !streaming && reply?.role === "assistant" && !reply.incomplete
    ? /^待(?:更新|新增|删除)「[\s\S]+工作副本中的数据。[\s\S]+确认后发送「(确认执行 message-\d+-\d+-\d+-\d+)」。$/.exec(reply.content)?.[1]
    : undefined
  return (
    <div className="relative min-h-0 flex-1">
      <div ref={box} onScroll={onScroll} className={cn("h-full overflow-y-auto px-5 py-8", questions.length > 0 && "pl-11")} role="log" aria-live="polite" aria-label="对话消息">
        <div className="mx-auto grid grid-cols-1 max-w-[46rem] gap-8">
          {messages.map((message, i) =>
            message.role === "user" ? (
              <div
                key={message.id}
                ref={(element) => {
                  if (element) userNodes.current.set(message.id, element)
                  else userNodes.current.delete(message.id)
                }}
                className="question ml-auto grid min-w-0 grid-cols-1 max-w-[85%] justify-items-end gap-1 animate-[enter_180ms_ease-out]">
                <div className="min-w-0 max-w-full whitespace-pre-wrap rounded-[1.5rem] bg-secondary px-4 py-2.5 chat-text [overflow-wrap:anywhere]">
                  {hasMarkdown(message.content) ? <Markdown>{message.content}</Markdown> : message.content}
                </div>
                <div className="question-actions flex items-center gap-2 pr-1 text-xs text-muted-foreground">
                  {!!message.timestamp && <time>{new Date(toMillis(message.timestamp)).toLocaleTimeString("zh-CN", { hour: "2-digit", minute: "2-digit", hour12: false })}</time>}
                  <CopyButton text={message.content} label="复制提问" />
                </div>
              </div>
            ) : (
              <article key={message.id} className="grid min-w-0 grid-cols-1 animate-[enter_180ms_ease-out] gap-3">
                {message.modelName && <p className="text-xs text-muted-foreground">{message.modelName}</p>}
                {message.toolActivities?.map((tool) => <ToolCard key={tool.id} tool={tool} incomplete={message.incomplete} />)}
                {message.content ? <Markdown streaming={streaming && i === last}>{message.content}</Markdown> : (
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
                {i === last && confirmation && (
                  <div className="flex flex-wrap items-center gap-2">
                    <Button size="sm" disabled={busy} onClick={() => { pinned.current = true; onResend(confirmation) }}>
                      确认执行
                    </Button>
                    <span className="text-xs text-muted-foreground">仅修改工作副本，发送其他问题可取消计划</span>
                  </div>
                )}
                <div className="flex items-center gap-1">
                  {message.content && !(streaming && i === last) && <>
                    <CopyButton text={message.content} />
                    {!message.incomplete && <>
                      <Rating storageKey={`chat2data:rating:${sessionId}:${i}`} />
                      {messages[i - 1]?.role === "user" && (
                        <Button variant="ghost" size="icon" className="size-7 rounded-full [&_svg]:size-3" title="重新发送" aria-label="重新发送"
                          disabled={busy || streaming} onClick={() => {
                            pinned.current = true
                            onResend(messages[i - 1].content)
                          }}><RefreshCw /></Button>
                      )}
                    </>}
                  </>}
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
                    className="group grid h-4 w-7 place-items-center rounded-sm hover:bg-accent focus-visible:-outline-offset-2"
                    onClick={() => jumpToQuestion(message.id)}
                  >
                    <span aria-hidden="true" className="h-0.5 w-3 rounded-full bg-muted-foreground/60 transition-ui group-hover:w-4 group-hover:bg-foreground group-focus-visible:bg-foreground" />
                  </button>
                </Tooltip.Trigger>
                <Tooltip.Portal>
                  <Tooltip.Content side="right" sideOffset={8} className="z-50 max-h-48 max-w-[min(18rem,80vw)] overflow-auto whitespace-pre-wrap break-words rounded-lg border bg-popover px-3 py-2 text-sm shadow-float">
                    {hasMarkdown(message.content) ? <Markdown>{message.content}</Markdown> : message.content}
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
