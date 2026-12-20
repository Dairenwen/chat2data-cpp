// 数据库连接界面：分段控件选择 MySQL 或 SQLite。
// 密码只保存在组件内存中，不写入 localStorage 或日志。
import { zodResolver } from "@hookform/resolvers/zod"
import { useQuery } from "@tanstack/react-query"
import { useRef, useState } from "react"
import { useForm } from "react-hook-form"
import { z } from "zod"
import { ApiError, errorMessage } from "../api/client"
import type { DatabaseConfig } from "../api/db"
import { files } from "../api/files"
import { uploadMaxBytes, sqliteExt } from "../lib/constants"
import { queryClient } from "../lib/query"
import { cn, formatDateTime, formatSize } from "../lib/utils"
import { PasswordInput } from "./PasswordInput"
import { Button, Input } from "./ui"

export type ConnectedInfo = { chatId: string; connectionId: string; type: "MySQL" | "SQLite"; label: string }
type Props = { onConnect: (database: DatabaseConfig, label: string) => Promise<void> }

const connectionFields = "grid items-start gap-x-6 gap-y-5 @lg:grid-cols-2"
const connectionActions = "grid @lg:col-span-2 @lg:flex @lg:justify-end"

const mysqlSchema = z.object({
  host: z.string().trim().min(1, "请输入主机地址"),
  port: z.coerce.number({ message: "请输入端口号" }).int("端口号必须是整数").min(1, "端口号范围 1-65535").max(65535, "端口号范围 1-65535"),
  name: z.string().trim().min(1, "请输入数据库名称"),
  username: z.string().trim().min(1, "请输入用户名"),
  password: z.string(),
  charset: z.string().trim().min(1, "请输入字符集"),
})
type MySqlValues = z.infer<typeof mysqlSchema>

function Field({ label, error, children }: { label: string; error?: string; children: React.ReactNode }) {
  return (
    <label className="grid min-w-0 gap-1.5 text-sm">
      {label}
      {children}
      {error && <span role="alert" className="text-xs text-destructive">{error}</span>}
    </label>
  )
}

function MySqlForm({ onConnect }: Props) {
  const form = useForm({
    resolver: zodResolver(mysqlSchema),
    defaultValues: { host: "", port: 3306, name: "", username: "", password: "", charset: "utf8mb4" },
  })
  const [error, setError] = useState<unknown>(null)
  const { errors, isSubmitting } = form.formState

  const submit = form.handleSubmit(async (values: MySqlValues) => {
    setError(null)
    const database: DatabaseConfig = { type: "MySQL", MySQL: { ...values, host: values.host.trim(), name: values.name.trim(), username: values.username.trim() } }
    try {
      await onConnect(database, `${database.MySQL.host}:${values.port}/${database.MySQL.name}`)
    } catch (failure) {
      setError(failure)
    }
  })

  return (
    <form onSubmit={submit} className={connectionFields} noValidate>
      <Field label="主机地址" error={errors.host?.message}><Input autoComplete="off" {...form.register("host")} /></Field>
      <Field label="端口号" error={errors.port?.message}><Input inputMode="numeric" {...form.register("port")} /></Field>
      <Field label="数据库名称" error={errors.name?.message}><Input autoComplete="off" {...form.register("name")} /></Field>
      <Field label="字符集" error={errors.charset?.message}><Input {...form.register("charset")} /></Field>
      <Field label="用户名" error={errors.username?.message}><Input autoComplete="off" {...form.register("username")} /></Field>
      <Field label="密码" error={errors.password?.message}><PasswordInput autoComplete="off" {...form.register("password")} /></Field>
      {error != null && <p role="alert" className="text-sm text-destructive @lg:col-span-2">{errorMessage(error)}</p>}
      <div className={connectionActions}>
        <Button type="submit" className="@lg:min-w-32" disabled={isSubmitting}>{isSubmitting ? "连接中…" : "连接"}</Button>
      </div>
    </form>
  )
}

const isSqliteFile = (name: string) => name.toLowerCase().endsWith(`.${sqliteExt}`)

