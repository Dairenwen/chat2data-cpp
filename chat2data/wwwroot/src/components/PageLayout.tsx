import type { ReactNode } from "react"
import { cn } from "../lib/utils"

// 列表和设置页共用标题栏及内容宽度，工作台保留独立的可拖动面板。
export function PageLayout({ title, hint, children, className }: { title: string; hint?: string; children: ReactNode; className?: string }) {
  return (
    <div className="page-shell">
      <header className="page-header"><h1 className="shrink-0">{title}</h1>{hint && <span className="mr-auto text-xs text-muted-foreground">{hint}</span>}</header>
      <div className={cn("page-body", className)}>{children}</div>
    </div>
  )
}
