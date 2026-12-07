// 只读数据表格：Excel 预览与数据库表预览共用。表头吸顶，保留行号，数字对齐方式由使用场景决定。
import { type ColumnDef, flexRender, getCoreRowModel, useReactTable } from "@tanstack/react-table"
import { useLayoutEffect, useMemo, useRef, useState } from "react"
import { cn } from "../lib/utils"

const numeric = /^-?\d+(\.\d+)?$/

type Props = { columns: string[]; rows: string[][]; startRow?: number; className?: string; numericAlign?: "left" | "right"; pinnedHorizontalScroll?: boolean }

function CellValue({ value }: { value: string | null | undefined }) {
  if (value === null || value === undefined || value === "") {
    return <span className="text-muted-foreground">空</span>
  }
  return <span title={value}>{value}</span>
}

export function DataTable({ columns, rows, startRow = 1, className, numericAlign = "right", pinnedHorizontalScroll = false }: Props) {
  const viewport = useRef<HTMLDivElement>(null)
  const content = useRef<HTMLTableElement>(null)
  const [scrollWidth, setScrollWidth] = useState(0)
  const [scrollLeft, setScrollLeft] = useState(0)

  useLayoutEffect(() => {
    const region = viewport.current
    const table = content.current
    if (!pinnedHorizontalScroll || !region || !table) return
    const syncRange = () => {
      setScrollWidth(Math.max(0, region.scrollWidth - region.clientWidth))
      setScrollLeft(region.scrollLeft)
    }
    syncRange()
    // 预览区或表格宽度变化时，同步底部滚动条的可拖动范围。
    const observer = new ResizeObserver(syncRange)
    observer.observe(region)
    observer.observe(table)
    return () => observer.disconnect()
  }, [pinnedHorizontalScroll])

  const defs = useMemo<ColumnDef<string[]>[]>(() => [
    { id: "__row", header: "#", cell: (ctx) => startRow + ctx.row.index },
    ...columns.map((name, i): ColumnDef<string[]> => ({
      id: `c${i}`,
      header: name || `列 ${i + 1}`,
      accessorFn: (row) => row[i],
      cell: (ctx) => <CellValue value={ctx.getValue() as string | undefined} />,
    })),
  ], [columns, startRow])

  const table = useReactTable({ data: rows, columns: defs, getCoreRowModel: getCoreRowModel() })

  const grid = (
    <table ref={content} className="w-max min-w-full border-collapse text-sm">
      <thead className="sticky top-0 z-10 bg-card">
        {table.getHeaderGroups().map((group) => (
          <tr key={group.id}>
            {group.headers.map((header) => (
              <th
                key={header.id}
                scope="col"
                className={cn(
                  "max-w-[240px] truncate border-b px-3 py-2 text-left font-normal text-muted-foreground",
                  header.id === "__row" && "sticky left-0 w-12 bg-card text-right",
                )}
                title={typeof header.column.columnDef.header === "string" ? header.column.columnDef.header : undefined}
              >
                {flexRender(header.column.columnDef.header, header.getContext())}
              </th>
            ))}
          </tr>
        ))}
      </thead>
      <tbody>
        {table.getRowModel().rows.map((row) => (
          <tr key={row.id} className="hover:bg-card">
            {row.getVisibleCells().map((cell) => {
              const isRow = cell.column.id === "__row"
              const raw = isRow ? "" : String(cell.getValue() ?? "")
              const isNumeric = numeric.test(raw)
              return (
                <td
                  key={cell.id}
                  className={cn(
                    "max-w-[240px] truncate border-b px-3 py-1.5",
                    isRow && "sticky left-0 bg-background text-right text-xs text-muted-foreground tabular-nums",
                    isNumeric && "font-mono tabular-nums",
                    !isRow && (isNumeric && numericAlign === "right" ? "text-right" : "text-left"),
                  )}
                >
                  {flexRender(cell.column.columnDef.cell, cell.getContext())}
                </td>
              )
            })}
          </tr>
        ))}
      </tbody>
    </table>
  )

  if (!pinnedHorizontalScroll) {
    return <div className={cn("overflow-auto rounded-md border", className)}>{grid}</div>
  }

  return (
    <div className={cn("flex h-full min-h-0 min-w-0 flex-col overflow-hidden rounded-md border", className)}>
      <div
        ref={viewport}
        role="region"
        aria-label="工作表数据"
        className="sheet-table-viewport min-h-0 flex-1 overflow-y-auto"
        onScroll={(event) => setScrollLeft(event.currentTarget.scrollLeft)}
      >{grid}</div>
      {scrollWidth > 0 && (
        <div className="flex shrink-0 border-t bg-card px-1.5 py-0.5">
          <input
            type="range"
            aria-label="横向滚动表格"
            className="sheet-horizontal-scroll w-full"
            min={0}
            max={scrollWidth}
            value={scrollLeft}
            onChange={(event) => {
              if (viewport.current) {
                viewport.current.scrollLeft = event.currentTarget.valueAsNumber
                setScrollLeft(viewport.current.scrollLeft)
              }
            }}
          />
        </div>
      )}
    </div>
  )
}
