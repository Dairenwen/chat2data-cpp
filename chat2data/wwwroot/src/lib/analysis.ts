import type { Nodes } from "mdast"
import { unified } from "unified"
import remarkParse from "remark-parse"
import remarkGfm from "remark-gfm"

export type Point = { name: string; value: number }
export type Spec = { type: "bar" | "pie" | "table"; title?: string; data: Point[] }
export type AnalysisCard = {
  source: "后端结果" | "回答表格" | "回答图表"
  metrics: Spec[]
}
export type AnalysisRound = { id: string; question: string; cards: AnalysisCard[] }

const parser = unified().use(remarkParse).use(remarkGfm)
const summary = /^(?:总计|合计|总和|小计|汇总|总数|总共|统计总计|(?:grand\s*)?total|sub[ -]?total)\s*[:：]?$/i
const identifier = /^(?:#|序号|排名|名次|编号|学号|工号|手机号|身份证号?|姓名|邮箱|电话|id|.*[_ ]id|rank|index|no\.?)$/i
const privateColumn = /^(?:姓名|学生姓名|名字|学号|工号|手机号|手机号码|身份证号?|邮箱|电话|email|phone)$/i

function numeric(raw: string) {
  const value = raw.trim().replace(/[％%]$/, "").trim()
  if (!/^[+-]?(?:(?:\d{1,3}(?:[,，]\d{3})+|\d+)(?:\.\d+)?|\.\d+)(?:e[+-]?\d+)?$/i.test(value)) return null
  const n = Number(value.replace(/[,，]/g, ""))
  return Number.isFinite(n) ? n : null
}

export function canPie(data: Point[]) {
  return data.every(p => p.value >= 0) && data.some(p => p.value > 0)
}

// Markdown 表格、编辑器和结果面板使用相同的列选择、数字解析和汇总行过滤规则。
export function tableMetrics([headers, ...body]: string[][]): Spec[] {
  if (!headers || headers.length < 2 || headers.some(name => privateColumn.test(name))) return []
  const rows = body.filter(row => !row.some(cell => summary.test(cell)))
  if (!rows.length) return []
  const columns = headers.map((name, i) => ({ name, i })).filter(({ name }) => !identifier.test(name))
  const label = columns.find(({ i }) => rows.every(r => r[i]) && rows.some(r => numeric(r[i]) == null))
    ?? columns.find(({ i }) => rows.every(r => r[i]))
  if (!label) return []
  const metrics: Spec[] = []
  for (const { name, i } of columns) {
    if (i === label.i || /^(?:年|年份|日期|year|date)$/i.test(name)) continue
    const data: Point[] = []
    let percentages = 0
    for (const row of rows) {
      const cell = row[i] ?? ""
      if (/^(?:|[-—–]+|N\/A|null|暂无|空)$/i.test(cell)) continue
      const value = numeric(cell)
      if (value == null) { data.length = 0; break }
      if (/[％%]$/.test(cell)) percentages++
      data.push({ name: row[label.i], value })
    }
    if (!data.length || (percentages && percentages !== data.length)) continue
    const unit = percentages && !/[％%]/.test(name) ? " (%)" : ""
    metrics.push({ type: "bar", title: (name || `第 ${i + 1} 列`) + unit, data })
  }
  return metrics
}

export function normalizeChart(raw: unknown): Spec | null {
  if (!raw || typeof raw !== "object") return null
  const { type, title, data } = raw as Record<string, unknown>
  if ((type !== "bar" && type !== "pie" && type !== "table") || !Array.isArray(data)) return null
  const points: Point[] = []
  for (const item of data) {
    if (!item || !["string", "number"].includes(typeof item.name)) return null
    const name = String(item.name).trim()
    if (type !== "table" && summary.test(name)) continue
    const value = typeof item.value === "number" ? item.value : numeric(String(item.value))
    if (!name || value == null || !Number.isFinite(value)) return null
    points.push({ name, value })
  }
  if (!points.length) return null
  return { type: type === "pie" && !canPie(points) ? "bar" : type, title: typeof title === "string" ? title : undefined, data: points }
}

function text(node: Nodes): string {
  if ("value" in node) return node.value
  return "children" in node ? node.children.map(text).join("") : ""
}

// 每次仅解析已完成的助手回答。保留不同图形，跨来源同类型同数据优先展示后端结果。
export function collectCharts(content: string, backend: unknown[] = []): AnalysisCard[] {
  const cards: AnalysisCard[] = []
  const seen = new Map<string, Set<string>>()
  const backendKeys = new Set<string>()
  function add(source: AnalysisCard["source"], metrics: Spec[]) {
    const unique = metrics.filter(metric => {
      const key = JSON.stringify([metric.type, metric.data.map(p => [p.name, p.value]).sort()])
      const titles = seen.get(key) ?? new Set<string>()
      if (titles.has(metric.title ?? "") || (source !== "后端结果" && backendKeys.has(key))) return false
      if (source === "后端结果") backendKeys.add(key)
      titles.add(metric.title ?? "")
      seen.set(key, titles)
      return true
    })
    if (unique.length) cards.push({ source, metrics: unique })
  }
  if (Array.isArray(backend)) for (const raw of backend) {
    const spec = normalizeChart(raw)
    if (spec) add("后端结果", [spec])
  }
  if (!content || !/\||(?:`{3,}|~{3,})\s*chart/i.test(content)) return cards
  function visit(node: Nodes) {
    if (node.type === "table") {
      const rows = node.children.map(row => row.children.map(cell => text(cell).trim()))
      add("回答表格", tableMetrics(rows))
    } else if (node.type === "code" && node.lang?.toLowerCase() === "chart") {
      try {
        const spec = normalizeChart(JSON.parse(node.value))
        if (spec) add("回答图表", [spec])
      } catch { /* 保留原始代码，其他图表继续解析。 */ }
    } else if ("children" in node) node.children.forEach(visit)
  }
  visit(parser.parse(content))
  return cards
}
