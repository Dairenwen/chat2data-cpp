// 智能 DB 助手：连接 → 表预览（原表 / 备份表）→ 聊天分析。聊天和结果分析区与 Excel 助手共用组件。
import { useQuery, useQueryClient } from "@tanstack/react-query"
import { useCallback, useEffect, useRef, useState } from "react"
import { sessionTypes } from "../api/ai"
import { errorMessage, getSessionId } from "../api/client"
import { type DatabaseConfig, db, isConnectionUnavailable } from "../api/db"
import { files } from "../api/files"
import { AnalysisPanel } from "../components/AnalysisPanel"
import { AssistantChat } from "../components/AssistantChat"
import { useAssistantSession } from "../hooks/useAssistantSession"
import { AssistantWorkbench } from "../components/AssistantWorkbench"
import { DbConnectForm } from "../components/DbConnectForm"
import { DbConnectionCard } from "../components/DbConnectionCard"
import { DataTable } from "../components/DataTable"
import { PageLayout } from "../components/PageLayout"
import { Badge, Button, EmptyState, ErrorState, ListSkeleton } from "../components/ui"
import { navigate, useHashRoute } from "../lib/router"
import { cn, formatSize } from "../lib/utils"
import { useDb } from "../store/db"
import { toast } from "../store/toast"

