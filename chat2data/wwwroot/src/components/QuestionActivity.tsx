import { useState } from "react"
import { useQuery } from "@tanstack/react-query"
import { ai, type ChatSession } from "../api/ai"
import { toMillis } from "../lib/utils"

const day = 86400000
// 先按浏览器本地日期分组，再用 UTC 日序号计算跨度，避免夏令时导致跳日。
function dateKey(d: Date) {
  return Date.UTC(d.getFullYear(), d.getMonth(), d.getDate()) / day
}

async function countQuestions(sessions: ChatSession[], signal: AbortSignal) {
  const queue = sessions.filter(s => s.messageCount > 0)
  const counts: Record<number, number> = {}
  // 只缓存每日计数，限制并发，离开页面时中止历史请求。
  async function worker() {
    while (queue.length && !signal.aborted) {
      const session = queue.pop()!
      const history = await ai.history(session.chatSessionId, signal)
      for (const msg of history.messageList) {
        if (msg.role.toLowerCase() !== "user" || !msg.timestamp) continue
        const key = dateKey(new Date(toMillis(Number(msg.timestamp))))
        counts[key] = (counts[key] ?? 0) + 1
      }
    }
  }
  await Promise.all([worker(), worker(), worker()])
  return counts
}

const modes = ["每天", "每周", "累计总量"] as const
const label = (key: number) => new Date(key * day).toISOString().slice(0, 10)

function Calendar({ counts }: { counts: Record<number, number> }) {
  const now = new Date()
  const today = dateKey(now)
  const [year, setYear] = useState(now.getFullYear())
  const [mode, setMode] = useState<typeof modes[number]>("每天")
  const days = Object.keys(counts).map(Number).sort((a, b) => a - b)
  let longest = 0, streak = 0, total = 0
  days.forEach((key, i) => {
    streak = key === days[i - 1] + 1 ? streak + 1 : 1
    longest = Math.max(longest, streak)
    total += counts[key]
  })
  if (days.at(-1)! < today - 1) streak = 0
  const stats = [["累计提问", total], ["单日峰值", Math.max(0, ...Object.values(counts))], ["活跃天数", days.length], ["最长连续天数", longest], ["当前连续天数", streak]]
  const first = Date.UTC(year, 0, 1) / day
  const end = Date.UTC(year + 1, 0, 1) / day
  const start = first - (new Date(first * day).getUTCDay() + 6) % 7
  const weeks = Math.ceil((end - start) / 7)
  const weekly = mode === "每周"
  let running = 0
  const cells = Array.from({ length: weekly ? weeks : weeks * 7 }, (_, i) => {
    const from = Math.max(first, start + i * (weekly ? 7 : 1))
    const to = Math.min(end - 1, today, start + (i + 1) * (weekly ? 7 : 1) - 1)
    if (from > to) return null
    let value = 0
    for (let k = from; k <= to; k++) value += counts[k] ?? 0
    running += value
    return { value: mode === "累计总量" ? running : value, range: label(from) + (weekly ? " 至 " + label(to) : "") }
  })
  const peak = Math.max(1, ...cells.map(cell => cell?.value ?? 0))
  const firstYear = days.length ? new Date(days[0] * day).getUTCFullYear() : now.getFullYear()
  return (
    <div className="grid min-w-0 gap-5">
      <dl className="mx-auto grid w-full max-w-[40rem] grid-cols-2 gap-y-3 rounded-2xl border py-3 text-center sm:grid-cols-5 sm:divide-x">
        {stats.map(([title, value]) => <div key={title} className="flex flex-col-reverse gap-1 last:col-span-2 sm:last:col-span-1">
          <dt className="text-xs text-muted-foreground">{title}</dt>
          <dd className="text-sm font-medium tabular-nums">{value}{String(title).includes("天数") && " 天"}</dd>
        </div>)}
      </dl>
      <div className="flex flex-wrap items-center gap-3 text-sm">
        <h3 className="font-medium">提问活动</h3>
        <select className="bg-background text-xs" aria-label="活动年份" value={year} onChange={e => setYear(Number(e.target.value))}>
          {Array.from({ length: now.getFullYear() - firstYear + 1 }, (_, i) => <option key={i}>{now.getFullYear() - i}</option>)}
        </select>
        <div className="ml-auto flex gap-3 text-xs">
          {modes.map(m => <button key={m} aria-pressed={mode === m} onClick={() => setMode(m)}
            className="text-muted-foreground hover:text-foreground aria-pressed:font-semibold aria-pressed:text-foreground">{m}</button>)}
        </div>
      </div>
      <div className="overflow-x-auto pb-1">
        <div className="min-w-[540px]">
          <div className="grid grid-flow-col gap-[3px]" style={{ gridTemplateRows: weekly ? "6rem" : "repeat(7,auto)", gridTemplateColumns: `repeat(${weeks},1fr)` }}>
            {cells.map((cell, i) => {
              const text = cell && `${cell.range} · ${mode === "累计总量" ? "年内累计" : "提问"} ${cell.value} 次`
              return <div key={i} title={text ?? undefined} aria-label={text ?? undefined}
                className={`rounded-[3px] hover:ring-1 hover:ring-foreground ${weekly ? "self-end" : "aspect-square"}`}
                style={cell ? { background: cell.value ? `color-mix(in srgb, var(--chart-2) ${26 + 74 * Math.sqrt(cell.value / peak)}%, var(--secondary))` : "var(--secondary)",
                  height: weekly ? Math.max(4, cell.value / peak * 100) + "%" : undefined } : undefined} />
            })}
          </div>
          <div className="relative mt-2 h-5 text-xs text-muted-foreground">
            {Array.from({ length: 12 }, (_, i) => <span key={i} className="absolute" style={{ left: (Date.UTC(year, i, 1) / day - start) / (weeks * 7) * 100 + "%" }}>{i + 1}月</span>)}
          </div>
        </div>
      </div>
    </div>
  )
}

export function QuestionActivity({ userId }: { userId: string }) {
  const sessions = useQuery({ queryKey: ["chatSessions"], queryFn: ai.sessions })
  const activity = useQuery({
    queryKey: ["questionDays", userId, sessions.data?.map(s => [s.chatSessionId, s.updatedAt, s.messageCount])],
    queryFn: ({ signal }) => countQuestions(sessions.data ?? [], signal),
    enabled: !!sessions.data,
    staleTime: 60000, retry: false,
  })
  if (sessions.isError || activity.isError) return <button className="text-sm" onClick={() => sessions.isError ? sessions.refetch() : activity.refetch()}>活动记录加载失败，点击重试</button>
  if (!activity.data) return <p className="text-sm text-muted-foreground">正在统计提问活动…</p>
  return <Calendar counts={activity.data} />
}
