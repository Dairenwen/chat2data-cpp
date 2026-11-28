import { Sheet } from "lucide-react"
import { cn } from "../lib/utils"

// 品牌标识沿用表格图形，绿色用于工作区识别。
export function Brand({ className }: { className?: string }) {
  return (
    <div className={cn("flex items-center gap-2 text-lg", className)}>
      <span className="grid size-7 place-items-center rounded-md bg-verdant/12 text-verdant">
        <Sheet className="size-4" strokeWidth={1.5} aria-hidden="true" />
      </span>
      Chat2Data
    </div>
  )
}