export function DbPage() {
  const { query } = useHashRoute()
  const fileParam = query.get("file")
  const viewingHistory = query.has("open")
  // 从文件详情取得名称与大小，连接确认页展示服务端保存的信息。
  const selectedFile = useQuery({
    queryKey: ["fileInfo", fileParam],
    queryFn: () => files.info(fileParam!),
    enabled: !!fileParam,
  })
  const fileName = selectedFile.data?.fileName ?? "SQLite 文件"
  const queryClient = useQueryClient()
  const { connection, operation, setConnection, setOperation } = useDb()

  // 已有连接时再次进入先显示连接信息卡片，选择“使用此连接”后进入交互页。
  const [entered, setEntered] = useState(false)
  const [switching, setSwitching] = useState(false)
  const [fileConnectError, setFileConnectError] = useState<unknown>(null)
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
    onHistory: (history) => {
      // 历史只保存表名，继续查询时使用当前登录用户的有效连接。
      setTable(history.dbConnectionInfo ? JSON.parse(history.dbConnectionInfo).tableName : "")
      if (useDb.getState().connection) setEntered(true)
    },
  })
  const { chat, resetSession } = assistant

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
      const last = chat.messages.at(-1)
      if (!last?.incomplete && last?.role === "assistant" && /^工作副本已处理，影响 \d+ 行。$/.test(last.content)) {
        setView("backup")
        setTab("data")
        void queryClient.invalidateQueries({ queryKey: ["dbTable", connectionId, current, false] })
      } else if (current) void data.refetch()
    }
    wasStreaming.current = chat.streaming
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [chat.streaming])

  const clearConnection = useCallback((id: string, unavailable = false) => {
    if (useDb.getState().connection?.connectionId !== id) return
    setConnection(null)
    setEntered(false)
    if (!viewingHistory) resetSession()
    setTable("")
    setView("backup")
    queryClient.removeQueries({ queryKey: ["dbTable", id] })
    queryClient.removeQueries({ queryKey: ["dbTables", id] })
    queryClient.removeQueries({ queryKey: ["dbStatus", id] })
    if (unavailable) toast.info("数据库连接已失效，请重新连接。")
  }, [queryClient, resetSession, setConnection, viewingHistory])

  // 表列表、状态和预览都可能先发现连接已被服务端回收。
  const unavailable = [tables.error, status.error, data.error].some(isConnectionUnavailable)
  useEffect(() => {
    if (unavailable) clearConnection(connectionId, true)
  }, [unavailable, connectionId, clearConnection])

  async function closeCurrentConnection() {
    const current = useDb.getState().connection
    if (!current) return
    try {
      await db.disconnect(current.connectionId)
    } catch (failure) {
      if (!isConnectionUnavailable(failure)) throw failure
      clearConnection(current.connectionId, true)
      return
    }
    clearConnection(current.connectionId)
  }

  async function connect(database: DatabaseConfig, label: string) {
    if (useDb.getState().operation) return
    const session = getSessionId()
    const origin = location.hash
    setOperation("connect")
    try {
      // MySQL、SQLite 和文件入口共用这一流程。确认旧连接已断开后，再建立新连接。
      await closeCurrentConnection()
      if (getSessionId() !== session) return
      const id = await db.connect(database)
      if (getSessionId() !== session) return
      setConnection({ connectionId: id, type: database.type, label })
      setEntered(true)
      setSwitching(false)
      setTab("data")
      if (fileParam && location.hash === origin) navigate("db")
    } finally {
      setOperation(null)
    }
  }

  async function connectFile(fileId: string) {
    setFileConnectError(null)
    try {
      await connect({ type: "SQLite", SQLite: { fileId, readonly: false } }, fileName)
    } catch (failure) {
      setFileConnectError(failure)
    }
  }

  async function disconnect() {
    if (useDb.getState().operation) return
    setOperation("disconnect")
    try {
      await closeCurrentConnection()
    } catch (failure) {
      toast.error(errorMessage(failure))
    } finally {
      setOperation(null)
    }
  }

  if (!connection || !entered || switching || fileParam) {
    const form = (
      <PageLayout title={connection ? "数据库连接" : "连接数据库"} className="@container grid gap-6">
        {connection && (
          <DbConnectionCard
            info={connection}
            operation={operation}
            onUse={() => {
              setEntered(true)
              setSwitching(false)
              if (fileParam) navigate("db")
            }}
            onSwitch={switching ? undefined : () => setSwitching(true)}
            onDisconnect={() => void disconnect()}
          />
        )}
        {fileParam && !switching && (
          selectedFile.isPending ? <ListSkeleton /> : selectedFile.isError ? (
            <ErrorState error={selectedFile.error} onRetry={() => void selectedFile.refetch()} />
          ) : (
            <div className="grid gap-3">
              <p className="text-sm">连接 SQLite 文件「{fileName}」 · {formatSize(selectedFile.data.fileSize)}</p>
              {fileConnectError != null && <p role="alert" className="text-sm text-destructive">{errorMessage(fileConnectError)}</p>}
              <div>
                <Button disabled={!!operation} onClick={() => void connectFile(fileParam)}>
                  {operation === "connect" ? "连接中…" : connection ? "切换到此 SQLite" : "连接"}
                </Button>
              </div>
            </div>
          )
        )}
        {(switching || (!connection && !fileParam)) && (
          <div className="grid gap-3">
            {connection && <p className="text-sm text-muted-foreground">连接新数据库时会先断开当前连接。</p>}
            <DbConnectForm onConnect={connect} disabled={!!operation} />
          </div>
        )}
      </PageLayout>
    )
    // 断开连接后仍能查看历史和图表，重新连接后继续询问。
    if (!connection && viewingHistory && !fileParam) {
      return <AssistantWorkbench title="智能 DB 助手" data={form} dataLabel="连接数据库"
        chat={(compact) => <AssistantChat assistant={assistant} compact={compact} kind="db" busy
          onCreate={() => void assistant.createSession()} onSend={(text) => assistant.send(text)} />}
        chartEvent={assistant.chat.chartEvent} analysis={<AnalysisPanel rounds={chat.rounds} />} tab={tab} onTabChange={setTab} />
    }
    return form
  }

  const toolbar = (
    <div className="flex min-w-0 flex-wrap items-center gap-2">
      <Badge>{connection.type}</Badge>
      <select
        aria-label="切换数据表"
        value={current}
        disabled={!tables.data?.length}
        onChange={(event) => { setTable(event.target.value); setView("backup") }}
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
      <div className="ml-auto flex flex-wrap items-center justify-end gap-1">
        <Button variant="ghost" size="sm" disabled={!!operation} onClick={() => setSwitching(true)}>切换连接</Button>
        <Button variant="ghost" size="sm" disabled={tables.isFetching || data.isFetching || status.isFetching || !!operation} onClick={() => {
          // 同步表列表、修改状态和当前数据，便于查看数据库中的最新内容。
          void tables.refetch()
          void status.refetch()
          if (current) void data.refetch()
        }}>刷新数据</Button>
        <Button variant="ghost" size="sm" disabled={!!operation} onClick={() => void disconnect()}>断开连接</Button>
      </div>
    </div>
  )

  const preview = (
    <div className="flex h-full min-h-0 flex-col">
      {modified && view === "backup" && (
        <p className="shrink-0 border-b px-3 py-2 text-xs text-muted-foreground">修改只作用于备份表，不影响原表。</p>
      )}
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
            numericAlign="left"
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
      busy={!current || !!operation}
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
      chartEvent={assistant.chat.chartEvent} analysis={<AnalysisPanel rounds={assistant.chat.rounds} />}
      tab={tab}
      onTabChange={setTab}
    />
  )
}
