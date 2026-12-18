import { useState } from "react"
import { canPie, type AnalysisCard, type AnalysisRound, type Spec } from "../lib/analysis"
import { ChartRenderer } from "./ChartRenderer"
import { EmptyState } from "./ui"

const modes = [["bar", "柱状图"], ["pie", "饼图"], ["table", "数据表"]] as const

function Card({ card }: { card: AnalysisCard }) {
  const [index, setIndex] = useState(0)
  const [mode, setMode] = useState<Spec["type"]>()
  const metric = card.metrics[index] ?? card.metrics[0]
  const pie = canPie(metric.data)
  const type = mode === "pie" && !pie ? "bar" : mode ?? metric.type
  return (
    <section className="grid min-w-0 grid-cols-1 gap-2">
      <div className="flex flex-wrap items-center gap-1 text-xs">
        <span className="mr-auto px-1 text-muted-foreground">{card.source}</span>
        {card.metrics.length > 1 && (
          <select aria-label="分析指标" className="max-w-full truncate rounded-lg bg-secondary p-1.5"
            value={index} onChange={e => setIndex(Number(e.target.value))}>
            {card.metrics.map((m, i) => <option key={i} value={i}>{m.title}</option>)}
          </select>
        )}
        {modes.map(([value, label]) => (
          <button key={value} type="button" aria-pressed={type === value} disabled={value === "pie" && !pie}
            className="rounded-lg px-2 py-1.5 text-muted-foreground hover:bg-accent disabled:opacity-40 aria-pressed:bg-secondary aria-pressed:text-foreground"
            onClick={() => setMode(value)}>{label}</button>
        ))}
      </div>
      <ChartRenderer raw={{ ...metric, type }} />
    </section>
  )
}

function RoundPicker({ rounds }: { rounds: AnalysisRound[] }) {
  const [id, setId] = useState(rounds[0].id)
  const current = rounds.find(round => round.id === id) ?? rounds[0]
  return (
    <div className="grid min-w-0 grid-cols-1 gap-6 p-4">
      {rounds.length > 1 && <select aria-label="分析记录" className="w-full truncate rounded-lg border bg-background p-2 text-sm"
        value={current.id} onChange={e => setId(e.target.value)}>
        {rounds.map(({ id, question }, i) => (
          <option key={id} value={id}>{i === 0 ? "最近" : `第 ${rounds.length - i} 次`} · {question.slice(0, 60)}</option>
        ))}
      </select>}
      {current.cards.map((card, i) => <Card key={current.id + ":" + i} card={card} />)}
    </div>
  )
}

export function AnalysisPanel({ rounds }: { rounds: AnalysisRound[] }) {
  if (!rounds.length) return (
    <div className="grid min-h-full place-items-center">
      <EmptyState title="暂无分析结果" />
    </div>
  )
  return <RoundPicker key={rounds[0].id} rounds={rounds} />
}
