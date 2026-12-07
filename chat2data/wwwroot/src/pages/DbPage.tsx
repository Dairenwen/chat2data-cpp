// 智能 DB 助手：连接 → 表预览（原表 / 备份表）→ 聊天分析。聊天和结果分析区与 Excel 助手共用组件。
import { useQuery, useQueryClient } from "@tanstack/react-query"
import { useEffect, useRef, useState } from "react"
import { sessionTypes } from "../api/ai"
import { errorMessage } from "../api/client"
import { db } from "../api/db"
import { files } from "../api/files"
import { AnalysisPanel } from "../components/AnalysisPanel"
import { AssistantChat } from "../components/AssistantChat"
import { useAssistantSession } from "../hooks/useAssistantSession"
import { AssistantWorkbench } from "../components/AssistantWorkbench"
import { DbConnectForm } from "../components/DbConnectForm"
import { DbConnectionCard } from "../components/DbConnectionCard"
import { DataTable } from "../components/DataTable"
import { Badge, Button, EmptyState, ErrorState, ListSkeleton } from "../components/ui"
import { navigate, useHashRoute } from "../lib/router"
import { cn, formatSize } from "../lib/utils"
import { useDb } from "../store/db"
import { toast } from "../store/toast"

export function DbPage() {
  const { query } = useHashRoute()
  const fileParam = query.get("file")
  // 从文件详情取得名称与大小，连接确认页展示服务端保存的信息。
  const selectedFile = useQuery({
    queryKey: ["fileInfo", fileParam],
    queryFn: () => files.info(fileParam!),
    enabled: !!fileParam,
  })
  const fileName = selectedFile.data?.fileName ?? "SQLite 文件"
  const queryClient = useQueryClient()
  const { connection, setConnection } = useDb()

  // 已有连接时再次进入先显示连接信息卡片，选择“使用此连接”后进入交互页。
  const [entered, setEntered] = useState(false)
  const [disconnecting, setDisconnecting] = useState(false)
  const [connecting, setConnecting] = useState<unknown>(null)
  const [table, setTable] = useState("")
  const [view, setView] = useState<"backup" | "original">("backup")
  const [tab, setTab] = useState<"data" | "analysis">("data")
  const connectionId = connection?.connectionId ?? ""
  const assistant = useAssistantSession({
    type: sessionTypes.db,
    onReset: () => {
      setTab("data")
      if (useDb.getState().connection && query.get("new")) setEntered(true)
    },
    onHistory: () => {
      if (useDb.getState().connection) setEntered(true)
    },
  })
  const { chat } = assistant

  // 从文件列表打开 SQLite 时由用户确认连接，已有连接先通过卡片断开。
  async function connectFile() {
    setConnecting("pending")
    try {
      const id = await db.connect({ type: "SQLite", SQLite: { fileId: fileParam!, readonly: false } })
      setConnection({ connectionId: id, type: "SQLite", label: fileName })
      setEntered(true)
      setConnecting(null)
      navigate("db")
    } catch (failure) {
      setConnecting(failure)
    }
  }

  const tables = useQuery({
    queryKey: ["dbTables", connectionId],
    queryFn: () => db.tables(connectionId),
    enabled: !!connectionId && entered,
  })
  const current = table && tables.data?.includes(table) ? table : tables.data?.[0] ?? ""

  const status = useQuery({
    queryKey: ["dbStatus", connectionId],
    queryFn: () => db.connectionStatus(connectionId),
    enabled: !!connectionId && entered,
  })
  const modified = !!status.data?.hasModifications && !!status.data.tempTables?.includes(current)

  const data = useQuery({
    queryKey: ["dbTable", connectionId, current, view === "original"],
    queryFn: () => db.tableData(connectionId, current, view === "original"),
    enabled: !!connectionId && !!current,
  })

  // 一轮回答结束后刷新备份表状态和表数据（修改类 SQL 只作用于备份表）。
  const wasStreaming = useRef(false)
  useEffect(() => {
    if (wasStreaming.current && !chat.streaming && connectionId) {
      void status.refetch()
      void data.refetch()
    }
    wasStreaming.current = chat.streaming
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [chat.streaming])

  async function disconnect() {
    setDisconnecting(true)
    try {
      await db.disconnect(connectionId)
      setConnection(null)
      setEntered(false)
      assistant.resetSession()
      setTable("")
      setView("backup")
      queryClient.removeQueries({ queryKey: ["dbTable", connectionId] })
      queryClient.removeQueries({ queryKey: ["dbTables", connectionId] })
      queryClient.removeQueries({ queryKey: ["dbStatus", connectionId] })
    } catch (failure) {
      toast.error(errorMessage(failure))
    } finally {
      setDisconnecting(false)
    }
  }

  if (connecting === "pending") {
    return <p role="status" className="p-6 text-sm text-muted-foreground">正在建立数据库连接…</p>
  }
  if (connecting) {
    return <ErrorState error={connecting} onRetry={() => void connectFile()} />
  }
  if (!connection && fileParam) {
    if (selectedFile.isPending) return <ListSkeleton />
    if (selectedFile.isError) return <ErrorState error={selectedFile.error} onRetry={() => void selectedFile.refetch()} />
    return <div className="grid gap-4 p-6">
      <p className="text-sm">连接 SQLite 文件「{fileName}」 · {formatSize(selectedFile.data.fileSize)}</p>
      <div><Button onClick={() => void connectFile()}>连接</Button></div>
    </div>
  }
  if (!connection) {
    return (
      <div className="h-full overflow-y-auto">
        <DbConnectForm onConnected={(info) => { setConnection(info); setEntered(true) }} />
      </div>
    )
  }
  if (!entered) {
    return (
      <div className="h-full overflow-y-auto">
        {fileParam && <p className="px-6 pt-6 text-sm">当前已有数据库连接，断开后可连接「{fileName}」。</p>}
        <DbConnectionCard info={connection} disconnecting={disconnecting} onUse={() => setEntered(true)} onDisconnect={() => void disconnect()} />
      </div>
    )
  }

  const toolbar = (
    <div className="flex min-w-0 flex-wrap items-center gap-2">
      <Badge>{connection.type}</Badge>
      <select
        aria-label="切换数据表"
        value={current}
        disabled={!tables.data?.length}
        onChange={(event) => setTable(event.target.value)}
        className="h-8 max-w-40 rounded-md border bg-card px-2 text-sm"
      >
        {(tables.data ?? []).map((name) => <option key={name} value={name}>{name}</option>)}
      </select>
      {modified && (
        <div role="group" aria-label="数据来源" className="flex gap-1 rounded-md border bg-card p-0.5">
          {([["original", "原表"], ["backup", "备份表"]] as const).map(([value, label]) => (
            <button
              key={value}
              aria-pressed={view === value}
              onClick={() => setView(value)}
              className={cn("h-7 rounded-md px-2 text-xs transition-ui", view === value ? "bg-secondary" : "text-muted-foreground")}
            >
              {label}
            </button>
          ))}
        </div>
      )}
      <Button variant="ghost" size="sm" disabled={tables.isFetching || data.isFetching || status.isFetching || disconnecting} onClick={() => {
        // 同步表列表、修改状态和当前数据，便于查看数据库中的最新内容。
        void tables.refetch()
        void status.refetch()
        if (current) void data.refetch()
      }}>刷新数据</Button>
      <Button variant="ghost" size="sm" disabled={disconnecting} onClick={() => void disconnect()}>断开连接</Button>
    </div>
  )

  const preview = (
    <div className="flex h-full min-h-0 flex-col">
      {modified && view === "backup" && (
        <p className="shrink-0 border-b px-3 py-2 text-xs text-muted-foreground">修改只作用于备份表，不影响原表。</p>
      )}
      <p className="shrink-0 border-b px-3 py-2 text-xs text-muted-foreground">预览第一页，最多显示 50 行。</p>
      {status.isError && <ErrorState error={status.error} onRetry={() => void status.refetch()} />}
      <div className="min-h-0 flex-1 overflow-auto p-3">
        {tables.isPending ? <ListSkeleton /> : tables.isError ? (
          <ErrorState error={tables.error} onRetry={() => void tables.refetch()} />
        ) : !tables.data.length ? (
          <EmptyState title="数据库中没有数据表" />
        ) : data.isPending ? <ListSkeleton /> : data.isError ? (
          <ErrorState error={data.error} onRetry={() => void data.refetch()} />
        ) : (
          <DataTable
            columns={data.data.tableSchema.columnInfo.map((column) => column.name)}
            rows={data.data.tableData.rows.map((row) => row.cells)}
          />
        )}
      </div>
    </div>
  )

  const chatArea = (compact: boolean) => (
    <AssistantChat
      compact={compact}
      assistant={assistant}
      kind="db"
      onCreate={() => void assistant.createSession()}
      onSend={(text) => assistant.send(text, { connectionId, tableName: current || undefined })}
    />
  )

  return (
    <AssistantWorkbench
      title="智能 DB 助手"
      chat={chatArea}
      data={preview}
      dataLabel="表预览"
      dataToolbar={toolbar}
      analysis={<AnalysisPanel />}
      tab={tab}
      onTabChange={setTab}
    />
  )
}
