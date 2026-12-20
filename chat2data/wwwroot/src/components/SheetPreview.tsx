// 预览区底部保留工作表切换与分页控件，表格沿用接口的只读预览。
import { useQuery } from "@tanstack/react-query"
import { TablePager } from "./TablePager"
import { useState } from "react"
import { files } from "../api/files"
import type { ExcelPreview } from "../api/files"
import { cn } from "../lib/utils"
import { DataTable } from "./DataTable"
import { ErrorState, ListSkeleton } from "./ui"

export function SheetPreview({ fileId, initial }: { fileId: string; initial?: ExcelPreview }) {
  const [sheet, setSheet] = useState<string>()
  const [page, setPage] = useState(1)
  const [pageSize, setPageSize] = useState(50)

  // 不传 sheetName 时返回各工作表第一页，用于取得工作表列表。
  const overview = useQuery({
    queryKey: ["preview", fileId, "overview"],
    queryFn: () => files.preview(fileId),
    initialData: initial,
  })
  const names = overview.data?.excelData.sheets.map((item) => item.name) ?? []
  const current = sheet ?? names[0]

  const detail = useQuery({
    // 同一工作表和页码在不同每页行数下返回的是不同一段数据。
    queryKey: ["preview", fileId, current, page, pageSize],
    queryFn: () => files.preview(fileId, current, page, pageSize),
    enabled: !!current,
  })

  if (overview.isPending) return <ListSkeleton />
  if (overview.isError) return <ErrorState error={overview.error} onRetry={() => void overview.refetch()} />
  if (!names.length) return <p className="p-4 text-sm text-muted-foreground">文件中没有工作表。</p>

  const selectedSheet = overview.data.excelData.sheets.find((item) => item.name === current)
  const data = detail.data?.excelData.sheets.find((item) => item.name === current)
  const totalPages = data?.totalPages ?? Math.max(1, Math.ceil((selectedSheet?.totalRows ?? 0) / pageSize))

  return (
    <div className="flex h-full min-h-0 flex-col">
      <div className="min-h-0 min-w-0 flex-1 overflow-auto p-3">
        {detail.isError ? (
          <ErrorState error={detail.error} onRetry={() => void detail.refetch()} />
        ) : detail.isPending || !data ? <ListSkeleton /> : data.data.length ? (
          <DataTable
            key={`${current}:${page}:${pageSize}`}
            columns={data.columns}
            rows={data.data}
            startRow={(data.currentPage - 1) * data.pageSize + 1}
            numericAlign="left"
            pinnedHorizontalScroll
          />
        ) : <p className="p-4 text-sm text-muted-foreground">该工作表没有数据。</p>}
      </div>
      <div className="flex shrink-0 flex-wrap items-center gap-x-2 border-t bg-card px-2">
        <div role="tablist" aria-label="工作表" className="flex min-w-0 flex-[1_1_6rem] gap-1 overflow-x-auto py-1">
          {names.map((name) => (
            <button
              key={name}
              role="tab"
              aria-selected={name === current}
              onClick={() => { setSheet(name); setPage(1) }}
              className={cn("max-w-40 shrink-0 truncate rounded-md px-3 py-1 text-sm transition-ui", name === current ? "bg-secondary" : "text-muted-foreground hover:text-foreground")}
              title={name}
            >
              {name}
            </button>
          ))}
        </div>
        <TablePager page={page} pageSize={pageSize} totalPages={totalPages} setPage={setPage} setPageSize={setPageSize} />
      </div>
    </div>
  )
}
