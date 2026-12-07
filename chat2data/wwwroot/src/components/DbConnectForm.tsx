// 数据库连接界面：分段控件选择 MySQL 或 SQLite。
// 密码只保存在组件内存中，不写入 localStorage 或日志。
import { zodResolver } from "@hookform/resolvers/zod"
import { useRef, useState } from "react"
import { useForm } from "react-hook-form"
import { z } from "zod"
import { ApiError, errorMessage } from "../api/client"
import { db } from "../api/db"
import type { DatabaseConfig } from "../api/db"
import { files } from "../api/files"
import { uploadMaxBytes, sqliteExt } from "../lib/constants"
import { queryClient } from "../lib/query"
import { cn } from "../lib/utils"
import { PageLayout } from "./PageLayout"
import { PasswordInput } from "./PasswordInput"
import { Button, Input } from "./ui"

export type ConnectedInfo = { connectionId: string; type: "MySQL" | "SQLite"; label: string }
type Props = { onConnected: (info: ConnectedInfo) => void }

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

function MySqlForm({ onConnected }: Props) {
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
      const connectionId = await db.connect(database)
      onConnected({ connectionId, type: "MySQL", label: `${values.host.trim()}:${values.port}/${values.name.trim()}` })
    } catch (failure) {
      setError(failure)
    }
  })

  return (
    <form onSubmit={submit} className="grid items-start gap-x-6 gap-y-5 @lg:grid-cols-2" noValidate>
      <Field label="主机地址" error={errors.host?.message}><Input autoComplete="off" {...form.register("host")} /></Field>
      <Field label="端口号" error={errors.port?.message}><Input inputMode="numeric" {...form.register("port")} /></Field>
      <Field label="数据库名称" error={errors.name?.message}><Input autoComplete="off" {...form.register("name")} /></Field>
      <Field label="字符集" error={errors.charset?.message}><Input {...form.register("charset")} /></Field>
      <Field label="用户名" error={errors.username?.message}><Input autoComplete="off" {...form.register("username")} /></Field>
      <Field label="密码" error={errors.password?.message}><PasswordInput autoComplete="off" {...form.register("password")} /></Field>
      {error != null && <p role="alert" className="text-sm text-destructive @lg:col-span-2">{errorMessage(error)}</p>}
      <div className="grid @lg:col-span-2 @lg:flex @lg:justify-end">
        <Button type="submit" className="@lg:min-w-32" disabled={isSubmitting}>{isSubmitting ? "连接中…" : "连接"}</Button>
      </div>
    </form>
  )
}

// SQLite 三步引导：浏览选择 .db 文件 → 上传 → 连接。
function SqliteForm({ onConnected }: Props) {
  const input = useRef<HTMLInputElement>(null)
  const [file, setFile] = useState<File>()
  const [fileId, setFileId] = useState("")
  const [percent, setPercent] = useState(0)
  const [busy, setBusy] = useState<"" | "upload" | "connect">("")
  const [error, setError] = useState<unknown>(null)

  function choose(next: File | undefined) {
    if (!next) return
    setFileId("")
    setPercent(0)
    const ext = next.name.includes(".") ? next.name.split(".").pop()!.toLowerCase() : ""
    if (ext !== sqliteExt || next.size === 0 || next.size > uploadMaxBytes) {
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
    if (!file || !fileId) return
    setBusy("connect")
    setError(null)
    try {
      const connectionId = await db.connect({ type: "SQLite", SQLite: { fileId, readonly: false } })
      onConnected({ connectionId, type: "SQLite", label: file.name })
    } catch (failure) {
      setError(failure)
    } finally {
      setBusy("")
    }
  }

  return (
    <ol className="grid items-start gap-x-6 gap-y-5 @xl:grid-cols-3">
      <li className="grid min-w-0 gap-2 text-sm">
        <span>1. 浏览：选择 .db 文件</span>
        <div className="flex items-center gap-3">
          <Button variant="outline" disabled={!!busy} onClick={() => input.current?.click()}>浏览</Button>
          <span className="min-w-0 truncate text-muted-foreground" title={file?.name}>{file?.name ?? "未选择文件"}</span>
        </div>
        <input ref={input} type="file" accept=".db" hidden onChange={(event) => { choose(event.target.files?.[0]); event.target.value = "" }} />
      </li>
      <li className="grid gap-2 text-sm">
        <span>2. 上传</span>
        <div className="flex items-center gap-3">
          <Button variant="outline" disabled={!file || !!busy || !!fileId} onClick={() => void upload()}>
            {busy === "upload" ? `上传中 ${percent}%` : fileId ? "已上传" : "上传"}
          </Button>
        </div>
      </li>
      <li className="grid gap-2 text-sm">
        <span>3. 连接</span>
        <div><Button disabled={!fileId || !!busy} onClick={() => void connect()}>{busy === "connect" ? "连接中…" : "连接"}</Button></div>
      </li>
      {error != null && <li role="alert" className="text-sm text-destructive @xl:col-span-3">{errorMessage(error)}</li>}
    </ol>
  )
}

export function DbConnectForm({ onConnected }: Props) {
  const [type, setType] = useState<"MySQL" | "SQLite">("MySQL")
  return (
    <PageLayout title="连接数据库" className="@container grid gap-8">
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
      {type === "MySQL" ? <MySqlForm onConnected={onConnected} /> : <SqliteForm onConnected={onConnected} />}
    </PageLayout>
  )
}