// 已上传文件和本地上传共用同一个连接入口。
function SqliteForm({ onConnect }: Props) {
  const input = useRef<HTMLInputElement>(null)
  const [source, setSource] = useState<"existing" | "upload">("existing")
  const [selectedFileId, setSelectedFileId] = useState("")
  const [file, setFile] = useState<File>()
  const [fileId, setFileId] = useState("")
  const [percent, setPercent] = useState(0)
  const [busy, setBusy] = useState<"" | "upload" | "connect">("")
  const [error, setError] = useState<unknown>(null)
  const uploaded = useQuery({ queryKey: ["files"], queryFn: files.list, enabled: source === "existing" })
  const sqliteFiles = uploaded.isSuccess ? uploaded.data.filter((item) => isSqliteFile(item.fileName)) : []
  const target = source === "existing"
    ? sqliteFiles.find((item) => item.fileId === selectedFileId)
    : file && fileId ? { fileId, fileName: file.name } : undefined

  function choose(next: File | undefined) {
    if (!next) return
    setFileId("")
    setPercent(0)
    if (!isSqliteFile(next.name) || next.size === 0 || next.size > uploadMaxBytes) {
      setFile(undefined)
      setError(new ApiError("请选择有效的 .db 文件，大小为 1 字节至 10 MB。", "business"))
      return
    }
    setError(null)
    setFile(next)
  }

  async function upload() {
    if (!file) return
    setBusy("upload")
    setError(null)
    try {
      setFileId(await files.uploadSqlite(file, setPercent))
      // 上传完成后刷新文件列表，避免切换到「我的文件」时显示旧数据。
      void queryClient.invalidateQueries({ queryKey: ["files"] })
    } catch (failure) {
      setError(failure)
    } finally {
      setBusy("")
    }
  }

  async function connect() {
    if (!target) return
    setBusy("connect")
    setError(null)
    try {
      await onConnect({ type: "SQLite", SQLite: { fileId: target.fileId, readonly: false } }, target.fileName)
    } catch (failure) {
      setError(failure)
    } finally {
      setBusy("")
    }
  }

  return (
    <div className={connectionFields}>
      <div className="grid min-w-0 gap-1.5 text-sm">
        <span>文件来源</span>
        <div role="group" aria-label="SQLite 文件来源" className="segmented h-9 w-full border">
          {([["existing", "选择已上传文件"], ["upload", "上传新文件"]] as const).map(([value, label]) => (
            <button
              key={value}
              type="button"
              className="min-w-0 flex-1 px-1.5 hover:bg-accent disabled:opacity-45"
              aria-pressed={source === value}
              disabled={!!busy}
              onClick={() => { setSource(value); setError(null) }}
            >{label}</button>
          ))}
        </div>
      </div>
      {source === "existing" ? (
        <div className="grid min-w-0 gap-1.5">
          <Field label="SQLite 文件">
            <select
              value={selectedFileId}
              disabled={!!busy || !sqliteFiles.length}
              className="h-9 min-w-0 w-full truncate rounded-md border bg-card px-3 text-sm text-foreground focus-visible:border-ring/35 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring/10 disabled:text-muted-foreground"
              onChange={(event) => { setSelectedFileId(event.currentTarget.value); setError(null) }}
            >
              <option value="">{uploaded.isPending ? "正在加载文件…" : "请选择文件"}</option>
              {sqliteFiles.map((item) => (
                <option key={item.fileId} value={item.fileId}>
                  {item.fileName} · {formatSize(item.fileSize)} · {formatDateTime(item.uploadTime)}
                </option>
              ))}
            </select>
          </Field>
          {uploaded.isError ? (
            <div className="flex items-center gap-2">
              <p role="alert" className="text-xs text-destructive">{errorMessage(uploaded.error)}</p>
              <Button size="sm" variant="ghost" onClick={() => void uploaded.refetch()}>重试</Button>
            </div>
          ) : uploaded.isSuccess && !sqliteFiles.length && (
            <p className="text-xs text-muted-foreground">还没有 SQLite 文件</p>
          )}
        </div>
      ) : (
        <div className="grid min-w-0 gap-1.5 text-sm">
          <span>SQLite 文件</span>
          <input ref={input} type="file" accept=".db" hidden onChange={(event) => { choose(event.target.files?.[0]); event.target.value = "" }} />
          <div className="flex min-w-0 gap-2">
            <div className={cn("flex h-9 min-w-0 flex-1 items-center rounded-md border bg-card px-3", !file && "text-muted-foreground")}>
              <span className="truncate" title={file?.name}>{file?.name ?? "选择本地文件"}</span>
            </div>
            <Button variant="outline" className="px-3" disabled={!!busy} onClick={() => input.current?.click()}>浏览</Button>
            <Button variant="outline" className="px-3" disabled={!file || !!busy || !!fileId} onClick={() => void upload()}>
              {busy === "upload" ? `上传中 ${percent}%` : fileId ? "已上传" : "上传"}
            </Button>
          </div>
          <p className="text-xs text-muted-foreground">仅支持 .db 文件，不超过 10 MB</p>
        </div>
      )}
      {error != null && <p role="alert" className="text-sm text-destructive @lg:col-span-2">{errorMessage(error)}</p>}
      <div className={connectionActions}>
        <Button className="@lg:min-w-32" disabled={!target || !!busy} onClick={() => void connect()}>{busy === "connect" ? "连接中…" : "连接"}</Button>
      </div>
    </div>
  )
}

export function DbConnectForm({ onConnect, disabled }: Props & { disabled: boolean }) {
  const [type, setType] = useState<"MySQL" | "SQLite">("MySQL")
  return (
    <fieldset disabled={disabled} className="grid min-w-0 gap-8">
      <div role="tablist" aria-label="数据库类型" className="segmented w-full max-w-sm [&>button]:flex-1">
        {(["MySQL", "SQLite"] as const).map((item) => (
          <button
            key={item}
            role="tab"
            aria-selected={type === item}
            onClick={() => setType(item)}
            className={cn("h-8 rounded-md text-sm transition-ui", type === item ? "bg-secondary" : "text-muted-foreground hover:text-foreground")}
          >
            {item}
          </button>
        ))}
      </div>
      {type === "MySQL" ? <MySqlForm onConnect={onConnect} /> : <SqliteForm onConnect={onConnect} />}
    </fieldset>
  )
}
