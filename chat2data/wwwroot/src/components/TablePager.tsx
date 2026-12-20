import { ChevronLeft, ChevronRight } from "lucide-react"
import { useState } from "react"
import { Button } from "./ui"

function NumberEntry({ label, value, max, suffix, onChange }: {
  label: string
  value: number
  max: number
  suffix: string
  onChange: (value: number) => void
}) {
  const [draft, setDraft] = useState<string | null>(null)

  return (
    <form className="flex items-center gap-1 rounded-md border bg-background px-1.5 tabular-nums" onSubmit={(event) => {
      event.preventDefault()
      if (draft?.trim()) onChange(Math.max(1, Math.min(Number(draft), max)))
      setDraft(null)
    }}>
      <input
        aria-label={label}
        title={`输入 1–${max}，按回车确认`}
        inputMode="numeric"
        value={draft ?? value}
        style={{ width: `${Math.max(2, String(max).length)}ch` }}
        className="h-8 bg-transparent text-center text-foreground"
        onFocus={(event) => event.currentTarget.select()}
        onBlur={() => setDraft(null)}
        onChange={(event) => setDraft(event.target.value.replace(/[^0-9]/g, ""))}
      />
      <span>{suffix}</span>
    </form>
  )
}

export function TablePager({ page, pageSize, totalPages, setPage, setPageSize }: {
  page: number
  pageSize: number
  totalPages: number
  setPage: (value: number) => void
  setPageSize: (value: number) => void
}) {
  return (
    <div className="ml-auto flex min-w-0 flex-wrap items-center justify-end gap-1 py-1 text-xs text-muted-foreground">
      <NumberEntry
        label="每页行数"
        value={pageSize}
        max={100}
        suffix="行/页"
        onChange={(size) => { setPageSize(size); setPage(1) }}
      />
      <Button variant="ghost" size="icon" className="size-8" aria-label="上一页" disabled={page <= 1} onClick={() => setPage(page - 1)}><ChevronLeft /></Button>
      <NumberEntry label="当前页码" value={page} max={totalPages} suffix={`/ ${totalPages}`} onChange={setPage} />
      <Button variant="ghost" size="icon" className="size-8" aria-label="下一页" disabled={page >= totalPages} onClick={() => setPage(page + 1)}><ChevronRight /></Button>
    </div>
  )
}
