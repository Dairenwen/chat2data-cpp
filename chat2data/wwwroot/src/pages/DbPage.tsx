// 智能 DB 助手：连接 → 表预览（原表 / 备份表）→ 聊天分析。聊天和结果分析区与 Excel 助手共用组件。
import { useQuery, useQueryClient } from "@tanstack/react-query"
import { useCallback, useEffect, useRef, useState } from "react"
import { ai, sessionTypes } from "../api/ai"
import { errorMessage, getSessionId } from "../api/client"
import { type DatabaseConfig, db, isConnectionUnavailable } from "../api/db"
import { files } from "../api/files"
import { AnalysisPanel } from "../components/AnalysisPanel"
import { AssistantChat } from "../components/AssistantChat"
import { useAssistantSession } from "../hooks/useAssistantSession"
import { AssistantWorkbench } from "../components/AssistantWorkbench"
import { DbConnectForm } from "../components/DbConnectForm"
import { PasswordInput } from "../components/PasswordInput"
import { DbConnectionCard } from "../components/DbConnectionCard"
import { TablePager } from "../components/TablePager"
import { DataTable } from "../components/DataTable"
import { PageLayout } from "../components/PageLayout"
import { Badge, Button, EmptyState, ErrorState, ListSkeleton } from "../components/ui"
import { navigate, useHashRoute } from "../lib/router"
import { cn, formatSize } from "../lib/utils"
import { clearLastDb, lastDbChat, markLastDb, readSource, rememberSource, useDb } from "../store/db"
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
  const { connections, operation, setConnection, setOperation } = useDb()
  const chatId = query.get("open") ?? ""
  const connection = chatId ? connections.find(c => c.chatId === chatId) : query.has("new") ? undefined : connections[0]
  const [source, setSource] = useState(() => chatId ? readSource(chatId) : undefined)
  const [failure, setFailure] = useState("")
  const [dataEvent, setDataEvent] = useState(0)
  const [attempt, setAttempt] = useState(0)
  const [password, setPassword] = useState("")
  const [fileConnectError, setFileConnectError] = useState<unknown>(null)
  const [page, setPage] = useState(1)
  const [pageSize, setPageSize] = useState(50)
  const [table, setTable] = useState("")
  const [view, setView] = useState<"backup" | "original">("backup")
  const [tab, setTab] = useState<"data" | "analysis">("data")
  const assistant = useAssistantSession({
    type: sessionTypes.db,
    onHistory: history => {
      const info = JSON.parse(history.dbConnectionInfo || "{}")
      setPage(1)
      setTable(info.tableName ?? "")
    },
  })
  const { chat } = assistant
  const entered = !!chatId && assistant.sessionId === chatId && !assistant.history.loading
  const connectionId = entered ? connection?.connectionId ?? "" : ""
  const sourceLabel = source?.type === "MySQL" ? `${source.username}@${source.host}:${source.port}/${source.name}` : "SQLite"
  const manualDisconnect = useRef(false)
  const autoStarted = useRef(false)
  const mounted = useRef(false)
  useEffect(() => {
    mounted.current = true
    return () => { mounted.current = false }
  }, [])

  // 直接进入 DB 助手时恢复上次使用的会话，显式打开文件或新建会话优先。
  const [resume] = useState(() => !chatId && !fileParam && !query.has("new") && !connection ? lastDbChat() : null)
  useEffect(() => {
    if (resume) location.replace(`#/db?open=${encodeURIComponent(resume)}`)
  }, [resume])
  useEffect(() => {
    if (connectionId) markLastDb(chatId)
  }, [connectionId, chatId])

  function requestConnection() {
    setDataEvent(value => value + 1)
    toast.info(connectionId ? "请先选择数据表，再重新发送。" : "请先连接原数据库，再重新发送。")
  }

  // 登录后只恢复当前打开的会话。操作进行中切页时，旧请求不得覆盖新页面。
  async function restore() {
    if (!source || !entered || useDb.getState().operation) return
    const session = getSessionId()
    setOperation("connect")
    const tries = 3
    const database: DatabaseConfig = source.type === "SQLite"
      ? { type: "SQLite", SQLite: { fileId: source.fileId, readonly: source.readonly } }
      : { type: "MySQL", MySQL: { host: source.host, port: source.port, name: source.name, username: source.username, charset: source.charset, password } }
    setFailure("")
    try {
      for (let i = 1; i <= tries; i++) {
        if (!mounted.current || getSessionId() !== session) return
        setAttempt(i)
        try {
          const id = await db.connect(database)
          if (getSessionId() !== session) return
          setConnection({ chatId, connectionId: id, type: source.type, label: sourceLabel })
          manualDisconnect.current = false
          setPassword("")
          if (source.type === "MySQL" && !!password !== source.requiresPassword) setSource(rememberSource(chatId, database))
          setTab("data")
          return
        } catch (error) {
          if (i === tries) setFailure(`连接失败（已尝试 ${tries} 次）。${errorMessage(error)}`)
          else await new Promise(resolve => setTimeout(resolve, i * 700))
        }
      }
    } finally {
      setAttempt(0)
      setOperation(null)
    }
  }

  useEffect(() => {
    if (!entered || !source || connection || operation || manualDisconnect.current || autoStarted.current) return
    if (source.type === "MySQL" && source.requiresPassword) return
    autoStarted.current = true
    void restore()
  }, [entered, source, connection, operation])

  const tables = useQuery({
    queryKey: ["dbTables", connectionId],
    queryFn: () => db.tables(connectionId),
    enabled: !!connectionId && entered,
  })
  const current = table ? (tables.data?.includes(table) ? table : "") : tables.data?.[0] ?? ""

  const status = useQuery({
    queryKey: ["dbStatus", connectionId],
    queryFn: () => db.connectionStatus(connectionId),
    enabled: !!connectionId && entered,
  })
  const modified = !!status.data?.hasModifications && !!status.data.tempTables?.includes(current)

  const data = useQuery({
    queryKey: ["dbTable", connectionId, current, view === "original", page, pageSize],
    queryFn: () => db.tableData(connectionId, current, view === "original", page, pageSize),
    enabled: !!connectionId && !!current,
  })

  // 一轮回答结束后刷新备份表状态和表数据（修改类 SQL 只作用于备份表）。
  const wasStreaming = useRef(false)
  useEffect(() => {
    if (wasStreaming.current && !chat.streaming && connectionId) {
      void status.refetch()
      const last = chat.messages.at(-1)
      if (!last?.incomplete && last?.role === "assistant" && /^工作副本已处理，影响 \d+ 行。$/.test(last.content)) {
        setPage(1)
        setView("backup")
        setTab("data")
        void queryClient.invalidateQueries({ queryKey: ["dbTable", connectionId, current, false] })
      } else if (current) void data.refetch()
    }
    wasStreaming.current = chat.streaming
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [chat.streaming])

  const clearConnection = useCallback((id: string, unavailable = false) => {
    const active = useDb.getState().connections.find(c => c.connectionId === id)
    if (!active) return
    setPage(1)
    setConnection(null, active.chatId)
    setView("backup")
    queryClient.removeQueries({ queryKey: ["dbTable", id] })
    queryClient.removeQueries({ queryKey: ["dbTables", id] })
    queryClient.removeQueries({ queryKey: ["dbStatus", id] })
    if (unavailable) toast.info("数据库连接已失效，请重新连接。")
  }, [queryClient, setConnection])

  const unavailable = [tables.error, status.error, data.error].some(isConnectionUnavailable)
  useEffect(() => {
    if (unavailable && connectionId) clearConnection(connectionId, true)
  }, [unavailable, connectionId, clearConnection])

  async function closeCurrentConnection() {
    if (!connection) return
    try {
      await db.disconnect(connection.connectionId)
    } catch (error) {
      if (!isConnectionUnavailable(error)) throw error
    }
    clearLastDb(connection.chatId)
    manualDisconnect.current = true
    clearConnection(connection.connectionId)
  }

  const pendingChat = useRef("")
  async function connect(database: DatabaseConfig, label: string) {
    if (useDb.getState().operation || (chatId && !entered)) return
    const session = getSessionId()
    setOperation("connect")
    try {
      if (!chatId && !pendingChat.current) {
        if (!assistant.models.modelId) throw new Error("请等待模型加载完成。")
        const created = await ai.createSession(assistant.models.modelId, "db")
        pendingChat.current = created.chatSessionId
        void queryClient.invalidateQueries({ queryKey: ["chatSessions"] })
      }
      if (getSessionId() !== session || !mounted.current) return
      const target = chatId || pendingChat.current
      const id = await db.connect(database)
      if (getSessionId() !== session) return
      setConnection({ chatId: target, connectionId: id, type: database.type, label })
      setSource(rememberSource(target, database))
      setTab("data")
      if (!chatId && mounted.current) navigate("db", { open: target })
    } finally {
      setOperation(null)
    }
  }

  async function switchSource() {
    if (useDb.getState().operation || chat.streaming || !window.confirm("切换会丢失当前工作副本，确定切换吗？")) return
    setOperation("disconnect")
    try {
      await closeCurrentConnection()
      if (mounted.current) navigate("db", { new: String(Date.now()) })
    } catch (error) {
      toast.error(errorMessage(error))
    } finally {
      setOperation(null)
    }
  }

  async function connectFile(fileId: string) {
    setFileConnectError(null)
    try {
      if (connection) await closeCurrentConnection()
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

  if (!connection || !entered || fileParam) {
    const form = (
      <PageLayout title={connection ? "数据库连接" : "连接数据库"}
        hint={entered && !source && !connection && chat.messages.length ? "请确认原数据库后连接。连接成功后将固定数据源。" : undefined}
        className="@container grid gap-6">
        {connection && !chatId && (
          <DbConnectionCard
            info={connection}
            operation={operation}
            onUse={() => navigate("db", { open: connection.chatId })}
            onSwitch={() => void switchSource()}
            onDisconnect={() => void disconnect()}
          />
        )}
        {fileParam && (
          selectedFile.isPending ? <ListSkeleton /> : selectedFile.isError ? (
            <ErrorState error={selectedFile.error} onRetry={() => void selectedFile.refetch()} />
          ) : (
            <div className="grid gap-3">
              <p className="text-sm">连接 SQLite 文件「{fileName}」 · {formatSize(selectedFile.data.fileSize)}</p>
              {fileConnectError != null && <p role="alert" className="text-sm text-destructive">{errorMessage(fileConnectError)}</p>}
              <div>
                <Button disabled={!!operation} onClick={() => { if (!connection || window.confirm("切换会丢失当前工作副本，确定切换吗？")) void connectFile(fileParam) }}>
                  {operation === "connect" ? "连接中…" : connection ? "切换到此 SQLite" : "连接"}
                </Button>
              </div>
            </div>
          )
        )}
        {source && !connection && (
          <div className="grid gap-4 text-sm">
            <p className="break-all">{source.type === "SQLite" ? "SQLite" : "MySQL · " + sourceLabel}</p>
            {attempt > 0 ? <p role="status">正在连接，第 {attempt} 次尝试…</p> : <>
              {failure && <p role="alert" className="text-destructive">{failure}</p>}
              {source.type === "MySQL" && (
                <PasswordInput aria-label="数据库密码" placeholder="请输入数据库密码，浏览器不保存密码" autoComplete="off" value={password} onChange={e => setPassword(e.target.value)} />
              )}
              <div className="flex flex-wrap gap-2">
                <Button disabled={!!operation} onClick={() => void restore()}>重新连接</Button>
                <Button variant="ghost" disabled={!!operation || chat.streaming} onClick={() => void switchSource()}>切换连接</Button>
              </div>
            </>}
          </div>
        )}
        {!source && !connection && !fileParam && (!chatId || entered) && !query.has("new") && (
          <div className="grid gap-3">
            <DbConnectForm onConnect={connect} disabled={!!operation || !assistant.models.modelId} />
          </div>
        )}
      </PageLayout>
    )
    // 断开连接后仍能查看历史和图表，重新连接后继续询问。
    if (viewingHistory && !fileParam) {
      return <AssistantWorkbench dataEvent={dataEvent} selectSource={entered && !connection} title="智能 DB 助手" data={form} dataLabel="连接数据库"
        chat={(compact) => <AssistantChat assistant={assistant} compact={compact} kind="db" busy onResendBlocked={!operation && entered ? requestConnection : undefined}
          onCreate={() => void assistant.createSession()} onSend={(text) => assistant.send(text)} />}
        chartEvent={assistant.chat.chartEvent} analysis={<AnalysisPanel rounds={chat.rounds} />} tab={tab} onTabChange={setTab} />
    }
    return form
  }

  const toolbar = (
    <div className="flex min-w-0 flex-wrap items-center gap-2">
      <Badge>{connection.type}</Badge>
      {connection.type === "MySQL" && <span className="max-w-40 truncate text-xs" title={connection.label}>{connection.label}</span>}
      <select
        aria-label="切换数据表"
        value={current}
        disabled={!tables.data?.length}
        onChange={(event) => { setPage(1); setTable(event.target.value); setView("backup") }}
        className="h-8 max-w-40 rounded-md border bg-card px-2 text-sm"
      >
        {table && !current && <option value="">请选择表</option>}
        {(tables.data ?? []).map((name) => <option key={name} value={name}>{name}</option>)}
      </select>
      {modified && (
        <div role="group" aria-label="数据来源" className="flex gap-1 rounded-md border bg-card p-0.5">
          {([["original", "原表"], ["backup", "备份表"]] as const).map(([value, label]) => (
            <button
              key={value}
              aria-pressed={view === value}
              onClick={() => { setPage(1); setView(value) }}
              className={cn("h-7 rounded-md px-2 text-xs transition-ui", view === value ? "bg-secondary" : "text-muted-foreground")}
            >
              {label}
            </button>
          ))}
        </div>
      )}
      <div className="ml-auto flex flex-wrap items-center justify-end gap-1">
        <Button variant="ghost" size="sm" disabled={!!operation || chat.streaming} onClick={() => void switchSource()}>切换连接</Button>
        <Button variant="ghost" size="sm" disabled={tables.isFetching || data.isFetching || status.isFetching || !!operation} onClick={() => {
          // 同步表列表、修改状态和当前数据，便于查看数据库中的最新内容。
          setPage(1)
          void tables.refetch()
          void status.refetch()
          if (current) void queryClient.invalidateQueries({ queryKey: ["dbTable", connectionId, current] })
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
        ) : !current ? <EmptyState title="原数据表已不可用，请选择其他表" /> : data.isPending ? <ListSkeleton /> : data.isError ? (
          <ErrorState error={data.error} onRetry={() => void data.refetch()} />
        ) : (
          <DataTable
            key={JSON.stringify([current, view, page, pageSize])}
            startRow={(data.data.tableData.currentPage - 1) * data.data.tableData.pageSize + 1}
            pinnedHorizontalScroll
            columns={data.data.tableSchema.columnInfo.map((column) => column.name)}
            rows={data.data.tableData.rows.map((row) => row.cells)}
            numericAlign="left"
          />
        )}
      </div>
      {current && data.data && (
        <div className="flex shrink-0 flex-wrap items-center gap-x-2 border-t bg-card px-3 text-xs text-muted-foreground">
          <span>共 {data.data.tableData.totalRows} 行</span>
          <TablePager page={page} pageSize={pageSize} totalPages={data.data.tableData.totalPages} setPage={setPage} setPageSize={setPageSize} />
        </div>
      )}
    </div>
  )

  const chatArea = (compact: boolean) => (
    <AssistantChat
      compact={compact}
      assistant={assistant}
      kind="db"
      busy={!current || !!operation}
      onResendBlocked={!operation && !current ? requestConnection : undefined}
      onCreate={() => void assistant.createSession()}
      onSend={(text) => assistant.send(text, { connectionId, tableName: current || undefined })}
    />
  )

  return (
    <AssistantWorkbench
      dataEvent={dataEvent}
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
