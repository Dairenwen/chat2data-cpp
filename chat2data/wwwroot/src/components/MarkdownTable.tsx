import { useState, type ReactNode } from "react"
import type { Element, ElementContent } from "hast"
import { canPie, tableMetrics } from "../lib/analysis"
import { ChartRenderer } from "./ChartRenderer"

function text(node: ElementContent): string {
  if (node.type === "text") return node.value
  return node.type === "element" ? node.children.map(text).join("") : ""
}

function elements(node: Element) {
  return node.children.filter((child): child is Element => child.type === "element")
}

// 直接使用 Markdown 解析结果，保留转义竖线和单元格内的行内格式。
export function MarkdownTable({ node, children }: { node?: Element; children: ReactNode }) {
  const [mode, setMode] = useState<"表格" | "柱状图" | "饼图">("表格")
  const [column, setColumn] = useState(0)
  if (!node) return children
  const metrics = tableMetrics(elements(node).flatMap(elements).map(row => elements(row).map(cell => text(cell).trim())))
  if (!metrics.length) return children
  const metric = metrics[column] ?? metrics[0]
  const data = metric.data
  const pie = canPie(data)
  const current = mode === "饼图" && !pie ? "表格" : mode
  return (
    <div className="min-w-0">
      <div className="mb-2 flex flex-wrap items-center gap-1 text-xs">
        {(["表格", "柱状图", "饼图"] as const).map(item =>
          <button key={item} type="button" aria-pressed={current === item} disabled={item === "饼图" && !pie}
            className="rounded-lg px-2.5 py-1.5 text-muted-foreground hover:bg-accent disabled:opacity-40 aria-pressed:bg-accent aria-pressed:text-foreground"
            onClick={() => setMode(item)}>{item}</button>)}
        {metrics.length > 1 && <select aria-label="图表数值列" className="max-w-full rounded-lg bg-background p-1"
          value={metrics.indexOf(metric) + 1} onChange={e => setColumn(Number(e.target.value) - 1)}>
          {metrics.map((m, i) => <option key={i} value={i + 1}>{m.title}</option>)}
        </select>}
      </div>
      {current === "表格" ? children : <ChartRenderer raw={{ type: current === "柱状图" ? "bar" : "pie", title: metric.title, data }} />}
    </div>
  )
}
