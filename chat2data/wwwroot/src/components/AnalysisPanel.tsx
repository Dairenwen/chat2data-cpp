// 实时回复和历史消息共用结果区。
import type { AnalysisResult } from "../api/ai"
import { ChartRenderer } from "./ChartRenderer"
import { EmptyState } from "./ui"

export function AnalysisPanel({ result }: { result?: AnalysisResult }) {
  if (!result?.charts?.length) {
    return (
      <div className="grid min-h-full place-items-center">
        <EmptyState title="暂无分析结果" />
      </div>
    )
  }
  return (
    <div className="grid gap-4 p-4">
      {result.charts.map((chart, i) => <ChartRenderer key={i} raw={chart} />)}
    </div>
  )
}
