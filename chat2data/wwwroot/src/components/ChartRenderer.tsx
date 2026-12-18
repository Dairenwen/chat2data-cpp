// 图表适配层：将分析结果转换为图表，读取 { type, data: [{ name, value }] }。
// 无法识别时退回原始文本；错误边界保证图表异常不会导致整页白屏。
import { Component, type ReactNode } from "react"
import { Bar, BarChart, CartesianGrid, Cell, LabelList, ReferenceLine, Pie, PieChart, ResponsiveContainer, Tooltip, XAxis, YAxis } from "recharts"
import { DataTable } from "./DataTable"

import { normalizeChart, type Spec } from "../lib/analysis"

const palette = ["var(--chart-2)", "#6988d5", "var(--chart-3)", "#9972c8", "#de7661", "#50acb8"]
const colorAt = (i: number) => palette[i] ?? `hsl(${(i * 137.508) % 360} 52% 55%)`
const number = new Intl.NumberFormat("zh-CN", { maximumSignificantDigits: 12 })
const compact = new Intl.NumberFormat("zh-CN", { notation: "compact", maximumFractionDigits: 1 })
const percent = new Intl.NumberFormat("zh-CN", { style: "percent", maximumFractionDigits: 1 })
const tip = { background: "var(--popover)", color: "var(--foreground)", border: "1px solid var(--border)", borderRadius: 12, fontSize: 13 }
const tick = { fill: "var(--muted-foreground)", fontSize: 12 }

function RawFallback({ raw }: { raw: unknown }) {
  const text = typeof raw === "string" ? raw : JSON.stringify(raw, null, 2)
  return (
    <pre className="max-h-64 overflow-auto rounded-md border bg-card p-3 font-mono text-xs">{text}</pre>
  )
}

class Boundary extends Component<{ raw: unknown; children: ReactNode }, { failed: boolean }> {
  state = { failed: false }
  static getDerivedStateFromError() {
    return { failed: true }
  }
  render() {
    return this.state.failed ? <RawFallback raw={this.props.raw} /> : this.props.children
  }
}

function Chart({ spec }: { spec: Spec }) {
  if (spec.type === "table") {
    return <DataTable columns={["名称", "数值"]} rows={spec.data.map((p) => [p.name, String(p.value)])} />
  }
  const data = spec.data
  if (spec.type === "bar") {
    const negative = data.some(point => point.value < 0)
    return (
      <div className="min-w-0 overflow-x-auto">
        <div className="h-72 draft-chart-height" style={{ minWidth: data.length * 76 }}>
          <ResponsiveContainer width="100%" height="100%">
            <BarChart data={data} margin={{ top: 30, right: 12, bottom: 12, left: 2 }}>
              <CartesianGrid stroke="var(--border)" strokeDasharray="3 5" vertical={false} />
              <XAxis dataKey="name" axisLine={false} tickLine={false} tickMargin={12} tick={tick} interval={0}
                tickFormatter={v => v.length > 5 ? v.slice(0, 4) + "…" : v} />
              <YAxis axisLine={false} tickLine={false} tick={tick} width={56} tickFormatter={v => compact.format(v)} />
              {negative && <ReferenceLine y={0} stroke="var(--muted-foreground)" />}
              <Tooltip cursor={{ fill: "var(--secondary)", opacity: .55 }} contentStyle={tip}
                itemStyle={{ color: "var(--foreground)" }} formatter={v => [number.format(Number(v)), "数值"]} />
              <Bar dataKey="value" fill="var(--chart-2)" maxBarSize={52} radius={[6, 6, 0, 0]} isAnimationActive={false}>
                {!negative && <LabelList dataKey="value" position="top" offset={8} fill="var(--foreground)" fontSize={12}
                  formatter={(v: number) => number.format(v).length > 9 ? compact.format(v) : number.format(v)} />}
              </Bar>
            </BarChart>
          </ResponsiveContainer>
        </div>
      </div>
    )
  }
  const total = data.reduce((sum, p) => sum + p.value, 0)
  return (
    <div className="@container">
      <div className="grid items-center gap-5 @lg:grid-cols-[2fr_3fr]">
        <div className="relative h-56 min-w-0 draft-chart-height">
          {total > 0 ? <ResponsiveContainer width="100%" height="100%">
            <PieChart>
              <Pie data={data} dataKey="value" nameKey="name" innerRadius="68%" outerRadius="96%" startAngle={90}
                endAngle={-270} stroke="var(--background)" strokeWidth={2} cornerRadius={3} isAnimationActive={false}>
                {data.map((_, i) => <Cell key={i} fill={colorAt(i)} />)}
              </Pie>
              <Tooltip contentStyle={tip} wrapperStyle={{ zIndex: 1 }} itemStyle={{ color: "var(--foreground)" }}
                formatter={v => number.format(Number(v)) + " · " + percent.format(Number(v) / total)} />
            </PieChart>
          </ResponsiveContainer> : <div className="mx-auto aspect-square max-h-full rounded-full border-[24px] border-secondary" />}
          <div className="pointer-events-none absolute inset-0 grid place-content-center gap-1 text-center">
            <span className="text-xs text-muted-foreground">合计</span>
            <strong className="text-lg font-semibold tabular-nums" title={number.format(total)}>{number.format(total).length > 7 ? compact.format(total) : number.format(total)}</strong>
          </div>
        </div>
        <ul className="min-w-0 divide-y text-sm tabular-nums">
          {data.map(({ name, value }, i) => <li key={i} className="flex items-center gap-2 py-2.5">
            <span className="size-2.5 shrink-0 rounded-full" style={{ background: colorAt(i) }} />
            <span className="min-w-0 flex-1 break-all">{name}</span>
            <span className="font-medium">{number.format(value)}</span>
            <span className="w-16 text-right text-muted-foreground">{total ? percent.format(value / total) : "—"}</span>
          </li>)}
        </ul>
      </div>
    </div>
  )
}

export function ChartRenderer({ raw }: { raw: unknown }) {
  const spec = normalizeChart(raw)
  return (
    <Boundary raw={raw}>
      {spec ? (
        <figure className="grid min-w-0 grid-cols-1 gap-5 rounded-2xl border bg-background p-4 shadow-sm lg:p-5">
          {spec.title && <figcaption className="break-words text-base font-semibold">{spec.title}</figcaption>}
          <Chart spec={spec} />
        </figure>
      ) : <RawFallback raw={raw} />}
    </Boundary>
  )
}
